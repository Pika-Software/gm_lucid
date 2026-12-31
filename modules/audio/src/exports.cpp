// What Dreamwork calls, see README.md. One job at a time.
#include "audio.hpp"

#include <cstdlib>
#include <utility>

namespace {

using namespace lucid::audio;

// never destroyed, made by the first call: nobody has to run constructors before
struct State {
    SoundPtr sound;
    std::string bytes;  // a file or an error
};

State &state() {
    static State *const instance = new State;
    return *instance;
}

}  // namespace

extern "C" {

char *audio_alloc(std::size_t size) {
    void *memory = std::malloc(size == 0 ? 1 : size);
    if (memory == nullptr) __builtin_trap();
    return static_cast<char *>(memory);
}

void audio_free(char *pointer) { std::free(pointer); }

int audio_decode(const char *data, std::size_t size, std::size_t limit) {
    state() = {};
    DecodeJob job;
    job.data = {data, size};
    job.limit = limit;
    Decoded result = decode(job);
    state() = {std::move(result.sound), std::move(result.error)};
    return state().sound == nullptr ? 1 : 0;
}

int audio_encode(const char *data, std::size_t size, std::uint32_t codec, std::uint32_t samples, std::uint32_t rate, std::uint32_t channels, double quality) {
    state() = {};
    if (codec > static_cast<std::uint32_t>(Codec::Opus) || samples > static_cast<std::uint32_t>(Samples::Float32)) {
        state().bytes = "unknown codec or format";
        return 1;
    }
    EncodeJob job;
    job.data = {data, size};
    job.codec = static_cast<Codec>(codec);
    job.samples = static_cast<Samples>(samples);
    job.rate = rate;
    job.channels = channels;
    job.quality = static_cast<float>(quality);
    Encoded result = encode(job);
    const bool failed = !result.error.empty();
    state().bytes = std::move(failed ? result.error : result.data);
    return failed ? 1 : 0;
}

std::uint32_t audio_rate() { return state().sound == nullptr ? 0 : state().sound->rate; }
std::uint32_t audio_channels() { return state().sound == nullptr ? 0 : state().sound->channels; }

const void *audio_output_ptr() { return state().sound == nullptr ? static_cast<const void *>(state().bytes.data()) : state().sound->samples.data(); }
std::size_t audio_output_len() { return state().sound == nullptr ? state().bytes.size() : state().sound->size(); }
void audio_output_free() { state() = {}; }

// the module has no imports
void emscripten_notify_memory_growth(std::size_t) {}
[[noreturn]] void celt_fatal(const char *, const char *, int) { __builtin_trap(); }
}

// the default prints, for which the module would need files
namespace std {
inline namespace __2 {
[[noreturn]] void __libcpp_verbose_abort(const char *, ...) noexcept { __builtin_trap(); }
}  // namespace __2
}  // namespace std
