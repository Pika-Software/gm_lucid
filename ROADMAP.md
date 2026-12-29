# Roadmap

## Done

- TCP sockets
- HTTP client with HTTP/2, bodies as streams
- WebSockets
- HTTP and WebSocket server ( server and menu )
- Compression and checksums
- Shader compiler
- Files and the watcher
- Registry and hardware info
- Limits for clients

## Next, in this order

1. Crypto: Argon2, scrypt, AES, X25519, Ed25519, RSA. The Dreamwork side needs its crypto files to be committed first.
2. VTF and image conversion
3. Steam Audio
4. UDP and Unix sockets, DNS API
5. Physics ( Jolt )
6. WebRTC data channels
7. Batch math, only where the data stays in C++: there is no gain for Lua tables
8. Workshop and bytecode
9. macOS

## Before the first release

- Test in a real game client, in the real menu and on real Windows. Until now: the server on Linux, native tests on Linux and under Wine.
- Test a real client that downloads over the `http` transport of Dreamwork.
- Create the GitHub repository and run the CI for the first time.
- Remove the separate `gm_mcp` module from Dreamwork, after the owner agrees.
- Archive the old `dw-*-wasm` repositories once the new releases work.

## Maybe later

- Postgres, MySQL, Redis
