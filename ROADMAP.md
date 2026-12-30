# Roadmap

## Done

- TCP sockets
- HTTP client with HTTP/2, bodies as streams
- WebSockets
- HTTP and WebSocket server ( server and menu )
- Compression and checksums
- Crypto: Argon2, scrypt, AES, X25519, Ed25519, RSA. Dreamwork uses it once its crypto files are committed and `modules/worklet/crypto.lua` is loaded.
- VTF, PNG, JPEG, GIF and WebP to each other
- Shader compiler
- Files and the watcher
- Registry and hardware info
- Limits for clients

## Next, in this order

1. Steam Audio
2. UDP and Unix sockets, DNS API
3. Physics ( Jolt )
4. WebRTC data channels
5. Batch math, only where the data stays in C++: there is no gain for Lua tables
6. Workshop and bytecode
7. macOS

## Before the first release

- Test in a real game client, in the real menu and on real Windows. Until now: the server on Linux, native tests on Linux and under Wine.
- Test a real client that downloads over the `http` transport of Dreamwork.
- Create the GitHub repository and run the CI for the first time.
- Remove the separate `gm_mcp` module from Dreamwork, after the owner agrees.
- Archive the old `dw-*-wasm` repositories once the new releases work.

## Maybe later

- Postgres, MySQL, Redis
