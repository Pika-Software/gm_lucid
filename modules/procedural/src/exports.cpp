// What Dreamwork calls, see README.md. One job at a time.
#include "noise.hpp"

namespace {

double output[lucid::noise::kMost];

}  // namespace

extern "C" {

double *output_ptr() { return output; }

int fill(std::uint32_t seed, std::uint32_t algorithm, std::uint32_t size, std::int32_t octaves, double frequency, double lacunarity, double persistence, double x,
         double y, double z, std::uint32_t width, std::uint32_t height, std::uint32_t depth, int is_flat) {
    return lucid::noise::fill({seed, algorithm, size, octaves, frequency, lacunarity, persistence, x, y, z, width, height, depth, is_flat != 0}, output);
}

int scatter(std::uint32_t seed, std::int32_t candidates, double size, double distance, double left, double bottom, double right, double top) {
    return lucid::noise::scatter({seed, candidates, size, distance, left, bottom, right, top}, output);
}

// the module has no imports
void emscripten_notify_memory_growth(std::size_t) {}
}

// the default prints, for which the module would need files
namespace std {
inline namespace __2 {
[[noreturn]] void __libcpp_verbose_abort(const char *, ...) noexcept { __builtin_trap(); }
}  // namespace __2
}  // namespace std
