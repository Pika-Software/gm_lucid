// Tests of the sounds and the scene without Lua. Usage: audio_test [name], audio_test --bench, audio_test --play <file> to hear one,
// audio_test --decode <file> prints rate, channels and frames and writes the samples to stdout
#include "../src/core/audio.hpp"
#include "../src/core/runtime.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

using namespace lucid::audio;
using namespace std::string_literals;
using Clock = std::chrono::steady_clock;

namespace {

int failures = 0;

#define CHECK(condition)                                                  \
    do {                                                                  \
        if (!(condition)) {                                               \
            std::printf("  %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

std::string number(std::size_t value, int size) {
    std::string out;
    for (int i = 0; i < size; ++i) out += static_cast<char>(value >> (8 * i));
    return out;
}

std::string wav(std::uint32_t rate, std::uint32_t channels, const std::vector<std::int16_t> &samples) {
    std::string data(reinterpret_cast<const char *>(samples.data()), samples.size() * 2);
    return "RIFF" + number(36 + data.size(), 4) + "WAVEfmt " + number(16, 4) + number(1, 2) + number(channels, 2) + number(rate, 4) + number(rate * channels * 2, 4) +
           number(channels * 2, 2) + number(16, 2) + "data" + number(data.size(), 4) + data;
}

SoundPtr tone(double hertz, double seconds, std::uint32_t rate = kRate, std::uint32_t channels = 1, double level = 0.5) {
    auto sound = std::make_shared<Sound>();
    sound->rate = rate;
    sound->channels = channels;
    const auto frames = static_cast<std::size_t>(seconds * rate);
    for (std::size_t i = 0; i < frames; ++i) {
        for (std::uint32_t c = 0; c < channels; ++c) sound->samples.push_back(static_cast<std::int16_t>(std::lround(32767 * level * std::sin(6.283185307179586 * hertz * static_cast<double>(i) / rate))));
    }
    return sound;
}

SoundPtr noise(double seconds) {
    std::mt19937 random(1);
    auto sound = std::make_shared<Sound>();
    sound->rate = kRate;
    sound->channels = 1;
    for (std::size_t i = 0; i < static_cast<std::size_t>(seconds * kRate); ++i) sound->samples.push_back(static_cast<std::int16_t>(static_cast<int>(random() % 16384) - 8192));
    return sound;
}

// An engine and what it says.
struct Scene {
    std::mutex mutex;
    std::condition_variable changed;
    bool ready = false;
    std::string backend, error;
    std::set<Id> ended;
    std::map<Id, Trace> traces;
    std::unique_ptr<Engine> engine;

    explicit Scene(Settings settings) {
        Listener listener;
        listener.ready = [this](std::string name) { tell([&] { ready = true; backend = name; }); };
        listener.failed = [this](std::string message) { tell([&] { error = message; }); };
        listener.ended = [this](Id id) { tell([&] { CHECK(ended.insert(id).second); }); };
        listener.traced = [this](Id id, const Trace &trace) { tell([&] { traces[id] = trace; }); };
        engine = std::make_unique<Engine>(settings, listener);
        CHECK(wait([&] { return ready || !error.empty(); }));
        if (!error.empty()) std::printf("  %s\n", error.c_str());
        CHECK(error.empty());
    }
    template <typename Function>
    void tell(Function function) {
        std::lock_guard<std::mutex> lock(mutex);
        function();
        changed.notify_all();
    }
    template <typename Condition>
    bool wait(Condition condition, int seconds = 30) {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(seconds), condition);
    }
    std::vector<float> render(double seconds) {
        std::vector<float> out(static_cast<std::size_t>(seconds * kRate) * 2);
        CHECK(engine->render(out.data(), out.size() / 2));
        for (const float value : out) {
            if (!(std::abs(value) <= 1)) {
                CHECK(std::abs(value) <= 1);
                break;
            }
        }
        return out;
    }
    Trace trace(Id id, Vector from, Vector to) {
        engine->trace(id, from, to);
        CHECK(wait([&] { return traces.count(id) == 1; }));
        return traces[id];
    }
};

Settings offline(bool reverb = false) {
    Settings settings;
    settings.output = Output::None;
    settings.reverb = reverb;
    return settings;
}

// Root of the mean square from `from` to `to` seconds. Channel 0, 1 or both.
double level(const std::vector<float> &samples, double from, double to, int channel = -1) {
    double sum = 0;
    std::size_t count = 0;
    for (std::size_t i = static_cast<std::size_t>(from * kRate) * 2; i < std::min(samples.size(), static_cast<std::size_t>(to * kRate) * 2); ++i) {
        if (channel >= 0 && static_cast<int>(i % 2) != channel) continue;
        sum += samples[i] * samples[i];
        ++count;
    }
    return std::sqrt(sum / static_cast<double>(std::max<std::size_t>(count, 1)));
}

// How strong one tone is.
double strength(const std::vector<float> &samples, double hertz, double from, double to) {
    double real = 0, imaginary = 0;
    const auto first = static_cast<std::size_t>(from * kRate), last = static_cast<std::size_t>(to * kRate);
    for (std::size_t i = first; i < last; ++i) {
        const double angle = 6.283185307179586 * hertz * static_cast<double>(i) / kRate;
        real += samples[i * 2] * std::cos(angle);
        imaginary += samples[i * 2] * std::sin(angle);
    }
    return 2 * std::sqrt(real * real + imaginary * imaginary) / static_cast<double>(last - first);
}

// A wall or a room as a box, `values` like Mesh.
Mesh box(Vector low, Vector high, std::vector<float> values) {
    Mesh mesh;
    for (int i = 0; i < 8; ++i) {
        mesh.vertices.push_back(i & 1 ? high.x : low.x);
        mesh.vertices.push_back(i & 2 ? high.y : low.y);
        mesh.vertices.push_back(i & 4 ? high.z : low.z);
    }
    mesh.triangles = {0, 1, 3, 0, 3, 2, 4, 5, 7, 4, 7, 6, 0, 1, 5, 0, 5, 4, 2, 3, 7, 2, 7, 6, 0, 2, 6, 0, 6, 4, 1, 3, 7, 1, 7, 5};
    mesh.materials.assign(12, 0);
    mesh.values = std::move(values);
    return mesh;
}
const std::vector<float> kConcrete{0.05f, 0.07f, 0.08f, 0.05f, 0.015f, 0.002f, 0.001f};

void decoding() {
    std::vector<std::int16_t> samples;
    for (int i = 0; i < 6000; ++i) samples.push_back(static_cast<std::int16_t>(i * 7 - 20000));
    for (const std::uint32_t channels : {1u, 2u}) {
        const std::string file = wav(22050, channels, samples);
        const Decoded result = decode({file});
        CHECK(result.error.empty() && result.sound->rate == 22050 && result.sound->channels == channels && result.sound->samples == samples);
        // the end of the file is missing
        CHECK(decode({std::string_view(file).substr(0, file.size() / 2)}).sound != nullptr);
    }
    // 4 channels: left, right, left, right
    const Decoded four = decode({wav(8000, 4, {100, 200, 300, 400, -100, -200, -300, -400})});
    CHECK(four.sound && four.sound->channels == 2 && four.sound->samples == (std::vector<std::int16_t>{200, 300, -200, -300}));
    for (const std::string &bad : {""s, "x"s, "RIFF"s, "OggS"s, "fLaC"s, "ID3"s, "\xFF\xFB"s, "RIFF\0\0\0\0WAVE"s, std::string(100, '\0'), "OggS" + std::string(200, 'a')}) {
        const Decoded result = decode({bad});
        CHECK(result.sound == nullptr && !result.error.empty());
    }
    DecodeJob job;
    const std::string file = wav(22050, 1, samples);
    job.data = file;
    job.limit = 1000;
    CHECK(decode(job).error == "sound: too long");
    const std::atomic<bool> stop{true};
    job.limit = 1 << 20;
    job.stop = &stop;
    CHECK(decode(job).error == "stopped");
}

// Sounds without a place are what they were, at any rate and speed.
void playing() {
    Scene scene(offline());
    scene.engine->play(1, tone(440, 1), {});
    std::vector<float> out = scene.render(1.2);
    CHECK(std::abs(strength(out, 440, 0.2, 0.8) - 0.5) < 0.005);
    CHECK(level(out, 1.05, 1.2) == 0);
    CHECK(scene.wait([&] { return scene.ended.count(1) == 1; }));
    CHECK(!scene.engine->time(1));

    Id id = 10;
    for (const std::uint32_t rate : {8000u, 11025u, 22050u, 44100u, 48000u, 96000u}) {
        scene.engine->play(++id, tone(1000, 1, rate), {});
        out = scene.render(1.2);
        const double tone_level = strength(out, 1000, 0.2, 0.8), everything = level(out, 0.2, 0.8);
        if (std::abs(tone_level - 0.5) > 0.01 || std::abs(everything - 0.5 / std::sqrt(2)) > 0.01) std::printf("  %u Hz: %.4f %.4f\n", rate, tone_level, everything);
        CHECK(std::abs(tone_level - 0.5) < 0.01 && std::abs(everything - 0.5 / std::sqrt(2)) < 0.01);
    }
    VoiceSettings fast;
    fast.pitch = 2;
    scene.engine->play(100, tone(500, 1), fast);
    out = scene.render(0.8);
    CHECK(std::abs(strength(out, 1000, 0.1, 0.4) - 0.5) < 0.01 && level(out, 0.55, 0.8) == 0);
    // 9 kHz at double speed is 18 kHz, 15 kHz would be 30: gone instead of coming back at 18
    fast.pitch = 2;
    scene.engine->play(101, tone(15000, 1), fast);
    out = scene.render(0.8);
    CHECK(level(out, 0.1, 0.4) < 0.05);

    // loop, gain, pause, time, stop
    VoiceSettings loop;
    loop.loop = true;
    loop.gain = 0.5f;
    scene.engine->play(200, tone(400, 0.1), loop);
    out = scene.render(1);
    CHECK(std::abs(strength(out, 400, 0.1, 0.9) - 0.25) < 0.005);
    const auto at = scene.engine->time(200);
    CHECK(at && *at >= 0 && *at < 0.1);
    scene.engine->set(200, Property::Paused, 1);
    scene.render(0.1);
    CHECK(level(scene.render(0.3), 0, 0.3) == 0);
    scene.engine->set(200, Property::Paused, 0);
    scene.render(0.1);
    CHECK(level(scene.render(0.3), 0, 0.3) > 0.1);
    scene.engine->stop(200, 0.5);
    out = scene.render(0.8);
    CHECK(level(out, 0.05, 0.1) > level(out, 0.35, 0.4) * 1.5 && level(out, 0.6, 0.8) == 0);
    CHECK(scene.wait([&] { return scene.ended.count(200) == 1; }));
    // things that do not exist
    scene.engine->set(9999, Property::Gain, 1);
    scene.engine->move(9999, {});
    scene.engine->stop(9999, 0);
    scene.render(0.1);
}

void limiter() {
    Scene scene(offline());
    for (Id id = 1; id <= 40; ++id) scene.engine->play(id, tone(100 + id * 13, 0.5, kRate, 2, 1), {});
    const std::vector<float> out = scene.render(0.6);
    CHECK(level(out, 0.05, 0.4) > 0.1);
    float step = 0;
    scene.engine->play(100, tone(100, 0.5, kRate, 2, 0.5), {});
    const std::vector<float> quiet = scene.render(0.5);
    for (std::size_t i = 2; i < quiet.size(); ++i) step = std::max(step, std::abs(quiet[i] - quiet[i - 2]));
    CHECK(step < 0.05f);
}

// Left is left: x is forward, y is left.
void directions() {
    Scene scene(offline());
    VoiceSettings place;
    place.spatial = true;
    const auto ears = [&](Vector position) {
        static Id id = 0;
        place.position = position;
        scene.engine->play(++id, noise(0.4), place);
        const std::vector<float> out = scene.render(0.5);
        return std::pair(level(out, 0.05, 0.35, 0), level(out, 0.05, 0.35, 1));
    };
    scene.engine->set_listener({}, {1, 0, 0}, {0, 0, 1});
    auto [left, right] = ears({0, 50, 0});
    CHECK(left > right * 1.5);
    std::tie(left, right) = ears({0, -50, 0});
    CHECK(right > left * 1.5);
    // the head that Valve measured is not the same on both sides: 2 dB straight ahead
    std::tie(left, right) = ears({50, 0, 0});
    CHECK(left < right * 1.4 && right < left * 1.4);
    // turned to the left: what was left is in front, what was in front is right
    scene.engine->set_listener({}, {0, 1, 0}, {0, 0, 1});
    std::tie(left, right) = ears({50, 0, 0});
    CHECK(right > left * 1.5);
    // and somewhere else
    scene.engine->set_listener({1000, 1000, 0}, {1, 0, 0}, {0, 0, 1});
    std::tie(left, right) = ears({1000, 1050, 0});
    CHECK(left > right * 1.5);

    // distance: half for twice as far, nothing behind the range
    const auto loud = [&](float x, float range) {
        place.range = range;
        const auto [a, b] = ears({1000 + x, 1000, 0});
        return a + b;
    };
    const double close_by = loud(52, 0), far_off = loud(210, 0);
    CHECK(close_by / far_off > 3.2 && close_by / far_off < 5);
    CHECK(loud(1000, 900) == 0);
}

void walls() {
    Scene scene(offline());
    Trace open = scene.trace(1, {0, 0, 0}, {200, 0, 0});
    CHECK(open[1] == 1 && std::abs(open[0] - 52.49 / 200) < 0.01);
    CHECK(check(box({90, -500, -500}, {100, 500, 500}, kConcrete)).empty());
    scene.engine->add(50, box({90, -500, -500}, {100, 500, 500}, kConcrete));
    const Trace closed = scene.trace(2, {0, 0, 0}, {200, 0, 0});
    CHECK(closed[1] < 0.01f && closed[2] < 0.05f && closed[2] > 0);
    CHECK(scene.trace(3, {0, 0, 0}, {50, 0, 0})[1] == 1);

    // heard through it
    VoiceSettings place;
    place.spatial = true;
    place.position = {200, 0, 0};
    scene.engine->play(100, noise(0.5), place);
    const double behind = level(scene.render(0.6), 0.1, 0.4);
    scene.engine->remove(50);
    CHECK(scene.trace(4, {0, 0, 0}, {200, 0, 0})[1] == 1);
    scene.engine->play(101, noise(0.5), place);
    const double free = level(scene.render(0.6), 0.1, 0.4);
    CHECK(behind < free * 0.2 && behind > 0);

    // a door: starts closed, slides along y, turns around its hinge, always in the axes of the game
    Mesh door = box({90, -50, -500}, {100, 50, 500}, kConcrete);
    door.movable = true;
    scene.engine->add(51, door);
    CHECK(scene.trace(5, {0, 0, 0}, {200, 0, 0})[1] < 0.01f);
    scene.engine->place(51, {1, 0, 0, 0, 0, 1, 0, 300, 0, 0, 1, 0});
    CHECK(scene.trace(6, {0, 0, 0}, {200, 0, 0})[1] == 1);
    CHECK(scene.trace(7, {0, 300, 0}, {200, 300, 0})[1] < 0.01f);
    // 90 degrees to the left: x 95 becomes y 95
    scene.engine->place(51, {0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0});
    CHECK(scene.trace(8, {0, 0, 0}, {200, 0, 0})[1] == 1);
    CHECK(scene.trace(9, {0, 0, 0}, {0, 200, 0})[1] < 0.01f);
    CHECK(scene.trace(10, {0, 0, 0}, {0, -200, 0})[1] == 1);
    // only up
    scene.engine->place(51, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 2000});
    CHECK(scene.trace(11, {0, 0, 0}, {200, 0, 0})[1] == 1);
    CHECK(scene.trace(12, {0, 0, 2000}, {200, 0, 2000})[1] < 0.01f);
    scene.engine->remove(51);
    scene.engine->remove(51);
    scene.engine->place(51, {});
    CHECK(scene.trace(13, {0, 0, 2000}, {200, 0, 2000})[1] == 1);
}

void reverb() {
    const auto tail = [](bool room) {
        Scene scene(offline(true));
        if (room) scene.engine->add(1, box({-300, -300, -100}, {300, 300, 200}, kConcrete));
        VoiceSettings place;
        place.spatial = true;
        place.position = {100, 50, 0};
        // the room is measured while the first one plays
        scene.engine->play(1, noise(0.6), place);
        const std::vector<float> out = scene.render(2);
        return std::pair(level(out, 0.7, 0.9), level(out, 1.4, 1.6));
    };
    const auto [close_by, late] = tail(true);
    const auto [open, open_late] = tail(false);
    if (!(close_by > open * 10 && late < close_by)) std::printf("  room %.5f %.5f open %.5f %.5f\n", close_by, late, open, open_late);
    CHECK(close_by > open * 10 && close_by > 0.001 && late < close_by && late > 0);
}

// More voices than places: the loud ones are heard, all of them end.
void crowd() {
    Settings settings = offline();
    settings.sources = 4;
    Scene scene(settings);
    VoiceSettings place;
    place.spatial = true;
    for (Id id = 1; id <= 60; ++id) {
        place.position = {static_cast<float>(id) * 60, 0, 0};
        place.priority = id == 60 ? 1 : 0;
        scene.engine->play(id, tone(300 + 50 * id, id == 60 ? 1 : 0.5), place);
    }
    const std::vector<float> out = scene.render(1.2);
    CHECK(strength(out, 350, 0.1, 0.4) > 0.05 && strength(out, 400, 0.1, 0.4) > 0.02);
    CHECK(strength(out, 300 + 50 * 30, 0.1, 0.4) < 0.002);
    // far away, but with priority
    CHECK(strength(out, 3300, 0.1, 0.4) > 0.001);
    CHECK(scene.wait([&] { return scene.ended.size() == 60; }));
}

// Meshes that make the tree of the ray tracer as deep as possible, and bad ones.
void meshes() {
    Mesh bad = box({0, 0, 0}, {1, 1, 1}, kConcrete);
    CHECK(check(bad).empty());
    bad.triangles[5] = 8;
    CHECK(!check(bad).empty());
    bad.triangles[5] = -1;
    CHECK(!check(bad).empty());
    bad = box({0, 0, 0}, {1, 1, 1}, kConcrete);
    bad.materials[3] = 1;
    CHECK(!check(bad).empty());
    bad = box({0, 0, 0}, {std::numeric_limits<float>::infinity(), 1, 1}, kConcrete);
    CHECK(!check(bad).empty());
    bad = box({0, 0, 0}, {std::nanf(""), 1, 1}, kConcrete);
    CHECK(!check(bad).empty());
    CHECK(!check({}).empty());

    Scene scene(offline());
    Id id = 0;
    for (const double factor : {1.02, 1.05, 1.1, 1.3, 2.0, 0.5, 0.9, 0.97}) {
        Mesh mesh;
        mesh.values = kConcrete;
        double size = factor > 1 ? 1e-30 : 1e6;
        for (int i = 0; i < 3000; ++i) {
            const auto s = static_cast<float>(size);
            const float corners[9] = {s, 0, 0, s, s, 0, s, 0, s};
            mesh.vertices.insert(mesh.vertices.end(), corners, corners + 9);
            for (int k = 0; k < 3; ++k) mesh.triangles.push_back(i * 3 + k);
            mesh.materials.push_back(0);
            size = std::min(size * factor, 1e8);
        }
        CHECK(check(mesh).empty());
        scene.engine->add(++id, mesh);
        scene.trace(id * 10, {-10, 0.1f, 0.1f}, {1e9, 1e6, 1e6});
        scene.trace(id * 10 + 1, {1e9, 1, 1}, {-1e9, -1, -1});
        scene.engine->remove(id);
    }
    std::mt19937 random(9);
    for (int round = 0; round < 30; ++round) {
        Mesh mesh;
        for (int i = 0; i < 7; ++i) mesh.values.push_back(static_cast<float>(random()) - 2e9f);
        for (int i = 0; i < 300; ++i) mesh.vertices.push_back(std::ldexp(static_cast<float>(random() % 1000) - 500, static_cast<int>(random() % 40) - 25));
        for (int i = 0; i < 600; ++i) mesh.triangles.push_back(static_cast<std::int32_t>(random() % 100));
        mesh.materials.assign(200, 0);
        mesh.movable = round % 2 == 0;
        CHECK(check(mesh).empty());
        scene.engine->add(++id, mesh);
        std::array<float, 12> matrix{};
        for (float &value : matrix) value = std::ldexp(static_cast<float>(random() % 1000) - 500, static_cast<int>(random() % 60) - 30);
        if (round % 4 == 0) matrix.fill(0);
        if (round % 4 == 2) matrix[round % 12] = std::nanf("");
        scene.engine->place(id, matrix);
        const Trace result = scene.trace(1000 + id, {1, 2, 3}, {4, 500, 6});
        for (const float value : result) CHECK(value >= 0 && value <= 1);
    }
    VoiceSettings place;
    place.spatial = true;
    place.position = {std::nanf(""), std::numeric_limits<float>::infinity(), -1e30f};
    place.gain = std::nanf("");
    scene.engine->play(1, noise(0.1), place);
    scene.engine->set_listener({std::nanf(""), 0, 0}, {0, 0, 0}, {0, 0, 0});
    scene.render(0.2);
}

// A device plays by itself, stops when nothing is to be heard, and everything can end at any time.
void devices() {
    Settings settings;
    settings.output = Output::Silent;
    {
        Scene scene(settings);
        CHECK(scene.backend == "Null");
        VoiceSettings place;
        place.spatial = true;
        place.position = {100, 0, 0};
        scene.engine->play(1, tone(440, 0.3), place);
        scene.engine->play(2, tone(440, 0.2), {});
        CHECK(scene.wait([&] { return scene.ended.size() == 2; }));
        scene.engine->play(3, tone(440, 30), place);
        std::mt19937 random(2);
        const auto until = Clock::now() + std::chrono::milliseconds(1500);
        Id id = 10;
        while (Clock::now() < until) {
            place.position = {static_cast<float>(random() % 2000), static_cast<float>(random() % 2000), 0};
            place.loop = random() % 5 == 0;
            scene.engine->play(++id, tone(200 + random() % 2000, 0.02 + (random() % 100) / 400.0), place);
            scene.engine->move(3, place.position);
            scene.engine->set_listener(place.position, {1, 0, 0}, {0, 0, 1});
            if (random() % 3 == 0) scene.engine->stop(10 + random() % (id - 9), 0.01);
            if (random() % 10 == 0) scene.engine->set(10 + random() % (id - 9), Property::Paused, random() % 2);
            if (random() % 20 == 0) scene.engine->add(100000 + id, box({0, 0, 0}, {500, 10, 200}, kConcrete));
            if (random() % 20 == 0) scene.engine->remove(100000 + 10 + random() % (id - 9));
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        const auto time = scene.engine->time(3);
        // a busy computer can be late, but never early
        CHECK(time && *time > 0.05 && *time < 5);
        std::vector<float> none(20);
        CHECK(!scene.engine->render(none.data(), 10));
    }
    for (int i = 0; i < 6; ++i) {
        const auto start = Clock::now();
        {
            Engine engine(settings, {[](std::string) {}, [](std::string) {}, [](Id) {}, [](Id, const Trace &) {}});
            engine.play(1, tone(440, 1), {});
            std::this_thread::sleep_for(std::chrono::milliseconds(i * 25));
        }
        CHECK(Clock::now() - start < std::chrono::seconds(3));
    }
}

// The ids that Lua gets: everything that waits for an event has to get one.
void runtime() {
    using Part = lucid::Runtime::Part;
    using Type = lucid::Event::Type;
    lucid::Limits limits;
    limits.scenes = 2;
    limits.voices = 3;
    limits.triangles = 20;
    limits.sounds = 100000;
    lucid::Runtime runtime;
    runtime.set_limits(limits);
    std::map<Id, std::vector<lucid::Event>> events;
    const auto wait = [&](Id id, Type type) -> const lucid::Event * {
        const auto until = Clock::now() + std::chrono::seconds(20);
        while (Clock::now() < until) {
            for (const lucid::Event &event : events[id]) {
                if (event.type == type) return &event;
            }
            if (auto event = runtime.poll()) events[event->id].push_back(std::move(*event));
            else std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(!"an event");
        static const lucid::Event none{Type::End};
        return &none;
    };
    const std::string file = wav(48000, 1, std::vector<std::int16_t>(30000, 1000));
    const Id sound = runtime.decode_audio(file);
    CHECK(wait(sound, Type::Result)->sound != nullptr && runtime.find_sound(sound) != nullptr);
    // the second one does not fit
    CHECK(wait(runtime.decode_audio(file), Type::Result)->failed);
    const Id bad = runtime.decode_audio("RIFF");
    CHECK(wait(bad, Type::Result)->failed && runtime.find_sound(bad) == nullptr);

    Settings settings;
    settings.output = Output::Silent;
    const Id scene = runtime.open_audio(settings), other = runtime.open_audio(offline());
    CHECK(scene != 0 && other != 0 && runtime.open_audio(settings) == 0);
    // before it is ready
    const Id voice = runtime.play_audio(scene, sound, {});
    CHECK(voice != 0 && runtime.free_sound(sound) && !runtime.free_sound(sound) && runtime.play_audio(scene, sound, {}) == 0);
    CHECK(wait(scene, Type::Ready)->data == "Null");
    CHECK(wait(voice, Type::Close)->data.empty() && runtime.find_audio(Part::Voice, voice) == nullptr);

    // made from samples: 60000 bytes are the most here, like above
    const std::string samples("\x01\x00\xFF\x7F\x00\x80\xFE\xFF", 8);
    const Id made = runtime.create_sound(samples, 22050, 2);
    CHECK(made != 0 && runtime.find_sound(made)->frames() == 2 && runtime.find_sound(made)->rate == 22050);
    CHECK((runtime.find_sound(made)->samples == std::vector<std::int16_t>{1, 32767, -32768, -2}));
    CHECK(runtime.create_sound(std::string(std::size_t{1} << 20, 'a'), 48000, 1) == 0);
    CHECK(runtime.free_sound(made) && runtime.find_sound(made) == nullptr);

    const Id second = runtime.decode_audio(file);
    CHECK(!wait(second, Type::Result)->failed);
    VoiceSettings loop;
    loop.loop = true;
    const Id a = runtime.play_audio(scene, second, loop), b = runtime.play_audio(scene, second, loop), c = runtime.play_audio(other, second, loop);
    CHECK(a != 0 && b != 0 && c != 0 && runtime.play_audio(scene, second, loop) == 0);
    const Mesh wall = box({90, -500, -500}, {100, 500, 500}, kConcrete);
    const Id mesh = runtime.add_mesh(scene, wall);
    CHECK(mesh != 0 && runtime.add_mesh(other, wall) == 0);
    CHECK(runtime.find_audio(Part::Mesh, mesh) != nullptr && runtime.find_audio(Part::Voice, mesh) == nullptr && runtime.find_audio(Part::Scene, voice) == nullptr);
    CHECK((*wait(runtime.trace_audio(scene, {0, 0, 0}, {200, 0, 0}), Type::Result)->trace)[1] < 0.01f);
    CHECK(runtime.remove_mesh(mesh) && !runtime.remove_mesh(mesh));
    CHECK(runtime.add_mesh(scene, wall) != 0);
    std::vector<Id> traces;
    for (int i = 0; i < 500; ++i) traces.push_back(runtime.trace_audio(scene, {0, 0, 0}, {200, 0, 0}));
    CHECK(runtime.close_audio(scene) && !runtime.close_audio(scene) && !runtime.remove_mesh(mesh) && runtime.play_audio(scene, second, {}) == 0);
    CHECK(runtime.find_audio(Part::Voice, a) == nullptr);
    CHECK(wait(scene, Type::Close)->data.empty());
    wait(a, Type::Close);
    wait(b, Type::Close);
    for (const Id trace : traces) {
        const auto until = Clock::now() + std::chrono::seconds(5);
        while (events[trace].empty() && Clock::now() < until) {
            if (auto event = runtime.poll()) events[event->id].push_back(std::move(*event));
        }
        CHECK(events[trace].size() == 1);
    }
    // there is room again, also for triangles
    CHECK(runtime.add_mesh(other, wall) != 0 && runtime.find_audio(Part::Voice, c) != nullptr);
    CHECK(runtime.open_audio(settings) != 0);
    // the function that closes sockets does it as well
    CHECK(runtime.close(c, true) && runtime.close(other, true));
    wait(c, Type::Close);
    CHECK(wait(other, Type::Close)->data.empty() && !runtime.close(other, true));
    // and everything ends with the runtime
}

int bench() {
    const auto since = [](Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); };
    auto start = Clock::now();
    Settings settings = offline(true);
    settings.sources = 64;
    Scene scene(settings);
    std::printf("open: %.0f ms\n", since(start));
    Mesh map;
    std::mt19937 random(4);
    map.values = kConcrete;
    for (int i = 0; i < 4000; ++i) {
        const float x = static_cast<float>(random() % 8000) - 4000, y = static_cast<float>(random() % 8000) - 4000, z = static_cast<float>(random() % 800);
        const Mesh part = box({x, y, z}, {x + 100, y + 60, z + 80}, kConcrete);
        const auto first = static_cast<std::int32_t>(map.vertices.size() / 3);
        map.vertices.insert(map.vertices.end(), part.vertices.begin(), part.vertices.end());
        for (const std::int32_t index : part.triangles) map.triangles.push_back(first + index);
        map.materials.insert(map.materials.end(), 12, 0);
    }
    start = Clock::now();
    scene.engine->add(1, map);
    scene.trace(1, {0, 0, 0}, {1000, 1000, 100});
    std::printf("mesh of %zu triangles: %.0f ms\n", map.materials.size(), since(start));
    start = Clock::now();
    for (Id id = 2; id < 1002; ++id) scene.engine->trace(id, {0, 0, 0}, {static_cast<float>(random() % 4000), 1000, 100});
    scene.wait([&] { return scene.traces.size() == 1001; });
    std::printf("trace: %.1f us\n", since(start));
    for (const int count : {1, 8, 32, 64}) {
        VoiceSettings place;
        place.spatial = place.loop = true;
        for (int i = 0; i < count; ++i) {
            place.position = {static_cast<float>(random() % 2000), static_cast<float>(random() % 2000), 100};
            scene.engine->play(static_cast<Id>(10000 * count + i), noise(1), place);
        }
        scene.render(0.5);
        start = Clock::now();
        scene.render(2);
        std::printf("%d voices with reverb: %.1f ms for a second\n", count, since(start) / 2);
        for (int i = 0; i < count; ++i) scene.engine->stop(static_cast<Id>(10000 * count + i), 0);
        scene.render(3);
    }
    return 0;
}

std::string file(const char *name) {
    std::ifstream stream(name, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), {}};
}

int print(const char *name) {
    const std::string data = file(name);
    const Decoded result = decode({data});
    if (result.sound == nullptr) {
        std::fprintf(stderr, "%s\n", result.error.c_str());
        return 1;
    }
#if defined(_WIN32)
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    std::fprintf(stderr, "%u %u %zu\n", result.sound->rate, result.sound->channels, result.sound->frames());
    std::fwrite(result.sound->samples.data(), 2, result.sound->samples.size(), stdout);
    return 0;
}

int listen(const char *name) {
    const std::string data = file(name);
    const Decoded result = decode({data});
    if (result.sound == nullptr) return std::puts(result.error.c_str()), 1;
    Scene scene(Settings{});
    std::printf("on %s\n", scene.backend.c_str());
    scene.engine->add(1, box({-300, -300, -100}, {300, 300, 200}, kConcrete));
    VoiceSettings place;
    place.spatial = true;
    place.gain = 0.3f;
    place.position = {100, 0, 0};
    scene.engine->play(1, result.sound, place);
    for (double angle = 0; !scene.wait([&] { return scene.ended.count(1) == 1; }, 0); angle += 0.03) {
        scene.engine->move(1, {static_cast<float>(150 * std::cos(angle)), static_cast<float>(150 * std::sin(angle)), 0});
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc > 1 && std::strcmp(argv[1], "--bench") == 0) return bench();
    if (argc > 2 && std::strcmp(argv[1], "--decode") == 0) return print(argv[2]);
    if (argc > 2 && std::strcmp(argv[1], "--play") == 0) return listen(argv[2]);
    const std::pair<const char *, void (*)()> tests[] = {
        {"decoding", decoding}, {"playing", playing}, {"limiter", limiter}, {"directions", directions}, {"walls", walls},
        {"reverb", reverb},     {"crowd", crowd},     {"meshes", meshes},   {"devices", devices}, {"runtime", runtime},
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
