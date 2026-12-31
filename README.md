# lucid

The native module of [Dreamwork](https://github.com/Pika-Software/dreamwork) for Garry's Mod: one 64-bit binary for the server, the client and the menu.

| file | realm | contents |
| --- | --- | --- |
| `gmsv_lucid_<platform>.dll` | server, menu | everything |
| `gmcl_lucid_<platform>.dll` | client | the same without raw sockets and the HTTP server, and with the limits below |
| `lucid_shader_<platform>.dll` | all, optional | the shader compiler, without it `lucid.shader` is missing |

`<platform>` is `linux64`, `win64` or `osx64`. The files go into `garrysmod/lua/bin`.

Any server a player joins can run Lua on their client, so the client is a build of its own, see [Clients](#clients).

## Design

- `src/core` knows nothing of Lua. A `Runtime` owns one thread with a libuv loop. Tasks go in, events come out.
- Lua calls `lucid.poll()` once per tick and never waits for the network.
- One runtime per Lua state. It ends with the state, also on a map change.
- Only the Lua C API of the game is used, looked up when the module loads. No interfaces of the engine, so game updates have little to break.
- A connection stops reading at 4 MiB of data that Lua did not take yet.

- Compression is zlib-ng ( DEFLATE ), lz4, liblzma and an own LZW, one-shot: `lucid.compress.process` right now or `lucid.compress.run` on up to 4 threads. Decoded output is limited, sizes in headers are never trusted for memory.
- Images: `lucid.image.convert( data, options )` on the same threads: VTF, PNG, JPEG, GIF and WebP to each other, animations included, and to raw pixels. It is the code of `modules/image` with the same options ( JSON ), see its README. The event is `"result", id, output, 0` or `"result", id, nil, error`. An output of more than 512 MiB is refused.
- Sounds: `lucid.audio` has Steam Audio with an own mixer, the output to the sound card, decoders for WAV, AIFF, MP3, FLAC, Ogg Vorbis and Ogg Opus and encoders for the last three. Nothing records. Axes and units are the ones of the game. All of it runs on other threads: the sound card asks a mixer, a second thread follows walls and distances every 15 ms and the room around the listener every 100 ms.
  - `open( options? )` makes a scene: `"ready", id, output`, then `"close", id, error?` if it fails or after `close( scene )`. The output is `device`, `silent` or `none`, where only `render( scene, frames )` moves the time and returns the samples. That is the default on servers.
  - `decode( data )` answers with `"result", id, seconds, channels, rate`, then `id` is the sound until `free( sound )`.
  - `encode( codec, samples, rate, channels, format?, quality? )` answers with the file: `flac`, `vorbis` or `opus`. The samples are `uint8`, `int16`, `int24`, `int32` or `float32`, the quality of the two that lose something goes from 0 to 10. Vorbis and Opus take one or two channels, FLAC up to 8.
  - `play( scene, sound, options? )` returns a voice, `"close", voice` tells its end. With `x`, `y` and `z` it has a place in the scene. `set`, `move`, `time` and `stop( voice, fade? )` work on it. If there are more voices than `sources`, the ones with the highest priority and level are heard and the others go on silently.
  - `mesh( scene, vertices, triangles, materials, values, movable? )` adds walls, `place( mesh, matrix... )` moves a door, `remove( mesh )` takes them away. `listener( scene, position, forward, up )` moves the ears, `tune( scene, name, value )` the volume and the reverb.
  - `trace( scene, from, to )` answers with 8 numbers from 0 to 1: level by distance, what is not covered, what gets through ( low, middle, high ) and what the air leaves. Servers can use it for what a player or an NPC hears.
- Physics: `lucid.physics` has worlds of rigid bodies on Jolt Physics, on every realm. They know nothing about the entities and the physics of the game. Axes and units are the ones of the game, rotations are quaternions ( w, x, y, z ), spins radians per second, masses kilograms. The same calls give the same bits on Linux and Windows, whatever the processor and the number of threads.
  - `shape( options )` returns a shape, its volume and radius, or `nil, error`. `run( options )` does it on another thread and answers with `"result", id, volume, radius`, then `id` is the shape. `kind` is `hulls` ( `points`, `counts` ), `mesh` ( `points`, `triangles`, not for dynamic bodies ), `sphere` ( `radius` ) or `capsule` ( `radius`, `height` ). `materials` has friction, elasticity and density of each one, `surfaces` the material of every piece or triangle, both from 0. Lists are strings with 4 bytes for each number. `free( shape )`, bodies keep it.
  - `open( bodies?, gravity? )` makes a world for at most so many bodies, `close( world )`, `tune( world, name, value )`: `gravity_x`, `gravity_y`, `gravity_z`, `sleep_speed`, `sleep_time`, `hit_speed`, `iterations`.
  - `add( world, shape, kind, position, rotation, options? )` returns a body and its mass, or nothing if the world is full. `kind` is `static`, `kinematic` or `dynamic`. Two bodies collide if the `mask` of each one has one of the `layers` of the other one and their `group` differs or is 0.
  - `place`, `carry( ..., seconds )` ( kinematic: takes along what lies on it ), `velocity`, `spin`, `push`, `force`, `gravity`, `pull` ( brings it to a place with a limited force ), `release`, `wake`, `sleep`, `set`, `set_shape` and `remove` return whether the body exists and can do it. What touches a body that changes or goes away wakes up.
  - `step( world, seconds, parts? )` returns how many are awake and whether there were too many contacts. `moved( world, numbers )` fills the table with 15 numbers for every body that moved, came to rest or was lost, `contacts( world, numbers )` with 9 for every pair that hit each other. Both return how many.
  - `ray`, `sweep`, `sweep_box` return the first hit: fraction, body, position, normal, depth, material and part. `touching` and `touching_box` return a list of bodies. All of them take a mask for `contents` and bodies to ignore.
- Crypto: `lucid.crypto.process` right now or `lucid.crypto.run` on the same threads: Argon2, scrypt, AES-GCM and AES-CBC, X25519, Ed25519 and RSA. It is the C code of `modules/crypto` with the same input, output and status codes, plus AES-NI, PCLMULQDQ, AVX2 and 64-bit RSA where the processor has them. The sandbox of WebAssembly is missing here, so every length is checked against the input before a job starts. Copies of the input and the memory of a job are wiped. Argon2 and scrypt end early when the Lua state ends, the search for an RSA key can't: it takes up to a few seconds with 4096 bits.
- Checksums: Adler-32, Fletcher, any CRC of 8, 16 or 32 bits and XXH3.

- Baked light: `lucid.light.open()` makes a scene, `lucid.light.change( scene, records )` adds, replaces and removes parts of it, lamps, the 3D skybox and options, `lucid.light.bake( scene, pixels )` returns the light of lightmap pixels like `vrad`: lamps, the sun with soft edges, the sky and bounces. Both run on the same threads and answer with `"result", id, output, 0` or `"result", id, nil, error`, `lucid.light.close( scene )` ends its jobs early. The bytes are described in `src/core/light.hpp`. It is the code of `modules/lightcompiler`.
- Noise: `lucid.noise.fill` for grids and `lucid.noise.scatter` for points, on the same threads, the result has doubles. Worlds are made of it, so the bits are the same on every system and in WebAssembly.
- Shaders: `lucid.shader.compile` turns HLSL into Direct3D 9 bytecode with vkd3d-shader, on the same threads as compression. The compiler is a library of its own because it is LGPL. It runs in a sandbox: its machine code is made of the WebAssembly module, so a broken shader can only damage the memory of its own job, see `modules/shadercompiler/README.md`. A job ends after 10 s or with 1 GiB of memory.

- UDP ( `lucid.udp`, not on clients ): `open( host, port, options? )` with `reuse`, `broadcast` and multicast `groups`, then `"datagram", id, data, address, port`. A socket on `::` has IPv4 as well. What Lua does not take in time is lost, as with every UDP socket: 4 MiB wait at most.
- Unix sockets ( `lucid.unix`, not on clients ): `listen( path )` and `connect( path )`, everything else is the same as for TCP. Only paths in the game folder: the sockets of Docker, D-Bus or an SSH agent would give Lua the whole computer. The owner of a server can put a link to another one into `data/`. The file of a program that crashed is replaced. On Windows these are named pipes, `\\.\pipe\garrysmod\<path>`.
- DNS ( `lucid.dns` ) is c-ares: `query( name, type?, servers? )` answers with all records of any type, written as in a zone file, `lookup( host, family? )` with addresses like other programs get them, also from the `hosts` file.

- HTTP is libcurl on the same loop, DNS for it c-ares. TLS is Schannel on Windows and mbedTLS elsewhere, always with a check of the certificate. HTTP/2 (nghttp2) is used if the server has it, requests to one host then share a connection. `http1 = true` turns it off for a request.
- A request sends only the headers it was given and `Accept-Encoding: gzip, deflate`. Such bodies come decoded, `max_size` counts the decoded bytes. With an own `Accept-Encoding` or `Range` the body comes as sent.
- A request can choose the address to connect to, the DNS servers and the proxy. `public_only` refuses private addresses after DNS and redirects.
- The body of a request can be sent piece by piece ( `stream` ), and receiving can be paused, so neither has to fit into memory.
- `file:` URLs never reach curl, not by a redirect either. Dreamwork answers them itself from its own file system.
- WebSockets use the same connections, DNS, TLS and limits. The protocol is `src/core/websocket.cpp` with `permessage-deflate`, curl only moves the bytes. Pings are answered by the module, `lucid.ws.close` waits for the answer of the server.
- The HTTP server ( `lucid.server`, not on clients ) speaks HTTP/1.1 and 1.0 with keep-alive, bodies in chunks and WebSockets with `permessage-deflate`. llhttp reads the requests in its strict mode. A request comes to Lua as one event when its body is complete, the answer can be sent at once or in parts, at any later time.
- Everything a client of that server can make it hold is limited: heads to 64 KiB and 128 headers, bodies to 8 MiB each ( `max_body` ) and 256 MiB together, 1024 connections, where idle ones make room for new ones. Slow senders are dropped: 15 s for the head, at least 1 KiB/s for the body, 30 s without progress of an answer. WebSockets are pinged every 30 s.
- The HTTP server has no TLS and no HTTP/2. For the internet put a reverse proxy ( Caddy, nginx, a CDN ) in front of it.
- Files: `lucid.fs` works in the `garrysmod` folder that the module was loaded from, Lua can neither name nor choose another one. Everything there can be read. On a server only `data/` can be changed, in the main menu the whole folder ( `lucid.fs.everywhere` ), and programs ( `exe`, `dll`, `so`, ... ) can't be written anywhere. Whether a state is the menu is asked from the engine, the global `MENU_DLL` alone unlocks nothing. Links that the owner of the server made are followed, deleting a folder never goes through them.
- `write` replaces a file at once. Operations on the same file keep their order, on whatever thread they run, and all of them are done before the module is unloaded.
- Names match in any case and new ones are lower case, both like in the engine.
- `lucid.fs.watch` reports changes in folders within about 10 ms, without what is in their folders. It ends when a folder is removed or replaced.
- Requests with own DNS servers or `public_only` share neither connections nor DNS answers with others.

Dreamwork wraps this in `dreamwork.engine.lucid`, `dreamwork.engine.tcp`, `std.http.client`, `std.http.Server`, `std.WebSocket`, `dreamwork.vfs`, `std.compress`, `std.checksum`, `std.crypto` and the textures of `std.source`, use those instead of the global `lucid`.

## WebAssembly modules

Most players have no binary modules, so Dreamwork runs the same work as WebAssembly for them ( worklets ). These live here too:

| folder | file | contents |
| --- | --- | --- |
| `modules/audio` | `audio.wasm`, `.aot` | decoders for WAV, AIFF, MP3, FLAC, Vorbis and Opus, encoders for the last three |
| `modules/compress` | `compress.wasm`, `.aot` | DEFLATE, LZ4, LZMA, LZW |
| `modules/crypto` | `crypto.wasm`, `.aot` | Argon2, scrypt, AES, X25519, Ed25519, RSA |
| `modules/image` | `image.wasm` | VTF, PNG, JPEG, GIF, WebP |
| `modules/lightcompiler` | `lightcompiler.wasm`, `.aot` | baked light: lamps, sun, sky and bounces |
| `modules/procedural` | `procedural.wasm`, `.aot` | noise and scatter |
| `modules/shadercompiler` | `vkd3d-shader.wasm` | HLSL compiler, `lucid_shader` is made of it |
| `modules/steamaudio` | `steam_audio_gmod.wasm`, `.aot`, `steam_audio_native.wasm` | Steam Audio |

They stay separate files: a client loads only what it needs, and a crash in one does not touch the others. `scripts/modules.sh [name...]` builds and tests them at the same time into `dist/` ( needs Nix ). The `.aot` files are for [gm_wasm](https://github.com/unknown-gd/gm_wasm) on x86_64 servers.

## Building

```sh
nix develop            # or: cmake 3.24, ninja and a C++20 compiler
cmake --preset linux64
cmake --build --preset linux64
ctest --test-dir build/linux64
```

The tests `websocket_python` and `server_python` need the Python package `websockets`, else that part is skipped. `crypto_vectors` runs the tests of `modules/crypto` with the native code: it needs Node.js and what `scripts/modules.sh crypto` downloads. `image_files` runs the ones of `modules/image`, with Node.js and ImageMagick.

`lucid_shader` is only built after `scripts/modules.sh shadercompiler`, which makes the C code for it. It needs GCC or clang. For Windows it is built with MinGW, also next to a module from MSVC.

Presets: `linux64`, `win64` (MSVC), `osx64`, `mingw64` (Windows code from Linux, in `nix develop .#windows`), `asan`, `tsan`, `bench` (adds `lucid.bench`, not for releases).

Builds with a Nix compiler need `patchelf --remove-rpath` before they are used outside of it. Never copy over a module that a running game has loaded: write a new file and `mv` it into place.

## Clients

Every server that a player joins can run Lua, so the client is a build of its own without raw sockets ( TCP, UDP, Unix ) and without a server. Its files are the ones in `data/`: nothing else can be read or changed, programs can't be written, there is no limit for the size. What it has is limited in C++, Lua can't change it:

- one job decodes at most 512 MiB, whatever `limit` asks for, pictures too
- jobs that wait and results that nobody polled take at most 1 GiB, then `run` and `compile` return nothing until some are polled
- Argon2 and scrypt take at most 512 MiB and 120 s for a job, elsewhere 2 GiB
- the LZMA encoder uses dictionaries up to 64 MiB
- HTTP and WebSockets reach public addresses. On the computer of the player and in the home network only the ports 27005, 27015 - 27030 ( games made with Source ) and 27080 - 27099 ( for local servers of developers ) are open. This is checked for the real address of every connection, so after DNS and redirects, and public addresses that belong to the computer or its IPv6 network count as local
- DNS is the one of the system, `dns`, `proxy` and `connect` are refused. `lucid.dns` leaves out addresses of the home network, refuses their reversed names and has at most 256 questions without an answer
- at most 1024 requests and WebSockets at once
- sounds: at most 4 scenes, 1024 voices, 4096 traces that run, 65536 meshes with 2 million triangles and 512 MiB of decoded sounds. Rays, threads and the length of the reverb are limited too

The launch option `-lucid_dev` takes these limits away, for developers. It is read from the command line of the process. `lucid.limited` tells whether they apply.

The module for servers and the menu refuses to start in a client. `lucid.registry()` returns the registry of Lua, in every realm. `lucid.hardware()` tells the models of processor and graphics cards, the instructions, threads and the size of the memory, nothing that identifies a computer.

All builds have stack protection, read-only tables of functions ( RELRO ) or Control Flow Guard. The decoders ( also of sounds ), the image converter, the meshes and the crypto jobs are fuzzed: `cmake --preset fuzz && cmake --build --preset fuzz && build/fuzz/codec_fuzz -max_total_time=60 -max_len=4096`, the same with `crypto_fuzz`, `image_fuzz`, `audio_fuzz`, `physics_fuzz` and `dns_fuzz`. The sanitizer and fuzz builds also have the checks of Jolt itself.

## Known limits

- Windows does not replace a file that another program has open. Then `write` fills it in place, so that program can see a part of it.
- Wine loses some changes when several folders are watched, and keeps a watched folder that was removed.
- The path of a Unix socket has at most 100 characters, with the one of the game folder.
- Names for `lucid.tcp.connect` come from DNS and the `hosts` file, not from other services of the system like mDNS.
- HTTP/2 only with TLS, plain `http:` uses HTTP/1.1. No HTTP/3.
- DEFLATE level 1 compresses 20 - 25 % worse than zlib, the other levels are about the same.
- LZMA streams with `lc + lp > 4` can't be decoded. Nothing that `util.Compress` makes has them.

## License

MIT, see `LICENSE`. Contains [libuv](https://github.com/libuv/libuv) (MIT), [curl](https://github.com/curl/curl) (curl license), [nghttp2](https://github.com/nghttp2/nghttp2) (MIT), [llhttp](https://github.com/nodejs/llhttp) (MIT), [c-ares](https://github.com/c-ares/c-ares) (MIT), [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) (Apache-2.0, not on Windows), [zlib-ng](https://github.com/zlib-ng/zlib-ng) (zlib license), [lz4](https://github.com/lz4/lz4) (BSD-2-Clause), [liblzma](https://github.com/tukaani-project/xz) (0BSD), [xxHash](https://github.com/Cyan4973/xxHash) (BSD-2-Clause), [phc-winner-argon2](https://github.com/P-H-C/phc-winner-argon2) (CC0), [BearSSL](https://www.bearssl.org/) (MIT), [Monocypher](https://monocypher.org/) (BSD-2-Clause), [Wuffs](https://github.com/google/wuffs) (Apache-2.0 or MIT), [stb_image_write](https://github.com/nothings/stb) (public domain or MIT), [libwebp](https://chromium.googlesource.com/webm/libwebp) (BSD-3-Clause), [Steam Audio](https://github.com/ValveSoftware/steam-audio) (Apache-2.0, with the changes in `cmake/audio.cmake`), [FlatBuffers](https://github.com/google/flatbuffers) (Apache-2.0), [PFFFT](https://github.com/marton78/pffft) (BSD-like), [libogg](https://github.com/xiph/ogg), [libvorbis](https://github.com/xiph/vorbis), [Opus](https://github.com/xiph/opus), [opusfile](https://github.com/xiph/opusfile) and [libFLAC](https://github.com/xiph/flac) (BSD-3-Clause), [dr_libs](https://github.com/mackron/dr_libs) and [miniaudio](https://github.com/mackron/miniaudio) (public domain or MIT-0), [Jolt Physics](https://github.com/jrouwe/JoltPhysics) (MIT).

`modules/shadercompiler` and `lucid_shader_<platform>.dll` are LGPL-2.1-or-later, like [vkd3d](https://gitlab.winehq.org/wine/vkd3d) that they contain. The library also has the runtime headers of [wabt](https://github.com/WebAssembly/wabt) (Apache-2.0). Every other module has its license in its folder.
