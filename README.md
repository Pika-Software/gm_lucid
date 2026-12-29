# lucid

The native module of [Dreamwork](https://github.com/Pika-Software/dreamwork) for Garry's Mod: one 64-bit binary for the server, the client and the menu.

| file | realm | contents |
| --- | --- | --- |
| `gmsv_lucid_<platform>.dll` | server, menu | everything |
| `gmcl_lucid_<platform>.dll` | client | compression and checksums, no raw sockets, no HTTP |

`<platform>` is `linux64`, `win64` or `osx64`. The files go into `garrysmod/lua/bin`.

Any server a player joins can run Lua on their client, so the client build is compiled without what such a server must not reach.

## Design

- `src/core` knows nothing of Lua. A `Runtime` owns one thread with a libuv loop. Tasks go in, events come out.
- Lua calls `lucid.poll()` once per tick and never waits for the network.
- One runtime per Lua state. It ends with the state, also on a map change.
- Only the Lua C API of the game is used, looked up when the module loads. No interfaces of the engine, so game updates have little to break.
- A connection stops reading at 4 MiB of data that Lua did not take yet.

- Compression is zlib-ng ( DEFLATE ), lz4, liblzma and an own LZW, one-shot: `lucid.compress.process` right now or `lucid.compress.run` on up to 4 threads. Decoded output is limited, sizes in headers are never trusted for memory.
- Checksums: Adler-32, Fletcher, any CRC of 8, 16 or 32 bits and XXH3.

- HTTP is libcurl on the same loop, DNS for it c-ares. TLS is Schannel on Windows and mbedTLS elsewhere, always with a check of the certificate.
- A request sends only the headers it was given and `Accept-Encoding: gzip, deflate`. Such bodies come decoded, `max_size` counts the decoded bytes. With an own `Accept-Encoding` or `Range` the body comes as sent.
- A request can choose the address to connect to, the DNS servers and the proxy. `public_only` refuses private addresses after DNS and redirects.
- Requests with own DNS servers or `public_only` share neither connections nor DNS answers with others.

Dreamwork wraps this in `dreamwork.engine.tcp`, `std.http.client`, `std.compress` and `std.checksum`, use those instead of the global `lucid`.

## Building

```sh
nix develop            # or: cmake 3.24, ninja and a C++20 compiler
cmake --preset linux64
cmake --build --preset linux64
ctest --test-dir build/linux64
```

Presets: `linux64`, `win64` (MSVC), `osx64`, `mingw64` (Windows code from Linux, in `nix develop .#windows`), `asan`, `tsan`, `bench` (adds `lucid.bench`, not for releases).

Builds with a Nix compiler need `patchelf --remove-rpath` before they are used outside of it. Never copy over a module that a running game has loaded: write a new file and `mv` it into place.

## Known limits

- A slow DNS lookup of `lucid.tcp.connect` can delay a map change, libuv cannot cancel one that already runs. HTTP is not affected.
- HTTP/1.1 only.
- DEFLATE level 1 compresses 20 - 25 % worse than zlib, the other levels are about the same.
- LZMA streams with `lc + lp > 4` can't be decoded. Nothing that `util.Compress` makes has them.

## License

MIT, see `LICENSE`. Contains [libuv](https://github.com/libuv/libuv) (MIT), [curl](https://github.com/curl/curl) (curl license), [c-ares](https://github.com/c-ares/c-ares) (MIT), [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) (Apache-2.0, not on Windows), [zlib-ng](https://github.com/zlib-ng/zlib-ng) (zlib license), [lz4](https://github.com/lz4/lz4) (BSD-2-Clause), [liblzma](https://github.com/tukaani-project/xz) (0BSD) and [xxHash](https://github.com/Cyan4973/xxHash) (BSD-2-Clause).
