// Boxes in a world of Jolt without the game: threads, processor features, how still they lie.
#include "../src/bench_world.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace {

void fill(lucid::BenchWorld &world, std::string_view scene, int count) {
    if (scene == "hills") {
        world.hills(128, 64, 120);
    } else {
        world.box(0, 0, -50, 5000, 5000, 50, 0);
    }
    for (int i = 0; i < count; ++i) {
        if (scene == "pile") {
            const int layer = i / 100, x = i % 10, y = i / 10 % 10;
            world.box(static_cast<float>(x * 44 - 198 + layer * 7 % 23), static_cast<float>(y * 44 - 198 + layer * 11 % 19), static_cast<float>(60 + layer * 50), 20, 20, 20, 50);
        } else if (scene == "towers") {
            world.box(static_cast<float>(i / 10 % 20 * 80 - 800), static_cast<float>(i / 200 * 80 - 400), 20.0f + static_cast<float>(i % 10) * 40, 20, 20, 20, 50);
        } else {
            world.box(static_cast<float>(i % 50 * 60 - 1500), static_cast<float>(i / 50 * 60 - 1200), scene == "hills" ? 200.0f : 20.5f, 20, 20, 20, 50);
        }
    }
    world.optimize();
}

void run(std::string_view scene, int count, int threads) {
    lucid::BenchWorld world(threads);
    fill(world, scene, count);
    std::vector<double> times;
    int errors = 0, asleep = -1;
    for (int tick = 0; tick < 1200; ++tick) {
        const auto start = std::chrono::steady_clock::now();
        errors |= world.step(1.0f / 66);
        times.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        if (asleep < 0 && world.awake() == 0) asleep = tick;
    }
    double mean = 0;
    for (int i = 0; i < 200; ++i) mean += times[static_cast<std::size_t>(i)] / 200;
    const double rest = times.back();
    float lowest = 1e9f, place[7];
    std::uint64_t hash = 14695981039346656037u;
    for (std::size_t i = 0; i < world.size(); ++i) {
        world.read(i, place);
        lowest = std::min(lowest, place[2]);
        for (const float value : place) {
            std::uint32_t bits;
            std::memcpy(&bits, &value, 4);
            hash = (hash ^ bits) * 1099511628211u;
        }
    }
    std::sort(times.begin(), times.end());
    std::printf("%-7s %5d boxes %2d threads: first 3 s %7.3f ms, worst %7.3f, at the end %6.3f, awake %4d, all asleep after %5.1f s, lowest %6.1f, errors %d, hash %016llx\n",
                scene.data(), count, threads, mean, times.back(), rest, world.awake(), asleep / 66.0, lowest, errors, static_cast<unsigned long long>(hash));
}

}  // namespace

int main(int argc, char **argv) {
    const bool is_short = argc > 1 && std::string_view(argv[1]) == "short";
    for (const char *scene : {"pile", "towers", "spread", "hills"}) {
        for (const int count : {100, 500, 2000}) {
            for (const int threads : {0, 3, 7}) {
                if (is_short && threads != 0) continue;
                run(scene, count, threads);
            }
        }
    }
}
