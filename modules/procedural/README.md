# procedural

Seeded noise grids and 2D points for Dreamwork as WebAssembly. Chromium 86 feature set, no imports.

The code is `src/core/noise.cpp` of lucid, the native module runs the same. It was Rust before: `tests/noise_test.cpp` has a hash of numbers from that version,
and `cmake/noise.cmake` changes FastNoise Lite at the places where the Rust port rounded differently. Worlds are made of these numbers, so not one bit may change.

## Build and test

`scripts/modules.sh procedural` in the root of this repository makes `dist/procedural.wasm` and `dist/procedural.aot`. In `nix develop .#wasm`, `npm test` works here too.

## FastNoise Lite

[FastNoise Lite 1.1.1](https://github.com/Auburn/FastNoiseLite) goes through the same worklet. Each instance takes a signed 32-bit seed. Available algorithms are `openSimplex2` (default), `openSimplex2S`, `cellular`, `perlin`, `valueCubic` and `value`.

```lua
local std = dreamwork.std
local terrain = std.math.FastNoiseLite( 42, {
    algorithm = "openSimplex2S",
    frequency = 0.005,
    octaves = 6,
    lacunarity = 2,
    persistence = 0.5
} )

std.futures.run( function()
    local heights = terrain:fill2DAsync( 0, 0, 64, 64 )
    local density = terrain:fill3DAsync( 0, 0, 0, 32, 32, 32 )
end )
```

Multiple octaves enable fBm. It takes double-precision coordinates and produces single-precision noise values, stored in the same double buffers as Dreamwork noise. Save the generator name with the world settings. FastNoise Lite uses different seeded fields and does not support `permutationSize`. Its methods raise an error if Wasm is unavailable or a job exceeds 1,048,576 samples, so a missing module cannot silently change terrain.

## ABI

- `fill(seed, algorithm, size, octaves, frequency, lacunarity, persistence, x, y, z, width, height, depth, flat)` writes samples with x varying fastest. Algorithm IDs 0 through 4 select value, Perlin, Simplex, Simplex 2D and cellular. A flat job uses z = 0 and depth = 1. Size 0 selects coordinate hashing. Powers of two from 256 through 65536 select the repeating lattice.
- `scatter(seed, candidates, size, distance, left, bottom, right, top)` writes interleaved x and y coordinates in Lua traversal order. Dreamwork derives the candidates per cell, world cell size and minimum distance in cell units from the scatter options.
- IDs 5 through 10 select OpenSimplex2, OpenSimplex2S, Cellular, Perlin, ValueCubic and Value from FastNoise Lite. These IDs require size zero and an unmixed signed seed. IDs 0 through 4 and scatter use the seed already mixed by Lua. Seeds, IDs, table size, octaves, dimensions, flat and candidates use i32. Other inputs use f64.
- The return value is the number of doubles written, -1 for invalid arguments or capacity overflow, or -2 to request Lua handling for extreme coordinates. Read that many little-endian doubles from `output_ptr()` before starting another job on the instance.
- Each instance reserves about 10 MiB including an 8 MiB result buffer. Lua handles jobs beyond 1,048,576 grid samples or 524,288 scatter candidates. Split large regions into tiles to stay on the worker.
