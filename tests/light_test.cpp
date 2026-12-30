// Tests of the light compiler without Lua, with rooms whose light can be worked out by hand. Usage: light_test [name]
#include "../src/core/light.hpp"
#include "../src/core/runtime.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace lucid::light;

namespace {

int failures = 0;

#define CHECK(condition)                                                  \
    do {                                                                  \
        if (!(condition)) {                                               \
            std::printf("  %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

#define NEAR(value, expected, tolerance)                                                                                            \
    do {                                                                                                                            \
        const double got = (value), wanted = (expected);                                                                            \
        if (!(std::abs(got - wanted) <= (tolerance))) {                                                                             \
            std::printf("  %s:%d: %s is %.5f, not %.5f\n", __FILE__, __LINE__, #value, got, wanted);                                 \
            ++failures;                                                                                                             \
        }                                                                                                                           \
    } while (0)

struct Shape {
    std::vector<float> corners, colors;
    std::size_t count() const { return corners.size() / 9; }
    // a flat piece from a corner along two edges, its front is where `first x second` points to
    void quad(const Vector &corner, const Vector &first, const Vector &second, float color = 0) {
        const Vector a = corner, b = corner + first, c = corner + first + second, d = corner + second;
        for (const Vector &point : {a, b, c, a, c, d}) corners.insert(corners.end(), {point.x, point.y, point.z});
        colors.insert(colors.end(), 6, color);
    }
    // walls to the inside, for a room
    void room(const Vector &mins, const Vector &maxs, float color) {
        const float x = maxs.x - mins.x, y = maxs.y - mins.y, z = maxs.z - mins.z;
        quad(mins, {x, 0, 0}, {0, y, 0}, color);
        quad({mins.x, mins.y, maxs.z}, {0, y, 0}, {x, 0, 0}, color);
        quad(mins, {0, y, 0}, {0, 0, z}, color);
        quad({maxs.x, mins.y, mins.z}, {0, 0, z}, {0, y, 0}, color);
        quad(mins, {0, 0, z}, {x, 0, 0}, color);
        quad({mins.x, maxs.y, mins.z}, {x, 0, 0}, {0, 0, z}, color);
    }
};

Part part(const Shape &solids, const Shape &skies = {}) { return {solids.corners.data(), solids.colors.data(), solids.count(), skies.corners.data(), skies.count()}; }

const Vector kUp{0, 0, 1}, kDown{0, 0, -1};

float light_at(Baker &baker, const Vector &position, const Vector &normal = kUp) {
    const Sample sample{position, normal};
    Vector light;
    baker.bake(&sample, 1, &light);
    return light.x;
}

Lamp point(const Vector &origin, float brightness) {
    Lamp lamp;
    lamp.origin = origin;
    lamp.color = {brightness, brightness, brightness};
    lamp.quadratic = 1;
    return lamp;
}

// One lamp and one wall.
void lamps() {
    Baker baker;
    Shape wall;
    wall.quad({50, -100, 20}, {0, 200, 0}, {0, 0, 60});
    baker.set_part(1, part(wall));
    const Lamp lamp = point({0, 0, 100}, 10000);
    baker.set_lamps(&lamp, 1);
    baker.update();
    // rays start 1/16 above the floor
    NEAR(light_at(baker, {0, 0, 0}), 1, 0.002);
    NEAR(light_at(baker, {-100, 0, 0}), 0.5 * std::sqrt(0.5), 0.002);
    // the ray to x = 100 is 50 high at the wall, the one to x = 55 is 9 high, the one to x = 400 is 87.5 high
    CHECK(light_at(baker, {100, 0, 0}) == 0);
    CHECK(light_at(baker, {55, 0, 0}) > 0);
    CHECK(light_at(baker, {400, 0, 0}) > 0);
    CHECK(light_at(baker, {0, 0, 0}, kDown) == 0);
    // the same without the wall
    baker.set_part(1, {});
    baker.update();
    CHECK(light_at(baker, {100, 0, 0}) > 0 && baker.size() == 0);

    // the lamp ends at 99
    Lamp limited = lamp;
    limited.radius = 99;
    baker.set_lamps(&limited, 1);
    CHECK(light_at(baker, {0, 0, 0}) == 0 && light_at(baker, {0, 0, 10}) > 0);
}

void spots() {
    Baker baker;
    Lamp lamp = point({0, 0, 100}, 10000);
    lamp.kind = LampKind::Spot;
    lamp.normal = kDown;
    lamp.inner = 0.9f;
    lamp.outer = 0.7f;
    baker.set_lamps(&lamp, 1);
    baker.update();
    NEAR(light_at(baker, {0, 0, 0}), 1, 0.002);
    // cosine 0.8 at x = 75: half of the way between the cones, distance 125, once for the floor and once for the lamp
    NEAR(light_at(baker, {75, 0, 0}), 0.5 * 0.8 * 0.8 * 0.64, 0.002);
    CHECK(light_at(baker, {105, 0, 0}) == 0);
    lamp.exponent = 2;
    baker.set_lamps(&lamp, 1);
    NEAR(light_at(baker, {75, 0, 0}), 0.25 * 0.8 * 0.8 * 0.64, 0.002);

    // a light that is a surface lies in the ceiling it belongs to
    Shape ceiling;
    ceiling.quad({-100, -100, 100}, {0, 200, 0}, {200, 0, 0});
    baker.set_part(1, part(ceiling));
    baker.update();
    lamp.kind = LampKind::Surface;
    baker.set_lamps(&lamp, 1);
    NEAR(light_at(baker, {0, 0, 0}), 1, 0.002);
    NEAR(light_at(baker, {100, 0, 0}), 0.5 * 0.5, 0.002);
}

void sun() {
    Baker baker;
    Shape roof, sky;
    // a roof over x < 0, the sky above of everything, something behind the sky
    roof.quad({-1000, -1000, 100}, {1000, 0, 0}, {0, 2000, 0});
    roof.quad({-1000, -1000, 600}, {2000, 0, 0}, {0, 2000, 0});
    sky.quad({-1000, -1000, 500}, {0, 2000, 0}, {2000, 0, 0});
    baker.set_part(1, part(roof, sky));
    Lamp lamp;
    lamp.kind = LampKind::Sun;
    lamp.normal = {0.6f, 0, -0.8f};
    lamp.color = {1, 1, 1};
    baker.set_lamps(&lamp, 1);
    baker.update();
    // it comes from the left, the shadow of the edge at x = 0 is at x = 75
    CHECK(light_at(baker, {70, 0, 0}) == 0);
    NEAR(light_at(baker, {80, 0, 0}), 0.8, 0.0001);
    CHECK(light_at(baker, {80, 0, 0}, {1, 0, 0}) == 0);
    // no sky there
    CHECK(light_at(baker, {2000, 0, 0}) == 0);
    // a sun that is not a point has soft edges
    lamp.outer = 0.1f;
    baker.set_lamps(&lamp, 1);
    const float before = light_at(baker, {68, 0, 0}), middle = light_at(baker, {75, 0, 0}), after = light_at(baker, {82, 0, 0});
    CHECK(before > 0 && before < middle && middle < after && after < 0.8f);
    NEAR(middle, 0.4, 0.08);
    CHECK(light_at(baker, {40, 0, 0}) == 0);
    NEAR(light_at(baker, {110, 0, 0}), 0.8, 0.0001);
}

void sky() {
    Baker baker;
    Shape none, ceiling, wall;
    ceiling.quad({-50000, -50000, 50000}, {0, 100000, 0}, {100000, 0, 0});
    ceiling.quad({-50000, -50000, -50000}, {0, 100000, 0}, {0, 0, 100000});
    ceiling.quad({50000, -50000, -50000}, {0, 0, 100000}, {0, 100000, 0});
    ceiling.quad({-50000, -50000, -50000}, {0, 0, 100000}, {100000, 0, 0});
    ceiling.quad({-50000, 50000, -50000}, {100000, 0, 0}, {0, 0, 100000});
    baker.set_part(1, part(none, ceiling));
    Lamp lamp;
    lamp.kind = LampKind::Sky;
    lamp.color = {1, 1, 1};
    baker.set_lamps(&lamp, 1);
    baker.update();
    NEAR(light_at(baker, {0, 0, 0}), 1, 0.0001);
    // a black wall as good as endless hides one half
    wall.quad({-1, -40000, -100}, {0, 80000, 0}, {0, 0, 40000});
    baker.set_part(2, part(wall));
    baker.update();
    NEAR(light_at(baker, {0, 0, 0}), 0.5, 0.03);
    // a white floor in the sky gives its light to a ceiling over it: 1 for the floor, all of it comes back
    Shape floor;
    floor.quad({-40000, -40000, 0}, {80000, 0, 0}, {0, 80000, 0}, 0.5f);
    baker.set_part(2, part(floor));
    baker.update();
    NEAR(light_at(baker, {0, 0, 10}, kDown), 0.5, 0.01);
}

// In a closed room everything gets the same: every bounce has `color` of the one before, direct light is spread over all walls.
void bounces() {
    Baker baker;
    Shape room;
    room.room({0, 0, 0}, {512, 512, 512}, 0.5f);
    baker.set_part(7, part(room));
    const Lamp lamp = point({256, 256, 256}, 65536);
    baker.set_lamps(&lamp, 1);
    baker.update();
    // the average over the walls of a cube around a lamp: 4 pi of the lamp through 6 sides of 512 x 512
    const double average = 65536 * 4 * 3.14159265 / (6 * 512.0 * 512.0);
    std::vector<Vector> places;
    for (int x = 32; x < 512; x += 64) {
        for (int y = 32; y < 512; y += 64) places.push_back({static_cast<float>(x), static_cast<float>(y), 0});
    }
    const auto mean = [&](std::uint32_t count) {
        baker.set_options({1024, count});
        double sum = 0;
        for (const Vector &place : places) sum += light_at(baker, place);
        return sum / static_cast<double>(places.size());
    };
    NEAR(mean(0), average, average * 0.02);
    NEAR(mean(1), average * 1.5, average * 0.08);
    NEAR(mean(2), average * 1.75, average * 0.1);
    NEAR(mean(8), average * 2, average * 0.12);

    // light does not come through the walls
    CHECK(light_at(baker, {600, 256, 256}, {-1, 0, 0}) == 0);
    // a black room has only the lamp
    Shape black;
    black.room({0, 0, 0}, {512, 512, 512}, 0);
    baker.set_part(7, part(black));
    baker.update();
    NEAR(mean(8), average, average * 0.02);
}

// The light of a place never depends on what was asked before, and a floor with boxes on it is not dark next to them.
void order() {
    Shape room;
    room.room({0, 0, 0}, {512, 512, 512}, 0.5f);
    const Lamp lamp = point({200, 300, 400}, 65536);
    std::vector<Vector> places;
    for (int i = 0; i < 40; ++i) places.push_back({static_cast<float>(13 + i * 97 % 480), static_cast<float>(7 + i * 211 % 490), 0});
    const auto start = [&](Baker &baker) {
        baker.set_part(7, part(room));
        baker.set_lamps(&lamp, 1);
        baker.update();
    };
    Baker forward, backward;
    start(forward);
    start(backward);
    std::vector<float> first, second(places.size());
    for (const Vector &place : places) first.push_back(light_at(forward, place));
    for (std::size_t i = places.size(); i-- > 0;) second[i] = light_at(backward, places[i]);
    for (std::size_t i = 0; i < places.size(); ++i) CHECK(first[i] > 0 && first[i] == second[i]);
    CHECK(forward.patches() == backward.patches());
}

void skybox() {
    Baker baker;
    Shape solids, sky;
    sky.quad({-1000, -1000, 500}, {0, 2000, 0}, {2000, 0, 0});
    // the small room is 10000 higher, a roof there covers x > 0
    sky.quad({-100, -100, 10100}, {0, 200, 0}, {200, 0, 0});
    solids.quad({0, -100, 10050}, {100, 0, 0}, {0, 200, 0});
    baker.set_part(1, part(solids, sky));
    Lamp lamp;
    lamp.kind = LampKind::Sun;
    lamp.normal = kDown;
    lamp.color = {1, 1, 1};
    baker.set_lamps(&lamp, 1);
    baker.update();
    CHECK(light_at(baker, {160, 0, 0}) == 1);
    const Skybox box{{0, 0, 10000}, 16, {-100, -100, 9900}, {100, 100, 10100}};
    baker.set_skybox(box);
    CHECK(light_at(baker, {160, 0, 0}) == 0 && light_at(baker, {-160, 0, 0}) == 1);
    // inside of it only the roof itself counts
    CHECK(light_at(baker, {-10, 0, 10000}) == 1 && light_at(baker, {10, 0, 10000}) == 0 && light_at(baker, {10, 0, 10060}) == 1);
}

// Chunks, one tree and every triangle one after the other have the same answer.
void random_triangles() {
    std::mt19937 random(3);
    const auto number = [&](float limit) { return (static_cast<float>(random() >> 8) / 8388608.0f - 1) * limit; };
    std::vector<float> corners;
    for (int i = 0; i < 3000; ++i) {
        const Vector center{number(500), number(500), number(500)};
        for (int corner = 0; corner < 3; ++corner) corners.insert(corners.end(), {center.x + number(40), center.y + number(40), center.z + number(40)});
    }
    Scene chunks, whole;
    for (std::uint32_t i = 0; i < 30; ++i) chunks.set(i * 7, std::make_shared<const Chunk>(&corners[i * 900], 100));
    whole.set(1, std::make_shared<const Chunk>(corners.data(), 3000));
    chunks.update();
    whole.update();
    int wrong = 0, hits = 0;
    for (int i = 0; i < 2000; ++i) {
        const Vector from{number(600), number(600), number(600)};
        Vector way{number(1), number(1), number(1)};
        way = way * (1 / std::sqrt(dot(way, way)));
        double nearest = 2000;
        for (std::size_t t = 0; t < corners.size(); t += 9) {
            const double d[3] = {way.x, way.y, way.z}, o[3] = {from.x, from.y, from.z};
            double e[3], f[3], s[3];
            for (std::size_t k = 0; k < 3; ++k) {
                e[k] = static_cast<double>(corners[t + 3 + k]) - corners[t + k];
                f[k] = static_cast<double>(corners[t + 6 + k]) - corners[t + k];
                s[k] = o[k] - corners[t + k];
            }
            const double p[3] = {d[1] * f[2] - d[2] * f[1], d[2] * f[0] - d[0] * f[2], d[0] * f[1] - d[1] * f[0]};
            const double size = e[0] * p[0] + e[1] * p[1] + e[2] * p[2];
            const double q[3] = {s[1] * e[2] - s[2] * e[1], s[2] * e[0] - s[0] * e[2], s[0] * e[1] - s[1] * e[0]};
            const double u = (s[0] * p[0] + s[1] * p[1] + s[2] * p[2]) / size, v = (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]) / size;
            const double reach = (f[0] * q[0] + f[1] * q[1] + f[2] * q[2]) / size;
            if (u >= 0 && v >= 0 && u + v <= 1 && reach > 0 && reach < nearest) nearest = reach;
        }
        const bool expected = nearest < 2000;
        hits += expected;
        for (const Scene *scene : {&chunks, &whole}) {
            Hit hit;
            const bool found = scene->cast(from, way, 2000, hit);
            wrong += found != expected || scene->blocked(from, way, 2000) != expected || (found && std::abs(hit.distance - nearest) > 0.02);
            // shorter rays end before it
            if (found) wrong += scene->blocked(from, way, hit.distance * 0.99f);
        }
    }
    CHECK(hits > 500);
    CHECK(wrong == 0);
}

template <class T>
void put(std::string &data, const T &value) {
    data.append(reinterpret_cast<const char *>(&value), sizeof(T));
}

std::string record(std::uint32_t id, const Shape &solids, const Shape &skies = {}) {
    std::string data;
    for (const std::uint32_t number : {1u, id, static_cast<std::uint32_t>(solids.count()), static_cast<std::uint32_t>(skies.count())}) put(data, number);
    for (const std::vector<float> *list : {&solids.corners, &solids.colors, &skies.corners}) {
        for (const float value : *list) put(data, value);
    }
    return data;
}

std::string lamp_record(const std::vector<Lamp> &lamps) {
    std::string data;
    put(data, 2u);
    put(data, static_cast<std::uint32_t>(lamps.size()));
    for (const Lamp &lamp : lamps) put(data, lamp);
    return data;
}

void bytes() {
    Baker baker;
    Shape room;
    room.room({0, 0, 0}, {512, 512, 512}, 0.5f);
    std::string all = record(3, room) + lamp_record({point({256, 256, 256}, 65536)});
    put(all, 4u);
    put(all, 128u);
    put(all, 2u);
    CHECK(baker.change(all) && baker.size() == 1);
    std::string places, light;
    put(places, 0u);
    put(places, 1u);
    put(places, Sample{{100, 100, 0}, kUp});
    put(places, Sample{{100, 0, 100}, {0, 1, 0}});
    CHECK(baker.bake(places, light) && light.size() == 24);
    float value = 0;
    std::memcpy(&value, light.data(), 4);
    CHECK(value > 0 && value == light_at(baker, {100, 100, 0}));

    // the four normals of a surface with bumps: the first one is as before, all of them see the same
    std::string bumps;
    put(bumps, 0u);
    put(bumps, 4u);
    const float side = std::sqrt(2.0f / 3), up = std::sqrt(1.0f / 3);
    for (const Vector &vector : {Vector{100, 100, 0}, kUp, Vector{side, 0, up}, Vector{-side / 2, side * 0.8660254f, up}, Vector{-side / 2, -side * 0.8660254f, up}}) put(bumps, vector);
    CHECK(baker.bake(bumps, light) && light.size() == 48);
    float four[12] = {};
    if (light.size() == 48) std::memcpy(four, light.data(), 48);
    CHECK(four[0] == value);
    // the lamp is at the side of x and y
    CHECK(four[3] > four[9] && four[6] > four[9] && four[9] > 0);
    // a lamp that can be switched is in its own light only
    Lamp switched = point({100, 100, 100}, 10000);
    switched.style = 32;
    CHECK(baker.change(lamp_record({point({256, 256, 256}, 65536), switched})));
    CHECK(light_at(baker, {100, 100, 0}) == value);
    std::string styled;
    put(styled, 32u);
    put(styled, 1u);
    put(styled, Sample{{100, 100, 0}, kUp});
    CHECK(baker.bake(styled, light) && light.size() == 12);
    float alone = 0;
    std::memcpy(&alone, light.data(), 4);
    NEAR(alone, 1, 0.002);

    // broken ones change nothing
    for (std::size_t size = 1; size < all.size(); size += 7) {
        // the end of a record is fine
        if (size != record(3, room).size() && size != all.size() - 12) CHECK(!baker.change(std::string_view(all).substr(0, size)));
    }
    const auto with = [&](std::size_t at, float number) {
        std::string copy = all;
        std::memcpy(&copy[at], &number, 4);
        return copy;
    };
    CHECK(!baker.change(with(16, std::numeric_limits<float>::quiet_NaN())) && !baker.change(with(16, std::numeric_limits<float>::infinity())) && !baker.change(with(16, 1e30f)));
    CHECK(!baker.change(std::string("\5\0\0\0", 4)) && !baker.change(std::string("\1\0\0\0\1\0\0\0\xff\xff\xff\xff\xff\xff\xff\xff", 16)));
    CHECK(light_at(baker, {100, 100, 0}) == value && baker.size() == 1);
    CHECK(!baker.bake(places.substr(0, places.size() - 1), light) && !baker.bake(places.substr(0, 7), light) && !baker.bake(std::string("\0\0\0\0\5\0\0\0", 8), light));
    std::string wrong = places;
    put(wrong, Sample{{1, 2, std::numeric_limits<float>::quiet_NaN()}, kUp});
    CHECK(!baker.bake(wrong, light));
    // no triangles remove it
    CHECK(baker.change(record(3, {})) && baker.size() == 0);
    CHECK(baker.bake(places.substr(0, 8), light) && light.empty());
}

// The same light, whoever comes first.
void threads() {
    Shape room;
    room.room({0, 0, 0}, {2048, 2048, 256}, 0.5f);
    for (int i = 0; i < 40; ++i) room.quad({static_cast<float>(i * 47), static_cast<float>(i * 31 % 1900), 0}, {0, 60, 0}, {0, 0, 100}, 0.3f);
    Baker baker;
    const std::string data = record(1, room) + lamp_record({point({300, 300, 200}, 60000), point({1700, 1500, 200}, 90000)});
    CHECK(baker.change(data));
    std::vector<std::string> jobs(24), results(24);
    for (std::size_t job = 0; job < jobs.size(); ++job) {
        put(jobs[job], 0u);
        put(jobs[job], 1u);
        for (int i = 0; i < 200; ++i) put(jobs[job], Sample{{static_cast<float>((i % 20) * 100 + 13), static_cast<float>(i / 20 * 90) + static_cast<float>(job) * 40 + 7, 0}, kUp});
    }
    std::vector<std::thread> workers;
    for (std::size_t worker = 0; worker < 6; ++worker) {
        workers.emplace_back([&, worker] {
            for (std::size_t job = worker; job < jobs.size(); job += 6) baker.bake(jobs[job], results[job]);
        });
    }
    for (std::thread &worker : workers) worker.join();
    for (std::size_t job = 0; job < jobs.size(); ++job) {
        std::string again;
        CHECK(results[job].size() == 2400 && baker.bake(jobs[job], again) && again == results[job]);
    }
}

// The way of the module: jobs and events.
void jobs() {
    using namespace std::chrono_literals;
    lucid::Runtime runtime;
    const auto wait = [&](lucid::Id id) -> std::optional<lucid::Event> {
        for (int i = 0; i < 20000; ++i) {
            while (auto event = runtime.poll()) {
                if (event->id == id) return event;
            }
            std::this_thread::sleep_for(1ms);
        }
        return std::nullopt;
    };
    const lucid::Id scene = runtime.open_light();
    CHECK(scene != 0 && runtime.bake_light(scene + 1, "") == 0);
    Shape room;
    room.room({0, 0, 0}, {512, 512, 512}, 0.5f);
    const std::string data = record(1, room) + lamp_record({point({256, 256, 256}, 65536)});
    auto event = wait(runtime.change_light(scene, data));
    CHECK(event && !event->failed && event->data.empty());
    event = wait(runtime.change_light(scene, "broken"));
    CHECK(event && event->failed && !event->data.empty());
    std::string places;
    put(places, 0u);
    put(places, 1u);
    for (int i = 0; i < 20000; ++i) put(places, Sample{{static_cast<float>(i % 500 + 5), static_cast<float>(i / 50 + 5), 0}, kUp});
    event = wait(runtime.bake_light(scene, std::string_view(places).substr(0, 2408)));
    CHECK(event && !event->failed && event->data.size() == 1200);
    // changes while it is used, and closed in the middle: every job still has its answer
    std::vector<lucid::Id> ids;
    for (int i = 0; i < 12; ++i) ids.push_back(i % 4 == 3 ? runtime.change_light(scene, data) : runtime.bake_light(scene, places));
    std::this_thread::sleep_for(20ms);
    CHECK(runtime.close_light(scene) && !runtime.close_light(scene) && runtime.bake_light(scene, places) == 0);
    std::size_t answers = 0;
    for (int i = 0; i < 20000 && answers < ids.size(); ++i) {
        while (runtime.poll()) ++answers;
        std::this_thread::sleep_for(1ms);
    }
    CHECK(answers == ids.size());
    // there is an end to scenes, and the runtime does not wait for work nobody wants
    std::vector<lucid::Id> scenes;
    while (const lucid::Id id = runtime.open_light()) scenes.push_back(id);
    CHECK(scenes.size() == 16);
    CHECK(wait(runtime.change_light(scenes[0], data)).has_value());
    for (int i = 0; i < 40; ++i) runtime.bake_light(scenes[0], places);
}

}  // namespace

int main(int argc, char **argv) {
    const std::pair<const char *, void (*)()> tests[] = {
        {"lamps", lamps}, {"spots", spots}, {"sun", sun}, {"sky", sky}, {"bounces", bounces}, {"order", order}, {"skybox", skybox}, {"random", random_triangles}, {"bytes", bytes}, {"threads", threads}, {"jobs", jobs},
    };
    for (const auto &[label, test] : tests) {
        if (argc > 1 && std::strcmp(argv[1], label) != 0) continue;
        const int before = failures;
        test();
        std::printf("%s: %s\n", label, failures == before ? "ok" : "FAILED");
        std::fflush(stdout);
    }
    return failures == 0 ? 0 : 1;
}
