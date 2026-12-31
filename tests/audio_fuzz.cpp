// libFuzzer for sounds, encoders and meshes: every server can send such files to its players. Start it with a few short sounds.
// cmake --preset fuzz && cmake --build --preset fuzz && build/fuzz/audio_fuzz -max_total_time=60 -max_len=8192 corpus tests/sounds
#include "../src/core/audio.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string_view>
#include <vector>

using namespace lucid::audio;

namespace {

// One scene for all of them, it takes much longer to open than a mesh.
struct Scene {
    std::mutex mutex;
    std::condition_variable changed;
    Id done = 0;
    std::unique_ptr<Engine> engine;

    Scene() {
        Settings settings;
        settings.output = Output::None;
        settings.reverb = false;
        Listener listener;
        listener.ready = [](std::string) {};
        listener.failed = [](std::string) { std::abort(); };
        listener.ended = [](Id) {};
        listener.traced = [this](Id id, const Trace &trace) {
            for (const float value : trace) {
                if (!(value >= 0 && value <= 1)) std::abort();
            }
            std::lock_guard<std::mutex> lock(mutex);
            done = id;
            changed.notify_all();
        };
        engine = std::make_unique<Engine>(settings, listener);
    }
};

void mesh(const std::uint8_t *input, std::size_t size) {
    static Scene *scene = new Scene;
    static Id id = 0;
    Mesh mesh;
    mesh.movable = input[0] & 1;
    mesh.values = {0.1f, 0.1f, 0.1f, 0.5f, 0.1f, 0.05f, 0.01f};
    mesh.vertices.resize(std::min<std::size_t>(size / 8, 600) / 3 * 3);
    if (!mesh.vertices.empty()) std::memcpy(mesh.vertices.data(), input, mesh.vertices.size() * 4);
    for (std::size_t i = mesh.vertices.size() * 4; i + 3 <= size; i += 3) {
        for (int k = 0; k < 3; ++k) mesh.triangles.push_back(input[i + static_cast<std::size_t>(k)]);
        mesh.materials.push_back(0);
    }
    if (!check(mesh).empty()) return;
    std::array<float, 12> matrix{};
    std::memcpy(matrix.data(), input, std::min(size, sizeof(matrix)));
    const Id object = ++id;
    scene->engine->add(object, mesh);
    scene->engine->place(object, matrix);
    const Id trace = ++id;
    scene->engine->trace(trace, {matrix[0], matrix[1], matrix[2]}, {matrix[3], matrix[4], matrix[5]});
    scene->engine->remove(object);
    std::unique_lock<std::mutex> lock(scene->mutex);
    scene->changed.wait(lock, [&] { return scene->done == trace; });
}

// Any samples have to give a file that can be read again. The last bytes say how to store them.
void write(const std::uint8_t *input, std::size_t size) {
    if (size < 5) return;
    size -= 4;
    const std::uint8_t *options = input + size;
    constexpr std::uint32_t rates[] = {1000, 8000, 11025, 22050, 44100, 48000, 96000, 767999};
    EncodeJob job;
    job.codec = static_cast<Codec>(options[0] % 3);
    job.samples = static_cast<Samples>(options[1] % 5);
    job.rate = rates[options[2] % 8];
    job.channels = 1 + options[2] / 8 % (job.codec == Codec::Flac ? 8 : 2);
    job.quality = static_cast<float>(options[3] % 11);
    const std::size_t bytes = job.samples == Samples::Uint8 ? 1 : job.samples == Samples::Int16 ? 2 : job.samples == Samples::Int24 ? 3 : 4;
    job.data = {reinterpret_cast<const char *>(input), size / (bytes * job.channels) * bytes * job.channels};
    if (job.data.empty()) return;
    const Encoded file = encode(job);
    if (!file.error.empty()) {
        // not every rate
        if (job.codec != Codec::Vorbis) std::abort();
        return;
    }
    const Decoded back = decode({file.data});
    if (back.sound == nullptr) std::abort();
    const std::size_t frames = job.data.size() / (bytes * job.channels);
    const std::size_t expected = job.codec == Codec::Opus ? (frames * 48000 + job.rate - 1) / job.rate : frames;
    if (back.sound->frames() != expected) std::abort();
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *input, std::size_t size) {
    if (size == 0) return 0;
    if (input[size - 1] % 8 == 0) {
        mesh(input, size - 1 == 0 ? 1 : size - 1);
        return 0;
    }
    if (input[size - 1] % 8 == 1) {
        write(input, size - 1);
        return 0;
    }
    DecodeJob job;
    job.data = {reinterpret_cast<const char *>(input), size};
    job.limit = 1 << 22;
    const Decoded result = decode(job);
    if (result.error.empty() == (result.sound == nullptr)) std::abort();
    if (result.sound != nullptr && (result.sound->channels < 1 || result.sound->channels > 2 || result.sound->rate == 0 || result.sound->size() > job.limit)) std::abort();
    return 0;
}
