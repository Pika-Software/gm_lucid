#include "audio.hpp"

#include "audio_device.h"
#include "threads.hpp"

// The class of modules/steamaudio, which is the same in WebAssembly.
#define STEAMAUDIO_CAPI 1
#define STEAMAUDIO_NATIVE 1
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "../../modules/steamaudio/bindings/steam_audio_bind.cpp"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <exception>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <variant>

#if defined(__SSE__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace {
// Of each thread that makes reverbs: they are the same for the same seed.
thread_local unsigned reverb_state = 1;
}  // namespace

void lucid_reverb_seed(unsigned seed) { reverb_state = seed * 2654435769u | 1u; }

unsigned lucid_reverb_random() {
    reverb_state ^= reverb_state << 13;
    reverb_state ^= reverb_state >> 17;
    reverb_state ^= reverb_state << 5;
    return reverb_state >> 8;
}

namespace lucid::audio {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr auto kDirectEvery = milliseconds(15);
constexpr auto kReverbEvery = milliseconds(100);
constexpr auto kDeviceIdle = std::chrono::seconds(10);
constexpr auto kDeviceRetry = std::chrono::seconds(1);
constexpr float kFar = 1e6f;  // in meters, nothing is behind it
constexpr int kTail = 8;      // blocks that a slot goes on without its voice, for what is still in the filters

float limited(float value, float low, float high) { return value > low ? (value < high ? value : high) : low; }  // NaN is `low`

// Very small numbers at the end of a reverb would make the processor slow. A device does this on its own.
class NoDenormals {
public:
#if defined(__SSE__) || defined(_M_X64)
    NoDenormals() : before_(_mm_getcsr()) { _mm_setcsr(before_ | 0x8040); }
    ~NoDenormals() { _mm_setcsr(before_); }
    NoDenormals(const NoDenormals &) = delete;
    NoDenormals &operator=(const NoDenormals &) = delete;

private:
    unsigned before_;
#endif
};

// Reads a sound at any speed: a windowed sinc with 16 points at one of 256 places between two samples. For faster sounds
// there are tables that take away what would come back as wrong tones.
class Kernel {
public:
    static constexpr int kPoints = 16;
    static constexpr int kPlaces = 256;

    Kernel() {
        for (std::size_t table = 0; table < std::size(kSpeeds); ++table) {
            const double cutoff = 0.95 / kSpeeds[table];
            for (int place = 0; place <= kPlaces; ++place) {
                double sum = 0;
                std::array<double, kPoints> values{};
                for (int i = 0; i < kPoints; ++i) {
                    const double x = i - (kPoints / 2 - 1) - static_cast<double>(place) / kPlaces;
                    const double angle = 3.14159265358979323846 * x;
                    const double sinc = std::abs(x) < 1e-9 ? cutoff : std::sin(angle * cutoff) / angle;
                    const double t = x / (kPoints / 2.0);
                    const double window = std::abs(t) >= 1 ? 0 : 0.42 + 0.5 * std::cos(3.14159265358979323846 * t) + 0.08 * std::cos(2 * 3.14159265358979323846 * t);
                    values[static_cast<std::size_t>(i)] = sinc * window;
                    sum += values[static_cast<std::size_t>(i)];
                }
                for (std::size_t i = 0; i < kPoints; ++i) tables_[table][static_cast<std::size_t>(place)][i] = static_cast<float>(values[i] / sum / 32768);
            }
        }
    }

    using Table = std::array<std::array<float, kPoints>, kPlaces + 1>;
    const Table &at(double speed) const {
        std::size_t table = 0;
        while (table + 1 < std::size(kSpeeds) && kSpeeds[table] < speed) ++table;
        return tables_[table];
    }

private:
    static constexpr double kSpeeds[] = {1, 1.5, 2, 3, 4};
    std::array<Table, std::size(kSpeeds)> tables_{};
};

struct Voice {
    Id id = 0;
    SoundPtr sound{};
    VoiceSettings settings{};
    double cursor = 0;     // in frames of the sound
    float level = 0;       // at the end of the last block
    bool started = false;  // before that no ramp: the start of a shot is what makes it one
    float fade = 1, fade_step = 0;
    int slot = -1;
    float audible = 0;
    bool done = false;

    bool silent() const { return settings.paused && level == 0; }
};

struct Slot {
    int source = -1;          // of the world
    Id voice = 0;
    std::uint32_t epoch = 0;  // changes with the voice
    bool ready = false;       // the simulation has seen this voice at its place
    int tail = 0;
};

// What the simulation has to know about a slot.
struct Place {
    std::uint32_t epoch = 0;  // 0: nothing is there
    IPLVector3 position{};
};

struct Pose {
    IPLVector3 position{0, 0, 0}, ahead{0, 0, -1}, up{0, 1, 0};
};

namespace command {
struct Play {
    Id voice;
    SoundPtr sound;
    VoiceSettings settings;
};
struct Set {
    Id voice;
    Property property;
    double value;
};
struct Move {
    Id voice;
    Vector position;
};
struct Stop {
    Id voice;
    double fade;
};
struct Tune {
    Tuning tuning;
    double value;
};
}  // namespace command
using Command = std::variant<command::Play, command::Set, command::Move, command::Stop, command::Tune>;

struct AddMesh {
    Id object;
    Mesh mesh;
};
struct PlaceMesh {
    Id object;
    std::array<float, 12> matrix;
};
struct RemoveMesh {
    Id object;
};
struct StartTrace {
    Id id;
    IPLVector3 from, to;
};
using SceneCommand = std::variant<AddMesh, PlaceMesh, RemoveMesh, StartTrace, command::Tune>;

}  // namespace

struct Engine::State {
    State(const Settings &given, Listener events);
    ~State();

    // any thread
    IPLVector3 to_world(const Vector &v) const {
        return {limited(v.x * scale, -kFar, kFar), limited(v.z * scale, -kFar, kFar), limited(-v.y * scale, -kFar, kFar)};
    }
    static IPLVector3 turned(const Vector &v) { return {v.x, v.z, -v.y}; }

    // thread of the scene
    void work();
    std::string prepare();
    void open_device();
    void run_scene_commands();
    // Where the voices are now, for the ones that play. `reverb` also measures the room.
    void simulate(bool with_reverb);

    // thread of the device, or of render()
    void render_block();
    void run(Command &command);
    // Of the Lua thread. `now` wakes the other thread for it.
    void add(Command command, bool now);
    void assign_slots();
    void render_voice(Voice &voice);
    // Moves the voice on. `left` gets one channel if `right` is not there, nothing is written without both.
    void read(Voice &voice, float *left, float *right);
    void release(Slot &slot, int tail);
    void limit(float *block);
    void fill(float *out, std::size_t frames);

    float distance_gain(const Voice &voice) const;

    const Settings settings;
    const float scale;  // meters of a unit
    Listener listener;
    Kernel kernel;

    std::atomic<bool> ready{false};
    std::atomic<bool> stopping{false};

    // Shared, never held for long: the thread of the device waits for it.
    mutable std::mutex mutex;
    std::condition_variable wake;
    std::vector<Command> commands;
    Pose next_pose;  // not a command: it comes every frame and only the last one counts
    std::deque<SceneCommand> scene_commands;
    std::vector<Place> places;
    Pose pose;
    std::vector<float> packet;
    std::vector<std::uint32_t> packet_epochs;
    bool packet_new = false, places_new = false;
    std::vector<Id> ended;
    std::vector<SoundPtr> unused;  // freed by the other thread
    std::unordered_map<Id, double> times;
    bool playing = false;  // something is to be heard, also the end of a reverb

    // The scene, with its thread or render(). The other world only renders.
    std::mutex scene_mutex;
    std::unique_ptr<SteamAudioWorld> scene;
    std::unordered_map<Id, int> objects;
    std::vector<Place> scene_places;
    std::vector<float> scene_packet;

    // The rest belongs to the thread that renders.
    std::unique_ptr<SteamAudioWorld> world;
    std::vector<Command> taken;
    std::vector<float> import;
    std::vector<std::uint32_t> import_epochs;
    std::deque<Voice> voices;
    std::vector<Voice *> wanted;
    std::vector<Slot> slots;
    Pose ears;
    std::uint32_t epoch = 0;
    float volume = 1, volume_now = 1;
    std::uint64_t quiet = 1u << 30;  // blocks since something was heard
    std::uint64_t blocks = 0;
    std::array<float, kBlock * 2> mix{}, delayed{}, output{};
    std::size_t output_at = kBlock * 2;  // what of `output` was given away
    float limit_now = 1, limit_next = 1;
    std::vector<float> mono;

    // thread of the scene
    ma_context context{};
    ma_device device{};
    bool has_context = false, has_device = false, device_runs = false;

    std::thread thread;
};

void apply(VoiceSettings &settings, Property property, double value) {
    const auto number = static_cast<float>(value);
    switch (property) {
    case Property::Gain: settings.gain = limited(number, 0, 100); break;
    case Property::Pitch: settings.pitch = limited(number, 0.01f, 16); break;
    case Property::Distance: settings.distance = limited(number, 1e-3f, 1e9f); break;
    case Property::Range: settings.range = limited(number, 0, 1e9f); break;
    case Property::Reverb: settings.reverb = limited(number, 0, 100); break;
    case Property::Loop: settings.loop = value != 0; break;
    case Property::Paused: settings.paused = value != 0; break;
    case Property::Priority: settings.priority = static_cast<int>(limited(number, -1000, 1000)); break;
    case Property::Time: settings.start = value >= 0 ? std::min(value, 1e9) : 0; break;
    }
}

std::optional<Property> find_property(std::string_view name) {
    static constexpr std::pair<std::string_view, Property> kNames[] = {
        {"gain", Property::Gain},   {"pitch", Property::Pitch}, {"distance", Property::Distance}, {"range", Property::Range}, {"reverb", Property::Reverb},
        {"loop", Property::Loop}, {"paused", Property::Paused}, {"priority", Property::Priority}, {"time", Property::Time},
    };
    for (const auto &[key, value] : kNames) {
        if (key == name) return value;
    }
    return std::nullopt;
}

std::optional<Tuning> find_tuning(std::string_view name) {
    static constexpr std::pair<std::string_view, Tuning> kNames[] = {
        {"volume", Tuning::Volume},
        {"reverb", Tuning::Reverb},
        {"reverb_width", Tuning::ReverbWidth},
        {"reverb_limit", Tuning::ReverbLimit},
        {"occlusion_radius", Tuning::OcclusionRadius},
        {"transmission_floor", Tuning::TransmissionFloor},
    };
    for (const auto &[key, value] : kNames) {
        if (key == name) return value;
    }
    return std::nullopt;
}

std::string check(const Mesh &mesh) {
    constexpr std::size_t kMost = 8u << 20;
    if (mesh.vertices.empty() || mesh.triangles.empty() || mesh.values.empty()) return "the mesh is empty";
    if (mesh.vertices.size() % 3 != 0) return "vertices must have 3 numbers each";
    if (mesh.triangles.size() % 3 != 0) return "triangles must have 3 indices each";
    if (mesh.values.size() % 7 != 0) return "materials must have 7 numbers each";
    if (mesh.materials.size() != mesh.triangles.size() / 3) return "every triangle needs a material";
    if (mesh.vertices.size() / 3 > kMost || mesh.triangles.size() / 3 > kMost) return "the mesh is too large";
    for (const float value : mesh.vertices) {
        if (!(std::abs(value) <= 1e9f)) return "a vertex is not a usable number";
    }
    for (const std::int32_t index : mesh.triangles) {
        if (index < 0 || static_cast<std::size_t>(index) >= mesh.vertices.size() / 3) return "a triangle has a vertex that does not exist";
    }
    for (const std::int32_t index : mesh.materials) {
        if (index < 0 || static_cast<std::size_t>(index) >= mesh.values.size() / 7) return "a triangle has a material that does not exist";
    }
    return {};
}

Engine::State::State(const Settings &given, Listener events)
    : settings([&] {
          Settings s = given;
          s.sources = std::clamp(s.sources, 1u, 256u);
          s.rays = std::clamp(s.rays, 64u, 16384u);
          s.bounces = std::clamp(s.bounces, 1u, 64u);
          s.samples = std::clamp(s.samples, 1u, 256u);
          s.threads = std::clamp(s.threads, 1u, 32u);
          s.reverb_time = limited(s.reverb_time, 0.1f, 10);
          s.units = limited(s.units, 1e-3f, 1e6f);
          return s;
      }()),
      scale(1 / settings.units),
      listener(std::move(events)) {
    places.resize(settings.sources);
    thread = quiet_thread([this] { work(); });
}

Engine::State::~State() {
    {
        std::lock_guard<std::mutex> lock(mutex);
        stopping = true;
    }
    wake.notify_all();
    thread.join();
}

std::string Engine::State::prepare() {
    WorldConfig config;
    config.sampleRate = static_cast<int>(kRate);
    config.frameSize = static_cast<int>(kBlock);
    config.maxSources = static_cast<int>(settings.sources);
    config.enableReflections = settings.reverb;
    config.reflectionDuration = settings.reverb_time;
    config.numRays = static_cast<int>(settings.rays);
    config.numBounces = static_cast<int>(settings.bounces);
    config.numOcclusionSamples = static_cast<int>(settings.samples);
    config.numThreads = static_cast<int>(settings.threads);
    config.reverbMode = kReverbListener;

    std::string error;
    std::unique_ptr<SteamAudioWorld> simulating(SteamAudioWorld::create(config, error));
    if (simulating == nullptr) return error;
    config.enableSimulation = false;
    std::unique_ptr<SteamAudioWorld> rendering(SteamAudioWorld::create(config, error));
    if (rendering == nullptr) return error;

    // The level by distance is part of the gain of a voice, it can be another one for every voice.
    ::Tuning tuning;
    tuning.distanceFloor = 1;
    tuning.reflectionsFollowOcclusion = true;
    rendering->setTuning(tuning);

    // all of them now: the thread of the device should not ask for memory
    std::vector<Slot> all(settings.sources);
    for (Slot &slot : all) {
        slot.source = rendering->addSource(0, 0, 0);
        if (slot.source < 0) return rendering->lastError();
        if (simulating->addSource(0, 0, 0) != slot.source) return "sources with different ids";
        rendering->setSourceActive(slot.source, false);
        simulating->setSourceActive(slot.source, false);
    }
    scene = std::move(simulating);
    world = std::move(rendering);
    slots = std::move(all);
    wanted.reserve(1024);
    mono.resize(kBlock);
    scene_places = places;
    scene_packet.resize(static_cast<std::size_t>(scene->paramsCapacity()));
    return {};
}

void Engine::State::open_device() {
    if (settings.output == Output::None) return;
    const auto callback = [](ma_device *device, void *out, const void *, ma_uint32 frames) {
        static_cast<State *>(device->pUserData)->fill(static_cast<float *>(out), frames);
    };
    // the last one is silence, so sounds also end where nobody can hear them
    static constexpr ma_backend kReal[] = {ma_backend_wasapi, ma_backend_dsound,     ma_backend_winmm, ma_backend_coreaudio,
                                           ma_backend_pulseaudio, ma_backend_alsa, ma_backend_null};
    const ma_backend *backends = settings.output == Output::Silent ? kReal + std::size(kReal) - 1 : kReal;
    const auto count = static_cast<ma_uint32>(settings.output == Output::Silent ? 1 : std::size(kReal));
    for (ma_uint32 first = 0; first < count && !has_device; ++first) {
        ma_context_config context_config = ma_context_config_init();
        context_config.pulse.pApplicationName = "Garry's Mod";
        if (ma_context_init(backends + first, 1, &context_config, &context) != MA_SUCCESS) continue;
        ma_device_config config = ma_device_config_init(ma_device_type_playback);
        config.playback.format = ma_format_f32;
        config.playback.channels = 2;
        config.sampleRate = kRate;
        config.periodSizeInMilliseconds = 10;
        config.dataCallback = callback;
        config.pUserData = this;
        if (ma_device_init(&context, &config, &device) == MA_SUCCESS) {
            has_context = has_device = true;
        } else {
            ma_context_uninit(&context);
        }
    }
}

void Engine::State::work() {
    try {
        if (std::string error = prepare(); !error.empty()) {
            listener.failed("audio: " + error);
            return;
        }
        open_device();
        ready = true;
        listener.ready(has_device ? ma_get_backend_name(context.backend) : "none");

        auto next_direct = Clock::now(), next_reverb = next_direct, last_played = next_direct, next_start = next_direct;
        std::vector<Id> gone;
        std::vector<SoundPtr> old;
        while (true) {
            bool plays = false, starts = false;
            {
                std::unique_lock<std::mutex> lock(mutex);
                const auto something = [&] { return stopping || !scene_commands.empty() || !ended.empty() || !unused.empty() || (has_device && (places_new || (!device_runs && !commands.empty()))); };
                // the device wakes nobody while it plays the end of something
                if (device_runs) wake.wait_until(lock, playing ? next_direct : Clock::now() + milliseconds(500), something);
                else if (Clock::now() < next_start) wake.wait_until(lock, next_start, [&] { return stopping.load(); });
                else wake.wait(lock, something);
                if (stopping) break;
                gone.swap(ended);
                old.swap(unused);
                plays = has_device && playing;
                starts = has_device && !commands.empty();
            }
            for (const Id id : gone) listener.ended(id);
            gone.clear();
            old.clear();

            {
                std::lock_guard<std::mutex> lock(scene_mutex);
                run_scene_commands();
            }
            const auto now = Clock::now();
            if (plays || starts) last_played = now;
            // it was unplugged
            if (device_runs && !ma_device_is_started(&device)) device_runs = false;
            if (has_device && (starts || plays) && !device_runs) {
                device_runs = ma_device_start(&device) == MA_SUCCESS;
                if (!device_runs) {
                    // the sounds go on without it
                    ma_device_stop(&device);
                    std::vector<float> nothing(kRate / 10 * 2);
                    for (auto left = std::chrono::duration_cast<milliseconds>(kDeviceRetry); left.count() > 0 && !stopping; left -= milliseconds(100)) fill(nothing.data(), nothing.size() / 2);
                    next_start = now + kDeviceRetry;
                }
            }
            if (device_runs && now - last_played > kDeviceIdle) {
                ma_device_stop(&device);
                device_runs = false;
            }
            if (plays) {
                std::lock_guard<std::mutex> lock(scene_mutex);
                const bool measure = settings.reverb && now >= next_reverb;
                if (measure) next_reverb = now + kReverbEvery;
                simulate(measure);
                next_direct = now + kDirectEvery;
            }
        }
    } catch (const std::exception &error) {
        ready = false;
        listener.failed(std::string("audio: ") + error.what());
    }
    if (has_device) ma_device_uninit(&device);
    if (has_context) ma_context_uninit(&context);
    has_device = has_context = false;
}

void Engine::State::run_scene_commands() {
    while (true) {
        SceneCommand next;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (scene_commands.empty() || stopping) return;
            next = std::move(scene_commands.front());
            scene_commands.pop_front();
        }
        if (auto *add = std::get_if<AddMesh>(&next)) {
            const Mesh &mesh = add->mesh;
            const int id = scene->addObject(mesh.vertices.data(), static_cast<int>(mesh.vertices.size() / 3), mesh.triangles.data(), static_cast<int>(mesh.triangles.size() / 3),
                                            mesh.materials.data(), mesh.values.data(), static_cast<int>(mesh.values.size() / 7), mesh.movable);
            if (id != 0) objects[add->object] = id;
        } else if (const auto *place = std::get_if<PlaceMesh>(&next)) {
            if (const auto found = objects.find(place->object); found != objects.end()) scene->moveObject(found->second, place->matrix.data());
        } else if (const auto *remove = std::get_if<RemoveMesh>(&next)) {
            if (const auto found = objects.find(remove->object); found != objects.end()) {
                scene->removeObject(found->second);
                objects.erase(found);
            }
        } else if (const auto *trace = std::get_if<StartTrace>(&next)) {
            Trace result{};
            const float from[3] = {trace->from.x, trace->from.y, trace->from.z}, to[3] = {trace->to.x, trace->to.y, trace->to.z};
            scene->trace(from, to, result.data());
            listener.traced(trace->id, result);
        } else if (const auto *tune = std::get_if<command::Tune>(&next)) {
            ::Tuning tuning = scene->getTuning();
            if (tune->tuning == Tuning::OcclusionRadius) tuning.occlusionRadius = limited(static_cast<float>(tune->value) * scale, 0.001f, 100);
            scene->setTuning(tuning);
        }
    }
}

void Engine::State::simulate(bool with_reverb) {
    Pose now;
    {
        std::lock_guard<std::mutex> lock(mutex);
        scene_places = places;
        now = pose;
        places_new = false;
    }
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const Place &place = scene_places[i];
        const int source = slots[i].source;  // never changes
        scene->setSourceActive(source, place.epoch != 0);
        if (place.epoch != 0) scene->setSourcePosition(source, place.position.x, place.position.y, place.position.z);
    }
    scene->setListener(now.position.x, now.position.y, now.position.z, now.ahead.x, now.ahead.y, now.ahead.z, now.up.x, now.up.y, now.up.z);
    scene->simulate(with_reverb);
    scene->exportParamsTo(scene_packet.data());

    std::lock_guard<std::mutex> lock(mutex);
    packet = scene_packet;
    packet_epochs.resize(scene_places.size());
    for (std::size_t i = 0; i < scene_places.size(); ++i) packet_epochs[i] = scene_places[i].epoch;
    packet_new = true;
}

float Engine::State::distance_gain(const Voice &voice) const {
    const IPLVector3 at = to_world(voice.settings.position);
    const float x = at.x - ears.position.x, y = at.y - ears.position.y, z = at.z - ears.position.z;
    const float distance = std::sqrt(x * x + y * y + z * z);
    const float full = voice.settings.distance * scale, end = voice.settings.range * scale;
    float gain = distance <= full ? 1 : full / distance;
    if (end > 0) {
        // the last quarter fades out
        const float t = limited((end - distance) / (end * 0.25f), 0, 1);
        gain *= t * t * (3 - 2 * t);
    }
    return gain;
}

void Engine::State::read(Voice &voice, float *left, float *right) {
    const Sound &sound = *voice.sound;
    const double frames = static_cast<double>(sound.frames());
    const double speed = static_cast<double>(sound.rate) / kRate * voice.settings.pitch;
    const std::int16_t *samples = sound.samples.data();
    const std::size_t channels = sound.channels;
    const auto count = static_cast<std::ptrdiff_t>(sound.frames());

    if (left == nullptr) {
        voice.cursor += speed * static_cast<double>(kBlock);
        if (voice.settings.loop) voice.cursor = std::fmod(voice.cursor, frames);
        else voice.done = voice.cursor >= frames;
        return;
    }
    const Kernel::Table &table = kernel.at(speed);
    const auto sample = [&](std::ptrdiff_t at, std::size_t channel) -> float {
        if (at < 0 || at >= count) {
            if (!voice.settings.loop) return 0;
            at %= count;
            if (at < 0) at += count;
        }
        return samples[static_cast<std::size_t>(at) * channels + channel];
    };
    for (std::size_t i = 0; i < kBlock; ++i) {
        const double whole = std::floor(voice.cursor);
        const auto first = static_cast<std::ptrdiff_t>(whole) - (Kernel::kPoints / 2 - 1);
        const auto &points = table[static_cast<std::size_t>((voice.cursor - whole) * Kernel::kPlaces + 0.5)];
        float sums[2] = {};
        if (first >= 0 && first + Kernel::kPoints <= count) {
            const std::int16_t *from = samples + static_cast<std::size_t>(first) * channels;
            if (channels == 1) {
                for (std::size_t k = 0; k < Kernel::kPoints; ++k) sums[0] += points[k] * from[k];
            } else {
                for (std::size_t k = 0; k < Kernel::kPoints; ++k) {
                    sums[0] += points[k] * from[k * 2];
                    sums[1] += points[k] * from[k * 2 + 1];
                }
            }
        } else {
            for (std::size_t c = 0; c < channels; ++c) {
                for (std::size_t k = 0; k < Kernel::kPoints; ++k) sums[c] += points[k] * sample(first + static_cast<std::ptrdiff_t>(k), c);
            }
        }
        if (channels == 1) sums[1] = sums[0];
        if (right == nullptr) {
            left[i] = (sums[0] + sums[1]) * 0.5f;
        } else {
            left[i] = sums[0];
            right[i] = sums[1];
        }
        voice.cursor += speed;
        if (voice.cursor >= frames) {
            if (voice.settings.loop) {
                voice.cursor = std::fmod(voice.cursor, frames);
            } else if (voice.cursor >= frames + Kernel::kPoints) {
                for (std::size_t k = i + 1; k < kBlock; ++k) {
                    left[k] = 0;
                    if (right != nullptr) right[k] = 0;
                }
                voice.done = true;
                return;
            }
        }
    }
}

void Engine::State::release(Slot &slot, int tail) {
    slot.voice = 0;
    slot.tail = slot.ready ? tail : 0;
    if (slot.tail == 0) {
        slot.epoch = 0;
        slot.ready = false;
        world->setSourceActive(slot.source, false);
    }
}

void Engine::State::assign_slots() {
    wanted.clear();
    for (Voice &voice : voices) {
        if (voice.silent() && voice.slot >= 0) {
            release(slots[static_cast<std::size_t>(voice.slot)], kTail);
            voice.slot = -1;
        }
        if (!voice.settings.spatial || voice.silent()) continue;
        voice.audible = distance_gain(voice) * voice.settings.gain * voice.fade;
        // who is heard stays so if the other one is hardly louder
        if (voice.slot >= 0) voice.audible *= 1.3f;
        if (voice.audible > 1e-5f || voice.slot >= 0) wanted.push_back(&voice);
    }
    if (wanted.size() > slots.size()) {
        std::nth_element(wanted.begin(), wanted.begin() + static_cast<std::ptrdiff_t>(slots.size()) - 1, wanted.end(), [](const Voice *a, const Voice *b) {
            if (a->settings.priority != b->settings.priority) return a->settings.priority > b->settings.priority;
            return a->audible != b->audible ? a->audible > b->audible : a->id < b->id;
        });
        for (std::size_t i = slots.size(); i < wanted.size(); ++i) {
            if (wanted[i]->slot < 0) continue;
            Slot &slot = slots[static_cast<std::size_t>(wanted[i]->slot)];
            // its last block goes from the level of now to nothing
            if (slot.ready && wanted[i]->started) {
                Voice &voice = *wanted[i];
                float *in = world->sourceInputData(slot.source);
                read(voice, in, nullptr);
                for (std::size_t k = 0; k < kBlock; ++k) in[k] *= voice.level * (1 - static_cast<float>(k + 1) / kBlock);
                voice.level = 0;
            }
            release(slot, kTail);
            wanted[i]->slot = -1;
        }
        wanted.resize(slots.size());
    }
    std::size_t next = 0;
    for (Voice *voice : wanted) {
        if (voice->slot >= 0) continue;
        while (next < slots.size() && (slots[next].voice != 0 || slots[next].tail > 0)) ++next;
        if (next == slots.size()) break;  // when the tails have ended
        Slot &slot = slots[next];
        slot.voice = voice->id;
        slot.epoch = ++epoch == 0 ? ++epoch : epoch;
        slot.ready = false;
        voice->slot = static_cast<int>(next);
    }
}

void Engine::State::render_voice(Voice &voice) {
    if (voice.silent()) return;
    voice.fade = limited(voice.fade - voice.fade_step, 0, 1);
    float target = voice.settings.paused ? 0 : voice.settings.gain * voice.fade;
    Slot *slot = voice.slot >= 0 ? &slots[static_cast<std::size_t>(voice.slot)] : nullptr;
    float by_distance = 1;
    if (voice.settings.spatial) {
        by_distance = distance_gain(voice);
        target *= by_distance;
        if (slot == nullptr) {
            // goes on without being heard
            voice.started = true;
            voice.level = 0;
            read(voice, nullptr, nullptr);
            voice.done |= voice.fade == 0;
            return;
        }
        if (!slot->ready) return;  // a few milliseconds
    }
    const float from = voice.started ? voice.level : target;
    const float step = (target - from) / kBlock;
    voice.started = true;
    voice.level = target;

    if (voice.settings.spatial) {
        float *in = world->sourceInputData(slot->source);
        read(voice, in, nullptr);
        for (std::size_t i = 0; i < kBlock; ++i) in[i] *= from + step * static_cast<float>(i + 1);
        const IPLVector3 at = to_world(voice.settings.position);
        world->setSourcePosition(slot->source, at.x, at.y, at.z);
        // the echo of a room gets quieter with half the distance only
        world->setSourceReverb(slot->source, by_distance > 1e-6f ? voice.settings.reverb / std::sqrt(by_distance) : 0);
    } else {
        std::array<float, kBlock> left, right;
        read(voice, left.data(), right.data());
        for (std::size_t i = 0; i < kBlock; ++i) {
            const float gain = from + step * static_cast<float>(i + 1);
            mix[i * 2] += left[i] * gain;
            mix[i * 2 + 1] += right[i] * gain;
        }
    }
    voice.done |= voice.fade == 0;
}

void Engine::State::run(Command &command) {
    const auto find = [&](Id id) -> Voice * {
        for (Voice &voice : voices) {
            if (voice.id == id) return &voice;
        }
        return nullptr;
    };
    if (auto *play = std::get_if<command::Play>(&command)) {
        Voice voice;
        voice.id = play->voice;
        voice.sound = std::move(play->sound);
        voice.settings = play->settings;
        voice.cursor = std::min(voice.settings.start * voice.sound->rate, static_cast<double>(voice.sound->frames()));
        if (voice.settings.loop) voice.cursor = std::fmod(voice.cursor, static_cast<double>(voice.sound->frames()));
        voices.push_back(std::move(voice));
    } else if (const auto *set = std::get_if<command::Set>(&command)) {
        if (Voice *voice = find(set->voice)) {
            apply(voice->settings, set->property, set->value);
            if (set->property == Property::Time) {
                const auto frames = static_cast<double>(voice->sound->frames());
                voice->cursor = std::min(voice->settings.start * voice->sound->rate, frames);
                if (voice->settings.loop) voice->cursor = std::fmod(voice->cursor, frames);
            }
        }
    } else if (const auto *move = std::get_if<command::Move>(&command)) {
        if (Voice *voice = find(move->voice)) voice->settings.position = move->position;
    } else if (const auto *stop = std::get_if<command::Stop>(&command)) {
        if (Voice *voice = find(stop->voice)) {
            // one that nobody hears yet, or any more, just ends
            if (!voice->started || voice->silent()) voice->done = true;
            else voice->fade_step = static_cast<float>(1 / std::max(1.0, stop->fade * kRate / kBlock));
        }
    } else if (const auto *tune = std::get_if<command::Tune>(&command)) {
        const auto value = static_cast<float>(tune->value);
        ::Tuning tuning = world->getTuning();
        switch (tune->tuning) {
        case Tuning::Volume: volume = limited(value, 0, 100); break;
        case Tuning::Reverb: tuning.reflectionsGain = limited(value, 0, 100); break;
        case Tuning::ReverbWidth: tuning.reverbWidth = limited(value, 0, 1); break;
        case Tuning::ReverbLimit: tuning.reverbTimeMax = limited(value, 0, 10); break;
        case Tuning::TransmissionFloor: tuning.transmissionFloor = limited(value, 0, 1); break;
        case Tuning::OcclusionRadius: break;  // of the scene
        }
        world->setTuning(tuning);
    }
}

// Never above 1: a block waits until the next one is known, so the level can be down before a peak.
void Engine::State::limit(float *block) {
    float peak = 0;
    for (const float value : mix) peak = std::max(peak, std::abs(value));
    if (!std::isfinite(peak)) {
        mix.fill(0);
        peak = 0;
    }
    constexpr float kMost = 0.98f;
    const float needed = peak > kMost ? kMost / peak : 1;
    // back up within about 200 ms
    const float end = std::min({needed, limit_next, limit_now + 0.025f});
    const float step = (end - limit_now) / kBlock;
    for (std::size_t i = 0; i < kBlock; ++i) {
        const float gain = limit_now + step * static_cast<float>(i + 1);
        block[i * 2] = delayed[i * 2] * gain;
        block[i * 2 + 1] = delayed[i * 2 + 1] * gain;
    }
    limit_now = end;
    limit_next = needed;
    delayed = mix;
}

void Engine::State::render_block() {
    bool imported = false;
    {
        std::lock_guard<std::mutex> lock(mutex);
        taken.swap(commands);
        ears = next_pose;
        if (packet_new) {
            import.swap(packet);
            import_epochs.swap(packet_epochs);
            packet_new = false;
            imported = true;
        }
    }
    for (Command &command : taken) run(command);

    if (imported) {
        world->importParamsFrom(import.data(), import.size());
        for (std::size_t i = 0; i < slots.size(); ++i) {
            Slot &slot = slots[i];
            if (slot.epoch == 0 || slot.ready || import_epochs[i] != slot.epoch) continue;
            slot.ready = true;
            world->resetSource(slot.source);
            world->setSourceActive(slot.source, true);
        }
    }

    mix.fill(0);
    assign_slots();
    bool heard = false;
    for (Voice &voice : voices) {
        render_voice(voice);
        heard |= !voice.silent();
    }
    quiet = heard ? 0 : quiet + 1;
    const bool sounds = quiet < static_cast<std::uint64_t>((settings.reverb_time + 0.5f) * kRate / kBlock);
    if (sounds) {
        world->setListener(ears.position.x, ears.position.y, ears.position.z, ears.ahead.x, ears.ahead.y, ears.ahead.z, ears.up.x, ears.up.y, ears.up.z);
        world->render();
        const float *left = world->renderOutputData(0), *right = world->renderOutputData(1);
        for (std::size_t i = 0; i < kBlock; ++i) {
            mix[i * 2] += left[i];
            mix[i * 2 + 1] += right[i];
        }
    }
    const float step = (volume - volume_now) / kBlock;
    for (std::size_t i = 0; i < kBlock; ++i) {
        const float gain = volume_now + step * static_cast<float>(i + 1);
        mix[i * 2] *= gain;
        mix[i * 2 + 1] *= gain;
    }
    volume_now = volume;
    limit(output.data());
    output_at = 0;

    for (Slot &slot : slots) {
        if (slot.tail > 0 && --slot.tail == 0) release(slot, 0);
    }
    for (Voice &voice : voices) {
        if (voice.done && voice.slot >= 0) release(slots[static_cast<std::size_t>(voice.slot)], kTail);
    }

    bool notify = false;
    {
        std::lock_guard<std::mutex> lock(mutex);
        // what was freed is freed by the other thread, also the strings of commands
        for (Voice &voice : voices) {
            if (voice.done) {
                ended.push_back(voice.id);
                unused.push_back(std::move(voice.sound));
                times.erase(voice.id);
                notify = true;
            } else {
                times[voice.id] = voice.cursor / voice.sound->rate;
            }
        }
        for (std::size_t i = 0; i < slots.size(); ++i) {
            const Slot &slot = slots[i];
            if (places[i].epoch != slot.epoch && slot.epoch != 0) places_new = notify = true;
            places[i].epoch = slot.epoch;
        }
        for (const Voice &voice : voices) {
            if (voice.slot >= 0 && !voice.done) places[static_cast<std::size_t>(voice.slot)].position = to_world(voice.settings.position);
        }
        pose = ears;
        playing = sounds;
    }
    std::erase_if(voices, [](const Voice &voice) { return voice.done; });
    taken.clear();
    ++blocks;
    if (notify) wake.notify_one();
}

void Engine::State::fill(float *out, std::size_t frames) {
    try {
        const NoDenormals guard;
        std::size_t left = frames * 2;
        while (left > 0) {
            if (output_at == output.size()) render_block();
            const std::size_t count = std::min(left, output.size() - output_at);
            std::memcpy(out, output.data() + output_at, count * sizeof(float));
            output_at += count;
            out += count;
            left -= count;
        }
    } catch (const std::exception &) {
        std::memset(out, 0, frames * 2 * sizeof(float));
    }
}

Engine::Engine(const Settings &settings, Listener listener) : state_(std::make_unique<State>(settings, std::move(listener))) {}
Engine::~Engine() = default;

void Engine::State::add(Command command, bool now) {
    bool many = false;
    std::vector<Command> late;
    {
        std::lock_guard<std::mutex> lock(mutex);
        commands.push_back(std::move(command));
        many = commands.size() % 1024 == 0;
        // Without an output this thread is the one that renders, but it does not have to. With one all of that belongs to its thread.
        if (many && ready && settings.output == Output::None) late.swap(commands);
    }
    for (Command &next : late) run(next);
    if (now || many) wake.notify_one();
}

void Engine::play(Id voice, SoundPtr sound, const VoiceSettings &settings) {
    if (sound == nullptr || sound->frames() == 0) return;
    VoiceSettings clean = settings;
    // the same limits as later
    apply(clean, Property::Gain, settings.gain);
    apply(clean, Property::Pitch, settings.pitch);
    apply(clean, Property::Distance, settings.distance);
    apply(clean, Property::Range, settings.range);
    apply(clean, Property::Reverb, settings.reverb);
    apply(clean, Property::Priority, settings.priority);
    apply(clean, Property::Time, settings.start);
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->times[voice] = clean.start;
    }
    state_->add(command::Play{voice, std::move(sound), clean}, true);
}

void Engine::set(Id voice, Property property, double value) {
    // the device may have stopped while everything was paused
    state_->add(command::Set{voice, property, value}, property == Property::Paused);
}

void Engine::move(Id voice, const Vector &position) {
    state_->add(command::Move{voice, position}, false);
}

void Engine::stop(Id voice, double fade) {
    state_->add(command::Stop{voice, fade}, true);
}

std::optional<double> Engine::time(Id voice) const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    const auto found = state_->times.find(voice);
    if (found == state_->times.end()) return std::nullopt;
    return found->second;
}

void Engine::set_listener(const Vector &position, const Vector &forward, const Vector &up) {
    const Pose pose{state_->to_world(position), State::turned(forward), State::turned(up)};
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->next_pose = pose;
}

void Engine::tune(Tuning tuning, double value) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (tuning == Tuning::OcclusionRadius) state_->scene_commands.emplace_back(command::Tune{tuning, value});
    else state_->commands.emplace_back(command::Tune{tuning, value});
}

void Engine::add(Id object, Mesh mesh) {
    for (std::size_t i = 0; i < mesh.vertices.size(); i += 3) {
        const IPLVector3 at = state_->to_world({mesh.vertices[i], mesh.vertices[i + 1], mesh.vertices[i + 2]});
        mesh.vertices[i] = at.x;
        mesh.vertices[i + 1] = at.y;
        mesh.vertices[i + 2] = at.z;
    }
    for (float &value : mesh.values) value = limited(value, 0, 1);
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->scene_commands.emplace_back(AddMesh{object, std::move(mesh)});
    }
    state_->wake.notify_one();
}

void Engine::place(Id object, const std::array<float, 12> &m) {
    // the same turn on both sides: x, z, -y
    static constexpr std::size_t kAxis[3] = {0, 2, 1};
    static constexpr float kSign[3] = {1, 1, -1};
    std::array<float, 12> matrix{};
    for (std::size_t row = 0; row < 3; ++row) {
        for (std::size_t column = 0; column < 3; ++column) {
            matrix[row * 4 + column] = limited(m[kAxis[row] * 4 + kAxis[column]] * kSign[row] * kSign[column], -1e4f, 1e4f);
        }
        matrix[row * 4 + 3] = limited(m[kAxis[row] * 4 + 3] * kSign[row] * state_->scale, -kFar, kFar);
    }
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->scene_commands.emplace_back(PlaceMesh{object, matrix});
    }
    state_->wake.notify_one();
}

void Engine::remove(Id object) {
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->scene_commands.emplace_back(RemoveMesh{object});
    }
    state_->wake.notify_one();
}

void Engine::trace(Id id, const Vector &from, const Vector &to) {
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->scene_commands.emplace_back(StartTrace{id, state_->to_world(from), state_->to_world(to)});
    }
    state_->wake.notify_one();
}

bool Engine::render(float *out, std::size_t frames) {
    State &state = *state_;
    if (!state.ready || state.settings.output != Output::None) return false;
    const NoDenormals guard;
    for (std::size_t done = 0; done < frames;) {
        if (state.output_at == state.output.size()) {
            constexpr std::uint64_t direct = kRate / kBlock * kDirectEvery.count() / 1000, reverb = kRate / kBlock * kReverbEvery.count() / 1000;
            bool changed = false, plays = false;
            {
                std::lock_guard<std::mutex> lock(state.mutex);
                changed = state.places_new;
                plays = state.playing;
            }
            {
                std::lock_guard<std::mutex> lock(state.scene_mutex);
                state.run_scene_commands();
                if (changed || (plays && state.blocks % direct == 0)) state.simulate(state.settings.reverb && (changed || state.blocks % reverb == 0));
            }
        }
        const std::size_t count = std::min(frames - done, (state.output_at == state.output.size() ? state.output.size() : state.output.size() - state.output_at) / 2);
        state.fill(out + done * 2, count);
        done += count;
    }
    return true;
}

}  // namespace lucid::audio
