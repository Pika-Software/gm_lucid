// libFuzzer for sounds and meshes: every server can send such files to its players. Start it with a few short sounds.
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

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *input, std::size_t size) {
    if (size == 0) return 0;
    if (input[size - 1] % 8 == 0) {
        mesh(input, size - 1 == 0 ? 1 : size - 1);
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
