// Tests of the noise without Lua. The reference numbers are from the Rust version Dreamwork used before. Usage: noise_test [name]
#include "../src/core/noise.hpp"
#include "../src/core/runtime.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace lucid::noise;

namespace {

int failures = 0;

#define CHECK(condition)                                                  \
    do {                                                                  \
        if (!(condition)) {                                               \
            std::printf("  %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

std::vector<double> numbers(kMost);

// a job of `modules/procedural/test/procedural.test.mjs`
void same_worlds() {
    std::uint64_t hash = 0xcbf29ce484222325;
    std::size_t total = 0;
    const auto add = [&](int count) {
        CHECK(count > 0);
        total += static_cast<std::size_t>(count);
        const auto *bytes = reinterpret_cast<const unsigned char *>(numbers.data());
        for (std::size_t i = 0; i < static_cast<std::size_t>(count) * sizeof(double); ++i) hash = (hash ^ bytes[i]) * 0x100000001b3;
    };
    for (std::uint32_t algorithm = 0; algorithm <= 10; ++algorithm) {
        for (const std::uint32_t size : {0u, 256u, 4096u}) {
            if (size != 0 && algorithm > 4) continue;
            for (const int octaves : {1, 4}) {
                for (const bool is_flat : {true, false}) {
                    add(fill({1764341076, algorithm, size, octaves, 0.125, 2.1, 0.45, -4.25, 2, is_flat ? 0 : -1.5, 17, 9, is_flat ? 1u : 3u, is_flat}, numbers.data()));
                }
            }
        }
    }
    const struct {
        int candidates;
        double size, distance;
    } kinds[] = {{16, 4, 0}, {1, 1, 0}, {1, 1, 1.5}, {1, 7.3, 0.4}};
    for (const auto &[candidates, size, distance] : kinds) add(scatter({1764341076, candidates, size, distance, -30, -20, 31, 17.5}, numbers.data()));
    CHECK(total == 35666);
    CHECK(hash == 0x6140abcd56025153);
    if (hash != 0x6140abcd56025153) std::printf("  hash %016llx\n", static_cast<unsigned long long>(hash));
}

void limits() {
    const auto grid = [](auto change) {
        Grid value;
        value.width = value.height = 1;
        change(value);
        return fill(value, numbers.data());
    };
    CHECK(grid([](Grid &) {}) == 1);
    CHECK(grid([](Grid &value) { value.width = 0; }) == 0);
    CHECK(grid([](Grid &value) { value.size = 300; }) == kBroken);
    CHECK(grid([](Grid &value) { value.width = value.height = value.depth = 65536; }) == kBroken);
    CHECK(grid([](Grid &value) { value.width = value.height = 1024; }) == static_cast<int>(kMost));
    CHECK(grid([](Grid &value) { value.width = 1025, value.height = 1024; }) == kBroken);
    CHECK(grid([](Grid &value) { value.x = 1e16; }) == kTooFar);
    CHECK(grid([](Grid &value) { value.algorithm = 5, value.x = 1e16; }) == kBroken);
    CHECK(grid([](Grid &value) { value.algorithm = 11; }) == kBroken);
    CHECK(scatter({1, 1, 1, 0, -1e9, -1e9, 1e9, 1e9}, numbers.data()) == kBroken);
    CHECK(scatter({1, 1, 1, 0, 0, 0, 0, 0}, numbers.data()) == 0);
}

// several threads at the same time, each with another table
void jobs() {
    using namespace std::chrono_literals;
    lucid::Runtime runtime;
    std::vector<std::pair<lucid::Id, Grid>> ids;
    for (std::uint32_t i = 0; i < 64; ++i) {
        Grid grid{i / 3, i % 11, i % 11 < 5 && i % 2 == 0 ? 256u << i % 3 : 0, 3, 0.1, 2, 0.5, 3, 4, 0, 32, 32, 1, true};
        ids.emplace_back(runtime.run_noise(grid), grid);
        CHECK(ids.back().first != 0);
    }
    const lucid::Id broken = runtime.run_noise(Points{1, 5, 1, 0, 0, 0, 1, 1});
    std::size_t answers = 0;
    for (int i = 0; i < 10000 && answers <= ids.size(); ++i) {
        while (const auto event = runtime.poll()) {
            ++answers;
            if (event->id == broken) {
                CHECK(event->failed && event->data == "broken");
                continue;
            }
            for (const auto &[id, grid] : ids) {
                if (id != event->id) continue;
                const int count = fill(grid, numbers.data());
                CHECK(!event->failed && event->data.size() == static_cast<std::size_t>(count) * 8 && std::memcmp(event->data.data(), numbers.data(), event->data.size()) == 0);
            }
        }
        std::this_thread::sleep_for(1ms);
    }
    CHECK(answers == ids.size() + 1);
}

}  // namespace

int main(int argc, char **argv) {
    const std::pair<const char *, void (*)()> tests[] = {{"same worlds", same_worlds}, {"limits", limits}, {"jobs", jobs}};
    for (const auto &[label, test] : tests) {
        if (argc > 1 && std::strcmp(argv[1], label) != 0) continue;
        const int before = failures;
        test();
        std::printf("%s: %s\n", label, failures == before ? "ok" : "FAILED");
        std::fflush(stdout);
    }
    return failures == 0 ? 0 : 1;
}
