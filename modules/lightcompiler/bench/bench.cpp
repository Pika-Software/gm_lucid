// How many rays per second against a map. Usage: bench file [threads]. The file: numbers of triangles and luxels, corners, positions + normals.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <tuple>

#include "rays.hpp"

using namespace lucid::light;

namespace {
double now() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::vector<char> read(const char *path) {
    std::vector<char> data;
    if (std::FILE *file = std::fopen(path, "rb")) {
        std::fseek(file, 0, SEEK_END);
        data.resize(static_cast<std::size_t>(std::ftell(file)));
        std::rewind(file);
        data.resize(std::fread(data.data(), 1, data.size(), file));
        std::fclose(file);
    }
    return data;
}

Vector around(const Vector &normal, float a, float b) {
    const float r = std::sqrt(a), turn = 6.2831853f * b;
    const Vector side = std::abs(normal.x) > 0.5f ? Vector{0, 1, 0} : Vector{1, 0, 0};
    Vector x = cross(side, normal);
    x = x * (1 / std::sqrt(dot(x, x)));
    const Vector y = cross(normal, x);
    return x * (r * std::cos(turn)) + y * (r * std::sin(turn)) + normal * std::sqrt(std::max(1 - a, 0.0f));
}
}  // namespace

int main(int count, char **arguments) {
    const std::vector<char> data = read(arguments[1]);
    if (data.size() < 8) return 1;
    std::uint32_t triangles = 0, luxels = 0;
    std::memcpy(&triangles, data.data(), 4);
    std::memcpy(&luxels, data.data() + 4, 4);
    std::vector<float> corners(triangles * 9), places(luxels * 6);
    std::memcpy(corners.data(), data.data() + 8, corners.size() * 4);
    std::memcpy(places.data(), data.data() + 8 + corners.size() * 4, places.size() * 4);

    double start = now();
    std::map<std::tuple<int, int, int>, std::vector<float>> cells;
    for (std::size_t i = 0; i < triangles; ++i) {
        const float *at = &corners[i * 9];
        const auto cell = [&](int axis) { return static_cast<int>(std::floor((at[axis] + at[axis + 3] + at[axis + 6]) / 3 / 1024)); };
        std::vector<float> &list = cells[{cell(0), cell(1), cell(2)}];
        list.insert(list.end(), at, at + 9);
    }
    Scene scene, whole;
    std::uint32_t id = 0;
    std::size_t bytes = 0;
    double longest = 0;
    start = now();
    for (const auto &[_, list] : cells) {
        const double begun = now();
        const auto chunk = std::make_shared<const Chunk>(list.data(), list.size() / 9);
        longest = std::max(longest, now() - begun);
        bytes += chunk->bytes();
        scene.set(id++, chunk);
    }
    scene.update();
    std::printf("%zu chunks in %.1f ms, the longest %.2f ms, %.1f MiB\n", scene.size(), now() - start, longest, static_cast<double>(bytes) / 1048576);
    start = now();
    whole.set(0, std::make_shared<const Chunk>(corners.data(), triangles));
    whole.update();
    std::printf("one tree in %.1f ms\n", now() - start);

    std::mt19937 random(1);
    const auto part = [&] { return static_cast<float>(random() >> 8) / 16777216.0f; };
    struct Shot {
        Vector from, direction;
    };
    const auto shots = [&](bool is_sun, std::size_t total) {
        std::vector<Shot> list(total);
        for (std::size_t i = 0; i < total; ++i) {
            // 64 rays from the same luxel, neighbours after it
            const float *at = &places[((i / 64) * 7919 % luxels) * 6];
            if (is_sun) at = &places[(i * 3 % luxels) * 6];
            const Vector normal{at[3], at[4], at[5]};
            list[i].from = Vector{at[0], at[1], at[2]} + normal * 0.5f;
            list[i].direction = is_sun ? Vector{0.4243f, 0.5657f, 0.7071f} : around(normal, part(), part());
        }
        return list;
    };
    const std::vector<Shot> bounce = shots(false, 1000000), sun = shots(true, 1000000);

    // against every triangle, one after the other
    int wrong = 0, hits = 0;
    for (int i = 0; i < 300; ++i) {
        const Shot &shot = bounce[static_cast<std::size_t>(i) * 3331];
        float nearest = 65536;
        for (std::size_t t = 0; t < triangles; ++t) {
            const float *at = &corners[t * 9];
            const Vector a{at[0], at[1], at[2]}, e = Vector{at[3], at[4], at[5]} - a, f = Vector{at[6], at[7], at[8]} - a;
            const Vector p = cross(shot.direction, f);
            const double size = dot(e, p);
            if (std::abs(size) < 1e-9) continue;
            const Vector way = shot.from - a, q = cross(way, e);
            const double u = dot(way, p) / size, v = dot(shot.direction, q) / size, far = dot(f, q) / size;
            if (u >= 0 && v >= 0 && u + v <= 1 && far > 0 && far < nearest) nearest = static_cast<float>(far);
        }
        for (const Scene *one : {&scene, &whole}) {
            Hit hit;
            hit.distance = 65536;
            one->cast(shot.from, shot.direction, 65536, hit);
            wrong += std::abs(hit.distance - nearest) > 0.01f * std::max(1.0f, nearest * 0.001f) || one->blocked(shot.from, shot.direction, 65536) != (nearest < 65536);
        }
        hits += nearest < 65536;
    }
    std::printf("%d of 600 wrong, %d of 300 hit something\n", wrong, hits);

    const auto measure = [&](const char *name, const Scene &one, const std::vector<Shot> &list, bool is_any, unsigned threads) {
        double best = 1e30;
        std::vector<std::size_t> sums(threads);
        for (int round = 0; round < 3; ++round) {
            const double begun = now();
            const auto work = [&](unsigned number) {
                std::size_t sum = 0;
                for (std::size_t i = list.size() * number / threads; i < list.size() * (number + 1) / threads; ++i) {
                    Hit hit;
                    sum += is_any ? one.blocked(list[i].from, list[i].direction, 65536) : one.cast(list[i].from, list[i].direction, 65536, hit);
                }
                sums[number] = sum;
            };
#ifdef __EMSCRIPTEN__
            work(0);
#else
            std::vector<std::thread> workers;
            for (unsigned i = 0; i < threads; ++i) workers.emplace_back(work, i);
            for (std::thread &worker : workers) worker.join();
#endif
            best = std::min(best, now() - begun);
        }
        std::size_t sum = 0;
        for (const std::size_t one_sum : sums) sum += one_sum;
        std::printf("  %-28s %2u threads: %6.2f million rays/s, 100000 in %6.1f ms ( %zu%% hit )\n", name, threads, static_cast<double>(list.size()) / best / 1000, best / 10, sum * 100 / list.size());
    };
    const unsigned threads = count > 2 ? static_cast<unsigned>(std::atoi(arguments[2])) : 1;
    measure("bounces, first hit, chunks", scene, bounce, false, threads);
    measure("bounces, first hit, one tree", whole, bounce, false, threads);
    measure("bounces, any hit, chunks", scene, bounce, true, threads);
    measure("sun, any hit, chunks", scene, sun, true, threads);
    return wrong == 0 ? 0 : 1;
}
