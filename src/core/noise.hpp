// Noise for terrain and points spread over a plane. Worlds are made of it, so every build has to give the same bits forever.
// Plain C++ without exceptions, for lucid and as the WebAssembly module `modules/procedural`. Dreamwork does the same in Lua.
#pragma once

#include <cstddef>
#include <cstdint>

namespace lucid::noise {

// numbers of one job
constexpr std::size_t kMost = 1 << 20;

// instead of a count
constexpr int kBroken = -1;  // the job makes no sense or is too big
constexpr int kTooFar = -2;  // only Lua can do this one: the places are too far away for whole numbers

struct Grid {
    std::uint32_t seed = 0;        // already mixed for the algorithms 0 to 4
    std::uint32_t algorithm = 0;   // value, Perlin, simplex, simplex on triangles, cellular; from 5 on the ones of FastNoise Lite
    std::uint32_t size = 0;        // it repeats after so many cells, a power of two, 0 for never
    std::int32_t octaves = 1;
    double frequency = 1, lacunarity = 2, persistence = 0.5;
    double x = 0, y = 0, z = 0;
    std::uint32_t width = 0, height = 0, depth = 1;
    bool is_flat = false;
};

// Writes `width * height * depth` numbers, x is the fastest one. `output` has room for kMost.
int fill(const Grid &grid, double *output);

struct Points {
    std::uint32_t seed = 0;       // already mixed
    std::int32_t candidates = 1;  // for each cell, 1 or 16
    double size = 1;              // of a cell
    double distance = 0;          // between two points, in cells
    double left = 0, bottom = 0, right = 0, top = 0;
};

// Writes x and y of every point and returns how many numbers that are. `output` has room for kMost.
int scatter(const Points &points, double *output);

}  // namespace lucid::noise
