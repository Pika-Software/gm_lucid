#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// One-shot compression, the formats are the ones of `std.compress`. Calls share nothing and can run in any thread.
namespace lucid::codec {

enum class Operation : std::uint8_t { Deflate, Inflate, Lz4Encode, Lz4Decode, LzmaEncode, LzmaDecode, LzwEncode, LzwDecode };

// "deflate", "inflate", "lz4_encode", ...
std::optional<Operation> find_operation(std::string_view name);

// the default of Job::limit
inline constexpr std::size_t kLimit = 256 * 1024 * 1024;

struct Job {
    Operation operation = Operation::Deflate;
    std::string_view data;
    std::string_view extra;       // Deflate, Inflate: dictionary, Lzw: format
    std::uint32_t option = 0;     // Deflate, LzmaEncode: level, Lz4Encode: acceleration
    std::uint32_t flags = 0;      // Deflate: strategy, LzmaEncode: size of the dictionary
    std::size_t limit = kLimit;   // the largest decoded output
    const std::atomic<bool> *stop = nullptr;
};

struct Result {
    std::string output{};
    std::string error{};          // empty if it worked
    std::size_t consumed = 0;     // Inflate: size of the stream, anything can follow it
};

// Never throws, also not when the memory is over.
Result process(const Job &job) noexcept;

}  // namespace lucid::codec
