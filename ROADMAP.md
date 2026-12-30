# Roadmap

## Done

- TCP, UDP and Unix sockets, DNS
- HTTP client with HTTP/2, bodies as streams
- WebSockets
- HTTP and WebSocket server ( server and menu )
- Compression and checksums
- Crypto: Argon2, scrypt, AES, X25519, Ed25519, RSA. Dreamwork uses it once its crypto files are committed and `modules/worklet/crypto.lua` is loaded.
- VTF, PNG, JPEG, GIF and WebP to each other
- Steam Audio with a mixer, decoders and the output to the sound card. Dreamwork only has the internal `engine.audio`, the public API is not designed yet.
- Shader compiler
- Files and the watcher
- Registry and hardware info
- Limits for clients

## Next, in this order

1. Physics ( Jolt )
2. WebRTC data channels
3. Batch math, only where the data stays in C++: there is no gain for Lua tables
4. Workshop and bytecode
5. macOS

## Before the first release

- Test in a real game client, in the real menu and on real Windows. Until now: the server on Linux, native tests on Linux and under Wine.
- Test a real client that downloads over the `http` transport of Dreamwork.
- Create the GitHub repository and run the CI for the first time.
- Remove the separate `gm_mcp` module from Dreamwork, after the owner agrees.
- Archive the old `dw-*-wasm` repositories once the new releases work.

## Maybe later

- The public `std.audio` of Dreamwork on top of `engine.audio`, skipped for now
- Sounds that are not decoded as a whole: long music, radio, voice chat
- Doppler
- Postgres, MySQL, Redis
