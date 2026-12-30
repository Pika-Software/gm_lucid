// libFuzzer for the noise: every server can ask its players for any of it.
#include "../src/core/noise.hpp"

#include <cstdlib>
#include <cstring>
#include <vector>

using namespace lucid::noise;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *input, std::size_t size) {
    std::size_t at = 0;
    const auto take = [&](auto &value) {
        if (at + sizeof(value) <= size) std::memcpy(&value, input + at, sizeof(value));
        at += sizeof(value);
    };
    // a number that makes sense, or any bits
    const auto number = [&](double &value) {
        std::uint8_t kind = 0;
        take(kind);
        if (kind % 8 == 0) return take(value);
        std::int16_t small = 0;
        take(small);
        constexpr double kScales[] = {1, 0.125, 1.0 / 256, 1.0 / 32768, 1024, 1e6, 1e11, 1e300};
        value = small * kScales[kind % 8];
    };
    static std::vector<double> output(kMost);
    std::uint8_t kind = 0;
    take(kind);
    int count = 0;
    if (kind % 4 == 0) {
        Points points;
        take(points.seed);
        points.candidates = kind & 16 ? 16 : 1;
        for (double *value : {&points.size, &points.distance, &points.left, &points.bottom, &points.right, &points.top}) number(*value);
        // big ones are only slow
        if ((points.right - points.left) / points.size * ((points.top - points.bottom) / points.size) > 4000) return 0;
        count = scatter(points, output.data());
        if (count > 0 && count % 2 != 0) std::abort();
    } else {
        Grid grid;
        std::uint8_t sizes[6] = {};
        take(sizes);
        take(grid.seed);
        grid.algorithm = sizes[0] % 12;
        grid.size = kind & 8 ? 256u << sizes[1] % 10 : sizes[1] % 32 == 1 ? sizes[1] : 0;
        grid.octaves = sizes[2] % 34;
        for (double *value : {&grid.frequency, &grid.lacunarity, &grid.persistence, &grid.x, &grid.y, &grid.z}) number(*value);
        grid.width = sizes[3] % 9;
        grid.height = sizes[4] % 9;
        grid.depth = kind & 32 ? 1 : sizes[5] % 5;
        grid.is_flat = kind & 32;
        if (kind & 64) grid.z = 0;
        if (kind == 255) grid.width = grid.height = 0xffffffff;
        count = fill(grid, output.data());
        if (count > 0 && static_cast<std::uint32_t>(count) != grid.width * grid.height * grid.depth) std::abort();
    }
    if (count > static_cast<int>(kMost) || count < kTooFar) std::abort();
    return 0;
}
