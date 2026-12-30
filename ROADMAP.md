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

1. Physics ( Jolt ), see "Physics" below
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

## Physics

Decided with the owner on 2026-12-30:

- The physics engine does as much as possible: pushing, riding, sweeps, holes, portals. Lua says what should happen and reads places.
- The server simulates the whole map, but only where something moves. Ground without anything awake near it is unloaded, shapes and meshes.
- Clients simulate only what is around them, by the chunks or leafs of the level.
- Only for scenes of Dreamwork. Props, the physgun and vehicles of the game do not touch it.
- No WebAssembly version for now. Servers without `lucid` keep the physics of today, without new features.

Steps:

- [x] Benchmark against the physics of the engine
- [x] Core: worlds, shapes, bodies, rays and sweeps, limits, fuzzer. `lucid.physics`, nothing in Dreamwork uses it yet
- [ ] Scenes of Dreamwork on it: ground of levels, displacements, props, holes, edits, loading and unloading by chunks
- [ ] Lifts and doors with crates, stacks and a player, rising ground that pushes
- [ ] Portals: `PhysicsSystem::SetSimCollideBodyVsBody` replaces the collision of two bodies, so a wall can be open only inside of the frame. Stacks across a portal first, they are the hard case
- [ ] Clients simulate around the player
- [ ] Joints, ragdolls, vehicles, floating

Benchmark, boxes of 40 units on a flat floor, one thread, Ryzen 5900X, `dw-tests/gmod/lucid/bench_physics.lua` ( mean of the first 200 ticks ):

| | Engine | Jolt |
|---|---|---|
| 100 in a pile | 0.23 ms | 0.04 ms |
| 500 in a pile | 218 ms ( 70 ticks, stopped ) | 2.1 ms |
| 2000 in a pile | not tried, the watchdog would end the server | 8.1 ms, 4.5 ms with 3 more threads |
| 100 in towers of 10 | 1.0 ms, towers fall | 0.10 ms, towers stand |
| 500 in towers of 10 | 14 ms, later 640 ms, towers fall | 0.26 ms, towers stand |
| 2000 side by side | 2.3 ms | 0.44 ms |

- The deterministic build gives the same bits on Linux and Windows ( Wine ), with SSE 4.2 and AVX2 and with any number of threads. AVX2 gains almost nothing, so SSE 4.2 is enough.
- Contacts above the limit of a world are dropped and things fall through the floor: the limits have to be high and reported.
- Things rest below 2 units/s, Jolt has 1.2: then all towers of ten rest, after 6 s. 2000 boxes in one pile need 16 s with every setting that was tried.
- Jolt wakes nobody when a body is removed or changed, the core does.
- A shape that only touches something has no clear normal for a sweep. The core makes the shape 0.004 units smaller and gives the fraction of the real one.
