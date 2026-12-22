#!/usr/bin/env bash
# Builds crypto.wasm for the Dreamwork `crypto` worklet: MVP wasm for Chromium 86 ( no SIMD, no EH, no reference types ).
# Needs clang ( wasm backend ) and lld, e.g. `nix build nixpkgs#llvmPackages.clang-unwrapped nixpkgs#llvmPackages.lld`.
set -euo pipefail
cd "$( dirname "$0" )/.."

ARGON2_COMMIT=f57e61e19229e23c4445b85494dbf7c07de721cb
MONOCYPHER_TAG=4.0.2
CLANG=${CLANG:-clang}
WASM_LD_DIR=${WASM_LD_DIR:-}   # directory with wasm-ld when it is not on PATH
# gm_wasm's patched wamrc ( `nix build ~/Projects/gm_wasm#wamrc` ) also builds crypto.aot ( x86_64 ) for the server,
# stock wamrc output ignores gm_wasm deadlines and `close`
WAMRC=${WAMRC:-}

if [ ! -d build/argon2 ]; then
    mkdir -p build
    git clone https://github.com/P-H-C/phc-winner-argon2 build/argon2
fi
git -C build/argon2 checkout --quiet "$ARGON2_COMMIT"

BEARSSL_COMMIT=7bea48e5e850ab4cafbe68d3765cdaba13a86d6f
if [ ! -d build/bearssl ]; then
    git clone https://www.bearssl.org/git/BearSSL build/bearssl
fi
git -C build/bearssl checkout --quiet "$BEARSSL_COMMIT"

if [ ! -d build/monocypher ]; then
    git clone --branch "$MONOCYPHER_TAG" --depth 1 https://github.com/LoupVaillant/Monocypher build/monocypher
fi

LD_FLAG=()
[ -n "$WASM_LD_DIR" ] && LD_FLAG=( "-fuse-ld=$WASM_LD_DIR/wasm-ld" )

mkdir -p dist
"$CLANG" --target=wasm32 -O3 -ffreestanding -nostdlib -fno-builtin-malloc \
    -mcpu=mvp -msign-ext -mnontrapping-fptoint -mbulk-memory -mmutable-globals \
    -DARGON2_NO_THREADS -Isrc/inc -Isrc -Ibuild/argon2/include -Ibuild/argon2/src -Ibuild/monocypher/src -Ibuild/monocypher/src/optional -Ibuild/bearssl/inc -Ibuild/bearssl/src \
    "${LD_FLAG[@]}" -Wl,--no-entry -Wl,--export-memory -Wl,-z,stack-size=65536 \
    -Wl,--initial-memory=1048576 -Wl,--max-memory=2147483648 -Wl,--gc-sections -Wl,--strip-all \
    -o dist/crypto.wasm \
    src/dw_libc.c src/dw_argon2.c src/dw_curve25519.c src/dw_aes.c src/dw_scrypt.c src/dw_rsa.c \
    build/bearssl/src/symcipher/aes_ct64.c build/bearssl/src/symcipher/aes_ct64_enc.c build/bearssl/src/symcipher/aes_ct64_dec.c \
    build/bearssl/src/symcipher/aes_ct64_cbcenc.c build/bearssl/src/symcipher/aes_ct64_cbcdec.c build/bearssl/src/symcipher/aes_ct64_ctr.c \
    build/bearssl/src/aead/gcm.c build/bearssl/src/hash/ghash_ctmul64.c \
    build/bearssl/src/codec/dec32le.c build/bearssl/src/codec/enc32le.c \
    build/bearssl/src/hash/sha2small.c build/bearssl/src/codec/dec32be.c build/bearssl/src/codec/enc32be.c build/bearssl/src/mac/hmac.c build/bearssl/src/hash/sha2big.c build/bearssl/src/codec/dec64be.c build/bearssl/src/codec/enc64be.c \
    build/bearssl/src/rand/hmac_drbg.c build/bearssl/src/rsa/rsa_i31_pub.c build/bearssl/src/rsa/rsa_i31_priv.c \
    build/bearssl/src/rsa/rsa_i31_pkcs1_sign.c build/bearssl/src/rsa/rsa_i31_pkcs1_vrfy.c build/bearssl/src/rsa/rsa_i31_pss_sign.c build/bearssl/src/rsa/rsa_i31_pss_vrfy.c \
    build/bearssl/src/rsa/rsa_i31_oaep_encrypt.c build/bearssl/src/rsa/rsa_i31_oaep_decrypt.c build/bearssl/src/rsa/rsa_i31_keygen.c build/bearssl/src/rsa/rsa_i31_keygen_inner.c \
    build/bearssl/src/rsa/rsa_pkcs1_sig_pad.c build/bearssl/src/rsa/rsa_pkcs1_sig_unpad.c build/bearssl/src/rsa/rsa_pss_sig_pad.c build/bearssl/src/rsa/rsa_pss_sig_unpad.c \
    build/bearssl/src/rsa/rsa_oaep_pad.c build/bearssl/src/rsa/rsa_oaep_unpad.c build/bearssl/src/rsa/rsa_ssl_decrypt.c \
    build/bearssl/src/int/i31_*.c build/bearssl/src/int/i32_*.c build/bearssl/src/hash/mgf1.c build/bearssl/src/codec/ccopy.c \
    build/monocypher/src/monocypher.c build/monocypher/src/optional/monocypher-ed25519.c \
    build/argon2/src/argon2.c build/argon2/src/core.c build/argon2/src/ref.c build/argon2/src/blake2/blake2b.c

if [ -n "$WAMRC" ]; then
    "$WAMRC" --target=x86_64 --opt-level=3 --bounds-checks=1 --stack-bounds-checks=1 --enable-multi-thread \
        -o dist/crypto.aot dist/crypto.wasm
fi

ls -l dist/crypto.wasm ${WAMRC:+dist/crypto.aot}
