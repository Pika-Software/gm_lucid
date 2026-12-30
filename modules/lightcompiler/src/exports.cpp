// What Dreamwork calls, see README.md. One job at a time, every instance has one scene.
#include "light.hpp"

#include <cstdlib>
#include <string>

namespace {

// never destroyed, made by the first call: nobody has to run constructors before
lucid::light::Baker &baker() {
    static auto *const instance = new lucid::light::Baker;
    return *instance;
}

std::string &output() {
    static auto *const instance = new std::string;
    return *instance;
}

}  // namespace

extern "C" {

char *lc_alloc(std::size_t size) {
    void *memory = std::malloc(size == 0 ? 1 : size);
    if (memory == nullptr) __builtin_trap();
    return static_cast<char *>(memory);
}

void lc_free(char *pointer) { std::free(pointer); }

// 0, or 1 if the input is broken
int lc_change(const char *data, std::size_t size) { return baker().change({data, size}) ? 0 : 1; }

int lc_bake(const char *data, std::size_t size) {
    output() = {};
    return baker().bake({data, size}, output()) ? 0 : 1;
}

const char *lc_output_ptr() { return output().data(); }
std::size_t lc_output_len() { return output().size(); }

// the module has no imports
void emscripten_notify_memory_growth(std::size_t) {}
}

// the default prints, for which the module would need files
namespace std {
inline namespace __2 {
[[noreturn]] void __libcpp_verbose_abort(const char *, ...) noexcept { __builtin_trap(); }
}  // namespace __2
}  // namespace std
