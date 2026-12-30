# Dreamwork crypto worklet

A freestanding WebAssembly module with the primitives behind Dreamwork's `crypto` worklet: Argon2, scrypt, AES-GCM, AES-CBC, X25519, Ed25519, and RSA (PKCS#1 v1.5, PSS, OAEP, key generation). The module targets the WebAssembly MVP plus the features Garry's Mod's Chromium 86 supports (sign extension, non-trapping float-to-int, bulk memory, mutable globals). It has no imports.

## Build

Run `scripts/modules.sh crypto` in the root of this repository to build and test with a pinned toolchain, or run `scripts/build.sh` with an unwrapped clang (wasm32 backend) and `wasm-ld` on the path. Set `CLANG` or `WASM_LD_DIR` to use binaries that are not on the path. The script clones the pinned sources into `build/` and writes `dist/crypto.wasm`.

When `WAMRC` points at gm_wasm's patched `wamrc`, the script also writes `dist/crypto.aot` for x86_64 Linux servers. Stock `wamrc` output ignores gm_wasm deadlines and `close`, so use only gm_wasm's build (`nix build github:unknown-gd/gm_wasm#wamrc`). The dev shell sets `WAMRC` to the `wamrc` from the locked `gm_wasm` input. AOT code depends on the runtime's exact WAMR version, so run `nix flake update gm_wasm` whenever gm_wasm updates WAMR. `.aot` files are native code, so load only ones you built or got from a release you trust. See the gm_wasm README for the AOT rules.

## Install

For a local installation, copy the binary to `garrysmod/data/dreamwork/worklets/crypto.dat` on each machine that runs the worklet. Run `worklets drop crypto` after replacing the binary.

## ABI

Each job uses its own instance or pool lease:

1. `prepare(size)` wipes the arena left by the previous job and returns a pointer to `size` bytes of input space.
2. Write the job's input there. Its layout is listed below.
3. Call the job export with that pointer and its length arguments. Status `0` means success.
4. Read `output_len()` bytes at `output_ptr()`.

Memory starts at 1 MiB and grows on demand up to 2 GiB. All lengths are in bytes. `|` means concatenation in the input buffer.

| Export | Arguments after `ptr` | Input | Output |
|---|---|---|---|
| `argon2` | `type, t_cost, m_kib, lanes, out_len, pwd_len, salt_len, secret_len, ad_len` | password \| salt \| secret \| ad | tag (`out_len`) |
| `scrypt` | `pwd_len, salt_len, n, r, p, out_len` | password \| salt | key (`out_len`) |
| `aes_gcm_encrypt` | `key_len, iv_len, aad_len, data_len` | key \| iv \| aad \| plaintext | ciphertext \| tag (16) |
| `aes_gcm_decrypt` | `key_len, iv_len, aad_len, data_len` | key \| iv \| aad \| ciphertext \| tag (16) | plaintext |
| `aes_cbc_encrypt` | `key_len, data_len` | key \| iv (16) \| plaintext | ciphertext, PKCS#7 padded |
| `aes_cbc_decrypt` | `key_len, data_len` | key \| iv (16) \| ciphertext | plaintext, unpadded |
| `x25519_public` | (none) | secret (32) | public key (32) |
| `x25519_shared` | (none) | secret (32) \| peer public key (32) | shared secret (32) |
| `ed25519_public` | (none) | seed (32) | public key (32) |
| `ed25519_sign` | `message_len` | seed (32) \| message | signature (64) |
| `ed25519_verify` | `message_len` | public key (32) \| signature (64) \| message | status only |
| `rsa_pkcs1_sign` | `n_bitlen, plen, qlen, dplen, dqlen, iqlen, hash` | p \| q \| dp \| dq \| qi \| digest | signature |
| `rsa_pkcs1_verify` | `nlen, elen, sig_len, hash` | n \| e \| signature \| digest | status only |
| `rsa_pss_sign` | `n_bitlen, plen, qlen, dplen, dqlen, iqlen, hash, salt_len, seed_len` | p \| q \| dp \| dq \| qi \| digest \| seed | signature |
| `rsa_pss_verify` | `nlen, elen, sig_len, hash, salt_len` | n \| e \| signature \| digest | status only |
| `rsa_oaep_encrypt` | `nlen, elen, label_len, message_len, hash, seed_len` | n \| e \| label \| message \| seed | ciphertext (`nlen`) |
| `rsa_oaep_decrypt` | `n_bitlen, plen, qlen, dplen, dqlen, iqlen, hash, label_len, ciphertext_len` | p \| q \| dp \| dq \| qi \| label \| ciphertext | message |
| `rsa_keygen` | `seed_len, bits, pubexp` | entropy (`seed_len`, at least 32) | seven 4-byte big-endian lengths, then p, q, dp, dq, qi, n, e |

- **Argon2.** `type` is 0 for argon2d, 1 for argon2i, and 2 for argon2id, all at version 0x13. Encoded `$argon2…$` strings are not supported; Dreamwork does its own encoding.
- **scrypt.** `n` is a power of two above 1. The job needs `128 · r · n` bytes of memory, and `128 · r · n` and `128 · r · p` must each be at most 1 GiB.
- **AES.** Keys are 16, 24, or 32 bytes. GCM takes any nonzero IV length and a 16-byte tag. CBC ciphertexts are a nonzero multiple of 16 bytes.
- **RSA.** Integers are big-endian, like the decoded fields of a JWK. Private-key jobs take the CRT parts. `n_bitlen` is the exact bit length of `n`, with a minimum of 512. Key sizes range from 512 to 4096 bits, BearSSL's `BR_MAX_RSA_SIZE`. `hash` is 0 for SHA-256, 1 for SHA-384, and 2 for SHA-512. MGF1 uses the same hash. The caller hashes the message, and the digest must be the hash's full length.
- **Randomness.** The module has no entropy source. PSS salts, OAEP padding, and key generation use an HMAC-DRBG (SHA-256) seeded from the caller's `seed` bytes. Pass at least 32 fresh bytes from a CSPRNG for every call.

### Status codes

| Status | Meaning |
|---|---|
| `0` | Success |
| `-1` | Authentication or verification failed: GCM tag mismatch, bad CBC padding, an invalid signature, an OAEP decoding error, an all-zero X25519 result, or an RSA operation BearSSL refused |
| `-2` | Bad AES key length |
| `-3` | Bad argument or length |
| `-100` | Stopped, only the native code in lucid |
| `-22` | Out of memory |

`argon2` returns the reference implementation's `argon2_error_codes` instead (`0` = `ARGON2_OK`; see `argon2.h`).

## Native code

lucid compiles `src/` as well ( `DW_NATIVE` ), `src/core/crypto.cpp` takes the place of `src/dw_libc.c`. A job trusts its lengths: in WebAssembly wrong ones only reach the memory of the job, lucid compares them with the input first. A new export needs an entry in the table there. `tests/crypto.sh` runs the tests of this folder with the native code.

## Security notes

- AES and GHASH use BearSSL's constant-time `ct64` and `ctmul64` code, and RSA uses its constant-time `i31` engine. The CBC padding check runs in constant time.
- Failed decryptions wipe their output, so the caller never sees unauthenticated plaintext.
- `ed25519_verify` is stricter than Monocypher alone. It rejects small-order public keys and `R` values, non-canonical `y ≥ p` encodings, and a set sign bit when `x = 0`, as RFC 8032 §5.1.3 requires. `x25519_shared` rejects all-zero shared secrets (RFC 7748 §6.1).
- `prepare` zeroes the whole arena that the previous job used, and the jobs wipe the key schedules, DRBG states, and secret copies on their stack.
- Nothing in this module has had an independent audit. The vendored libraries are well reviewed, but the glue code in `src/` is not.

## Sources

`scripts/build.sh` pins each dependency:

| Library | Version | Used for | License |
|---|---|---|---|
| [phc-winner-argon2](https://github.com/P-H-C/phc-winner-argon2) | `f57e61e1` | Argon2 | CC0 1.0 or Apache 2.0 |
| [BearSSL](https://www.bearssl.org/) | `7bea48e5` | AES, GCM, SHA-2, HMAC, HMAC-DRBG, RSA, scrypt's PBKDF2 | MIT |
| [Monocypher](https://monocypher.org/) | `4.0.2` | X25519, Ed25519 | BSD 2-Clause or CC0 1.0 |

scrypt's Salsa20/8, BlockMix, and ROMix are in `src/dw_scrypt.c`. `src/dw_libc.c` provides the bump allocator and the few libc functions the libraries need.

## Tests

`npm test` in the shell of `nix develop .#wasm` builds the module, fetches the Wycheproof vectors into `build/wycheproof`, and runs the following tests:

- `test/abi.test.mjs`: no imports, every export present, arena wiping, and a `wasm-tools validate` gate limited to the Chromium 86 feature set (skipped when `wasm-tools` is missing).
- `test/kat.js`: the Argon2 reference known-answer tests below 1 GiB.
- `test/rfc.js`: the RFC 9106 Argon2 vectors, which cover secrets and associated data.
- `test/scrypt.js`: the RFC 7914 vectors and random comparisons against Node's `crypto.scryptSync`.
- `test/wycheproof.js`: Wycheproof X25519, Ed25519, AES-GCM, and AES-CBC-PKCS5 vectors.
- `test/rsa.js`: Wycheproof RSA PKCS#1 v1.5, PSS, and OAEP vectors, signing and encryption checked against OpenSSL in both directions, and 1024- and 2048-bit key generation.

CI runs the same command and publishes `crypto.wasm` and `crypto.aot` (x86_64) with `SHA256SUMS` as a release for each push to `main`.

## License

MIT for the code in this repository. See [LICENSE](LICENSE). The vendored libraries keep their own licenses, listed above.
