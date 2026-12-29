// What Dreamwork calls, see README.md. One job at a time.
#include "codec.hpp"

#include <algorithm>
#include <cstdarg>

namespace {

using namespace lucid::codec;

// never destroyed, made by the first call: nobody has to run constructors before
struct State {
    std::string input;
    Result result;
    std::size_t limit = kLimit;
};

State &state() {
    static State *const instance = new State;
    return *instance;
}

}  // namespace

extern "C" {

char *prepare(std::size_t size) {
    std::string &input = state().input;
    // a new one: growing would copy the last input
    if (size > input.capacity()) input = {};
    input.resize(size);
    return input.data();
}

void set_limit(std::size_t limit) { state().limit = limit; }

int process(std::uint32_t operation, std::size_t size, std::uint32_t option, std::uint32_t flags) {
    State &s = state();
    s.result = {};
    if (operation > static_cast<std::uint32_t>(Operation::LzwDecode)) {
        s.result.error = "unknown compression operation";
    } else if (size > s.input.size()) {
        s.result.error = "input length exceeds prepared buffer";
    } else {
        Job job;
        job.operation = static_cast<Operation>(operation);
        job.data = std::string_view(s.input).substr(0, size);
        job.extra = std::string_view(s.input).substr(size);
        job.option = option;
        job.flags = flags;
        // LZ4 blocks bring their own limit
        job.limit = job.operation == Operation::Lz4Decode ? std::min<std::size_t>(option, s.limit) : s.limit;
        s.result = lucid::codec::process(job);
    }
    if (s.result.error.empty()) return 0;
    s.result.output = std::move(s.result.error);
    return -1;
}

const char *output_ptr() { return state().result.output.data(); }
std::size_t output_len() { return state().result.output.size(); }
std::size_t consumed() { return state().result.consumed; }

// the module has no imports
void emscripten_notify_memory_growth(std::size_t) {}
}

// the default prints, for which the module would need files
namespace std {
inline namespace __2 {
[[noreturn]] void __libcpp_verbose_abort(const char *, ...) noexcept { __builtin_trap(); }
}  // namespace __2
}  // namespace std
