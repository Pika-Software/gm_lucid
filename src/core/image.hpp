#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// Converts VTF, PNG, JPEG, GIF and WebP into each other. Calls share nothing and can run in any thread.
namespace lucid::image {

// the default of Job::limit
inline constexpr std::size_t kLimit = std::size_t{512} * 1024 * 1024;

struct Job {
    std::string_view data;     // a file of any of the formats, or the frames that "frames" makes
    std::string_view options;  // JSON, see modules/image/README.md
    std::size_t limit = kLimit;  // the most bytes of all decoded frames, also of the output
    const std::atomic<bool> *stop = nullptr;
};

struct Result {
    std::string output{};
    std::string error{};  // empty if it worked
};

// Never throws, also not when the memory is over. The code returns errors instead of throwing them: the WebAssembly build
// ( modules/image ) has no exceptions, there only a lack of memory is fatal.
Result convert(const Job &job) noexcept;

}  // namespace lucid::image
