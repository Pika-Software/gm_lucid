// What Dreamwork calls, see README.md. One job at a time.
#include "image.hpp"

#include <cstdlib>
#include <utility>

namespace {

// never destroyed, made by the first call: nobody has to run constructors before
std::string &output() {
    static std::string *const instance = new std::string;
    return *instance;
}

}  // namespace

extern "C" {

char *tc_alloc(std::size_t size) {
    void *memory = std::malloc(size == 0 ? 1 : size);
    if (memory == nullptr) __builtin_trap();
    return static_cast<char *>(memory);
}

void tc_free(char *pointer, std::size_t) { std::free(pointer); }

int tc_convert(const char *data, std::size_t size, const char *options, std::size_t options_size) {
    output() = {};
    lucid::image::Job job;
    job.data = {data, size};
    job.options = {options, options_size};
    lucid::image::Result result = lucid::image::convert(job);
    const bool failed = !result.error.empty();
    output() = std::move(failed ? result.error : result.output);
    return failed ? 1 : 0;
}

const char *tc_output_ptr() { return output().data(); }
std::size_t tc_output_len() { return output().size(); }
void tc_output_free() { std::string().swap(output()); }

// the module has no imports
void emscripten_notify_memory_growth(std::size_t) {}
}

// the default prints, for which the module would need files
namespace std {
inline namespace __2 {
[[noreturn]] void __libcpp_verbose_abort(const char *, ...) noexcept { __builtin_trap(); }
}  // namespace __2
}  // namespace std
