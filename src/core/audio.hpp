#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Sounds in a scene: Steam Audio with an own mixer and the output to the sound card. Nothing here records.
namespace lucid::audio {

using Id = std::uint32_t;

inline constexpr std::uint32_t kRate = 48000;

// A decoded sound with 1 or 2 channels.
struct Sound {
    std::uint32_t rate = 0;
    std::uint32_t channels = 0;
    std::vector<std::int16_t> samples{};  // interleaved

    std::size_t frames() const { return channels == 0 ? 0 : samples.size() / channels; }
    std::size_t size() const { return samples.size() * sizeof(std::int16_t); }
};
using SoundPtr = std::shared_ptr<const Sound>;

struct DecodeJob {
    std::string_view data{};  // WAV, AIFF, MP3, FLAC, Ogg Vorbis or Ogg Opus, whatever its name says
    std::size_t limit = 512u * 1024 * 1024;  // of the decoded samples
    const std::atomic<bool> *stop = nullptr;
};
struct Decoded {
    SoundPtr sound{};
    std::string error{};  // not empty if it failed
};
Decoded decode(const DecodeJob &job) noexcept;

// How samples are stored, all of them in this byte order.
enum class Samples : std::uint8_t { Uint8, Int16, Int24, Int32, Float32 };
enum class Codec : std::uint8_t { Flac, Vorbis, Opus };
std::optional<Samples> find_samples(std::string_view name);
std::optional<Codec> find_codec(std::string_view name);

struct EncodeJob {
    std::string_view data{};  // interleaved samples
    Samples samples = Samples::Int16;
    std::uint32_t rate = kRate;
    std::uint32_t channels = 1;  // up to 8 for FLAC, else 1 or 2
    Codec codec = Codec::Flac;
    float quality = 5;        // 0 to 10. FLAC loses nothing, only floats become int24
    std::size_t limit = 512u * 1024 * 1024;  // of the file
    const std::atomic<bool> *stop = nullptr;
};
struct Encoded {
    std::string data{};  // a FLAC or Ogg file, the ones of Opus always have 48000 Hz
    std::string error{};  // not empty if it failed
};
Encoded encode(const EncodeJob &job) noexcept;

// Axes and units are the ones of the game: x forward, y left, z up. Settings::units of them are one meter.
struct Vector {
    float x = 0, y = 0, z = 0;
};

inline constexpr std::size_t kBlock = 256;

enum class Output : std::uint8_t {
    Device,  // the default one of the system, sounds also go on if there is none
    Silent,  // like a device that nobody hears, for tests
    None,    // only render() moves the time
};

struct Settings {
    Output output = Output::Device;
    std::uint32_t sources = 32;  // voices in the scene that are heard at once, others go on silently
    bool reverb = true;
    std::uint32_t rays = 1024;
    std::uint32_t bounces = 8;
    std::uint32_t samples = 16;  // rays to a source to find out how much of it is covered
    std::uint32_t threads = 2;
    float reverb_time = 2;       // seconds, the longest that can be measured
    float units = 52.49f;
};

struct VoiceSettings {
    bool spatial = false;  // else it is heard as it is
    Vector position{};
    float gain = 1;
    float pitch = 1;
    float distance = 52.49f;  // up to here it has its full level, behind that half of it for twice the distance
    float range = 0;          // where it is not heard any more, 0: everywhere
    float reverb = 1;
    bool loop = false;
    bool paused = false;
    int priority = 0;
    double start = 0;  // seconds
};

enum class Property : std::uint8_t { Gain, Pitch, Distance, Range, Reverb, Loop, Paused, Priority, Time };
enum class Tuning : std::uint8_t { Volume, Reverb, ReverbWidth, ReverbLimit, OcclusionRadius, TransmissionFloor };
std::optional<Property> find_property(std::string_view name);
std::optional<Tuning> find_tuning(std::string_view name);
// Within what is possible.
void apply(VoiceSettings &settings, Property property, double value);

// Indices from 0, three for a triangle. Per material: absorption of low, middle and high tones, scattering, transmission of the three.
struct Mesh {
    std::vector<float> vertices{};
    std::vector<std::int32_t> triangles{};
    std::vector<std::int32_t> materials{};  // one for each triangle
    std::vector<float> values{};
    bool movable = false;
};
// Why the mesh can't be used, empty if it can.
std::string check(const Mesh &mesh);

// 0 to 1: level by distance ( to one meter ), what is not covered, what gets through ( low, middle, high ), what the air leaves.
using Trace = std::array<float, 8>;

// Called by any thread, once for every id that is written there.
struct Listener {
    std::function<void(std::string backend)> ready{};
    std::function<void(std::string error)> failed{};  // nothing works after that
    std::function<void(Id voice)> ended{};
    std::function<void(Id trace, const Trace &result)> traced{};
};

// Everything is done in the background and in the order of the calls. All of it is called by one thread.
class Engine {
public:
    Engine(const Settings &settings, Listener listener);
    ~Engine();
    Engine(const Engine &) = delete;
    Engine &operator=(const Engine &) = delete;

    void play(Id voice, SoundPtr sound, const VoiceSettings &settings);
    void set(Id voice, Property property, double value);
    void move(Id voice, const Vector &position);
    void stop(Id voice, double fade);
    // Seconds in the sound, nothing if it ended.
    std::optional<double> time(Id voice) const;

    void set_listener(const Vector &position, const Vector &forward, const Vector &up);
    void tune(Tuning tuning, double value);

    // `mesh` has passed check().
    void add(Id object, Mesh mesh);
    // 3 rows of 4 numbers, from the vertices to the world.
    void place(Id object, const std::array<float, 12> &matrix);
    void remove(Id object);
    void trace(Id id, const Vector &from, const Vector &to);

    // With Output::None: the next samples, left and right by turns. `false` if it is not ready.
    bool render(float *out, std::size_t frames);

private:
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace lucid::audio
