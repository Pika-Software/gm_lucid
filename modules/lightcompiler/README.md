# lightcompiler

Light for lightmaps like the one of `vrad`: lamps, spots, lights on surfaces, the sun with soft edges, the sky ( through the 3D skybox too ) and bounces.
Built as `lightcompiler.wasm` for GMod's CEF ( Chromium 86 feature set ) and used by [Dreamwork](https://github.com/Pika-Software/dreamwork).

The code is `src/core/light.cpp` and `src/core/rays.cpp` of lucid, the native module runs the same. `tests/light_test.cpp` has rooms whose light can be worked out by hand.

## How it works

The scene stays loaded. Triangles come in parts, every part has a tree of its own, so changing one is cheap. A pixel sends rays into fixed directions, half a sphere has
128 of them by default. Where they end is a patch of 64 units, far away of 256 units. Patches keep their light until something changes and only take light from big patches.

Compared with the lightmaps of `gm_flatgrass`, 98.8 % of the pixels are within 5 % ( without static props ).

## ABI

One scene per instance, one call at a time:

- `lc_alloc( size ) -> pointer`, `lc_free( pointer )`
- `lc_change( data, size ) -> 0 | 1`: records that change the scene, see `Baker::change` in `src/core/light.hpp`. `1` for broken ones, nothing is changed then
- `lc_bake( data, size ) -> 0 | 1`: a light style and the number of normals, then the position and the normals of each pixel. The output has 3 floats for each normal ( linear red, green, blue )
- `lc_output_ptr()`, `lc_output_len()`: valid until the next `lc_bake`

`bench/bench.cpp` measures rays per second.
