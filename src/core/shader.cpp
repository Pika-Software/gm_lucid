#include "shader.hpp"

#include "files.hpp"

#include <lucid_shader.h>

#include <uv.h>

#include <exception>

#if defined(_WIN32)
#define LUCID_SHADER_FILE "lucid_shader_win64.dll"
#elif defined(__APPLE__)
#define LUCID_SHADER_FILE "lucid_shader_osx64.dll"
#else
#define LUCID_SHADER_FILE "lucid_shader_linux64.dll"
#endif

namespace lucid::shader {
namespace {

// Far more than any shader of the game needs, but the end of one that unrolls loops forever.
constexpr std::size_t kMemoryLimit = std::size_t{1} << 30;
constexpr std::uint32_t kTimeLimitMs = 10000;

struct Library {
    lucid_shader_compile_function compile = nullptr;
    lucid_shader_release_function release = nullptr;
};

template <typename Find>
Library read(Find find) {
    const auto version = reinterpret_cast<lucid_shader_version_function>(find("lucid_shader_version"));
    if (version == nullptr || version() != LUCID_SHADER_VERSION) return {};
    Library library;
    library.compile = reinterpret_cast<lucid_shader_compile_function>(find("lucid_shader_compile"));
    library.release = reinterpret_cast<lucid_shader_release_function>(find("lucid_shader_release"));
    return library.compile != nullptr && library.release != nullptr ? library : Library{};
}

// Only from the folder of this module: no search in paths that somebody else could write to.
Library load() {
    const std::string folder = files::module_folder();
    static uv_lib_t module;  // stays loaded
    if (folder.empty() || uv_dlopen((folder + LUCID_SHADER_FILE).c_str(), &module) != 0) return {};
    return read([](const char *name) {
        void *symbol = nullptr;
        return uv_dlsym(&module, name, &symbol) == 0 ? symbol : nullptr;
    });
}

const Library &library() {
    static const Library loaded = load();
    return loaded;
}

int cancelled(void *context) { return static_cast<const std::atomic<bool> *>(context)->load(std::memory_order_relaxed) ? 1 : 0; }

}  // namespace

bool available() { return library().compile != nullptr; }

Result compile(std::string_view request, const std::atomic<bool> &stop) noexcept {
    Result result;
    try {
        if (!available()) {
            result.failed = true;
            result.messages = LUCID_SHADER_FILE " is missing";
            return result;
        }
        lucid_shader_job job{};
        job.request = reinterpret_cast<const std::uint8_t *>(request.data());
        job.request_size = request.size();
        job.memory_limit = kMemoryLimit;
        job.time_limit_ms = kTimeLimitMs;
        job.cancelled = cancelled;
        job.context = const_cast<std::atomic<bool> *>(&stop);

        struct Release {
            ~Release() { library().release(); }
        } release;  // also if there is no memory for the copies
        lucid_shader_result answer{};
        library().compile(&job, &answer);
        result.failed = answer.status < 0;
        if (answer.output_size != 0) result.output.assign(answer.output, answer.output_size);
        if (answer.messages_size != 0) result.messages.assign(answer.messages, answer.messages_size);
        if (result.failed && result.messages.empty()) result.messages = "error " + std::to_string(answer.status);
    } catch (const std::exception &) {
        result = Result{};
        result.failed = true;
    }
    return result;
}

}  // namespace lucid::shader
