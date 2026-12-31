# Roadmap

## Done

- TCP, UDP and Unix sockets, DNS
- HTTP client with HTTP/2, bodies as streams
- WebSockets
- HTTP and WebSocket server ( server and menu )
- Compression and checksums
- Crypto: Argon2, scrypt, AES, X25519, Ed25519, RSA. Dreamwork uses it once its crypto files are committed and `modules/worklets/crypto.lua` is loaded.
- VTF, PNG, JPEG, GIF and WebP to each other
- Steam Audio with a mixer, decoders, encoders ( FLAC, Vorbis, Opus ) and the output to the sound card. Dreamwork only has the internal `engine.audio`, the public API is not designed yet.
- Shader compiler
- Files and the watcher
- Registry and hardware info
- Limits for clients
- Noise and scattered points, the same bits as the WebAssembly module `procedural` ( C++ now, it was Rust )
- Light compiler, native and as WebAssembly. Dreamwork bakes levels with it, also after edits
- Physics on Jolt: worlds, bodies, bodies of players, guessing on clients, portals for bodies and walkers. What is open is in "Physics" below
- The MCP bridge of Dreamwork in Lua ( `modules/mcp/bridge.lua` ), `gm_mcp` only loads without `lucid`
- GitHub builds and tests everything for Linux, Windows and macOS, and publishes a release if all of it passes

## Next, in this order

Agreed with the owner on 2026-12-31.

1. The release with protocol 14, and tests in the real game: the menu, Windows, a client that downloads over the `http` transport of Dreamwork
2. Test the MCP bridge in the menu, it only ran on servers. Then remove the fallback to `gm_mcp`, after the owner agrees
3. The rest of the physics: joints and floating first, then ragdolls, vehicles and the other open points below
4. Light: soft borders of shadows here, cache, sync, probes and props in Dreamwork
5. Workshop and bytecode
6. Batch math, only where the data stays in C++: there is no gain for Lua tables
7. WebRTC data channels, once something in Dreamwork needs them
8. macOS in the real game. It builds and passes the tests, nobody has played with it

After the releases work for a while: archive the old `dw-*-wasm` repositories.

## Maybe later

- The public `std.audio` of Dreamwork on top of `engine.audio`, skipped for now
- Sounds that are not decoded as a whole: long music, radio, voice chat
- Doppler
- Postgres, MySQL, Redis

## Light

A new light compiler for levels of Dreamwork that change: `src/core/light.cpp`, native as `lucid.light` and as `modules/lightcompiler`. The plan of the whole thing is step 8 of the scene plan of Dreamwork.

- Every client bakes for itself, only around itself. 20000 pixels with 64 rays each are 0.5 s of one thread, or 1.3 s as WebAssembly. Sending the light would cost more, and the server has no use for it
- One job should be about 100000 rays: 24 to 39 ms natively, 32 to 100 ms as WebAssembly without SIMD
- `vrad` traces against whole opaque brushes, displacements and static props, not against faces. Spots have the cosine to their axis as another factor, the engine leaves that out for models. A ray that reaches the sky goes on in the 3D skybox
- Styles have layers of their own in a map, and only style 0 has bounces. In `gm_construct` the sun has style 33, so its layer is the direct light alone: the middle of ours against it is 1.005. 98.8 % of the pixels of `gm_flatgrass` are within 5 %
- `vrad` makes up for the hidden part of a tilted normal only for the light of the sky, not for bounces. Props that are not solid throw shadows too, only the flag 0x10 stops that. Pixels outside of the polygon of a face have any light in the file

- [x] Rays, lamps, sun, sky, 3D skybox, bounces, limits, fuzzer
- [x] The same question always has the same answer: patches of bounces come from the scene, not from the ray that met them first, and the light of every bounce is kept
- [x] Dreamwork gives it levels: `std/gfx/level/bake.lua`. In `gm_construct` the middle is 1.004 for flat faces, 0.994 for bumps and 1.005 for terrain, 75 % of the pixels are within 10 %. The others are at soft borders of shadows and in places that are nearly black
- [x] Light after edits, step 8.4 of the plan. Only the difference between the light before and after an edit goes onto the light of the map, so nothing jumps where nothing changed
- [ ] Smooth normals and the average over a pixel at the border of a shadow, `vrad` has both
- [ ] Rays in packets with SIMD, only if it is too slow

## Physics

Decided with the owner on 2026-12-30:

- The physics engine does as much as possible: pushing, riding, sweeps, holes, portals. Lua says what should happen and reads places.
- The server simulates the whole map, but only where something moves. Ground without anything awake near it is unloaded, shapes and meshes.
- Clients simulate only what is around them, by the chunks or leafs of the level.
- Only for scenes of Dreamwork. Props, the physgun and vehicles of the game do not touch it.
- No WebAssembly version for now. Servers without `lucid` keep the physics of today, without new features.

Steps:

- [x] Benchmark against the physics of the engine
- [x] Core: worlds, shapes, bodies, rays and sweeps, limits, fuzzer. `lucid.physics`
- [x] Scenes of Dreamwork on it, `std/ecs/physics_lucid.lua`: ground of levels, displacements, props, holes, edits. Ground is loaded in groups around awake bodies. Bodies that sleep for 5 seconds are parked: they are walls until something comes near, 5 seconds later their ground goes too
- [x] The body of a player, `lucid.physics.follow`, `Body:follow`: a body with a mass that goes where the movement code says. The masses and speeds of both decide what a push or a hit does, `push_force` only limits the legs. The movement returns how much of a hit it took, else the body runs ahead of the player. The ground, walls and lifts stop the player in the movement code, not here. It starts 4 units above the feet: with the 0.8 of friction most surfaces have, everything above 1.25 times the middle of a crate tips it instead of pushing it
- [ ] Rising ground that pushes, the weight of a player on what they stand on
- [ ] The old pushing of `source_movement` ( `push`, the smaller `Shadow` ) is only for servers without `lucid`
- [x] Portals, `lucid.physics.portal`: a dynamic body in one has a second half on the other side. Before a step both get the same speed and place and half of the mass, after it they are one body again, on the side of its middle, so all other functions know nothing about it. An own constraint takes the mean of both and needs no memory. It asks for 20 solver steps, only for what touches it: with the usual 10, 3 of 44 stacks of 6 fell, without a portal none. `SetSimCollideBodyVsBody` ignores the level behind the plane, an invisible frame takes its place. Traps: Jolt's `SetPositionAndRotation` starts the time until sleep again; only the half with the middle may touch the frame; a flag that contacts are old has to be part of `save`. 32 portals and 300 awake bodies: 0.2 ms more for a step
- [ ] Portals, open: `LinearCast` does not ask the function above, so fast bodies are checked like slow ones while they are in one. Lifts, and queries that know the other side. Walkers are done in Dreamwork, the sync is next there
- [x] Going back in time: `lucid.physics.save` and `restore`. The same steps after it give the same bits. What code changed since then stays. 200 bodies: 0.05 ms to save, 0.04 ms to go back, 66 KiB
- [x] Clients simulate the bodies they created themselves ( debris, casings ), the ones of the server are like lifts for them
- [x] Core of the guessing, `lucid.physics.correct`: the world logs what was done to it since the last `save`. `correct` goes back to a number, takes over the places of the server and does everything again. In a test with two worlds and a delay of 120 / 212 ms there and back, a player who pushes a tower of crates is corrected by 0.36 / 1.25 units at most, and a kick of somebody else is taken over without a rest. 7 ticks again: 0.25 ms for 50 bodies, 2 ms for 200, 24 ms for 1000, so only what is near may be guessed
- [x] Clients guess the bodies of the server around the player ( idea of the owner, 2026-12-30 ), `std/ecs/body_sync.lua`:
  - The player is moved by the client and sent to the server, so only the things around are ever wrong. The body of the player follows it in the world of the client like on the server, over the same places: the client sends its path, the server plays one tick of it per tick
  - News: place, rotation, speed and spin of what moves within 384 units of the player, every 4 ticks, with the tick of the client the server had at that time. The client saves every tick. If the server was more than 0.25 units elsewhere it goes back, takes the state of the server and repeats the ticks since then. The drawn place slides to the new one
  - Resync ( owner ): every 64 ticks also what rests, right up to 0.01 units. It repairs what lost messages left behind. Each body has its own tick for it, one message with all of them would not fit
  - What rests goes back together with everything that rests around it. Repaired one by one, a pile pushes itself apart again and again and never sleeps
  - Not guessed: bodies that code pulls somewhere ( `moveTo` ), walkers, what lies on something that moves without a body
  - In game, 40 crates and a player who walks into them: 0.6 ms per tick on the client. Also right with 100 ms of lag and with 30 % loss
- [ ] Guessing, open: the `Transform` of a guessed body is still sent as well, that can be saved. A second player who pushes was not tested yet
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
- Things rest below 2 units/s, Jolt has 1.2: with that some towers of ten never rest.
- Things may be 0.2 units inside of each other, Jolt has 0.8: that can be seen. Towers of ten rest after 1.5 s then ( 6 s before ), piles of 1000 after 2 s. A pile of 2000 never does, before it did after 16 s.
- Jolt wakes nobody when a body is removed or changed, the core does.
- What lies on a kinematic body gets every change of its speed at once, friction alone is too slow. Drag counts relative to it, or a ball is left behind.
- An awake kinematic body wakes everything on it, so nothing but `carry` and `place` may wake one.
- A shape that only touches something has no clear normal for a sweep. The core makes the shape 0.004 units smaller and gives the fraction of the real one.
