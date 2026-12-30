#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// Argon2, scrypt, AES, X25519, Ed25519 and RSA: the jobs of modules/crypto as native code, with the same input, output and
// status codes ( modules/crypto/README.md ). Calls share nothing and can run in any thread.
namespace lucid::crypto {

inline constexpr int kOk = 0;
inline constexpr int kFailed = -1;       // a wrong tag, padding or signature
inline constexpr int kBadInput = -3;     // also lengths that are not the ones of the input
inline constexpr int kStopped = -100;
inline constexpr int kOutOfMemory = -22;

inline constexpr std::size_t kMaxValues = 9;
using Values = std::array<std::uint32_t, kMaxValues>;

struct Operation {
    std::string_view name;
    std::size_t count;    // of the values
    bool slow;            // takes a large part of a second or more
    // how long the input has to be, negative if the values make no sense
    std::int64_t (*size)(const Values &values);
    int (*call)(const std::uint8_t *input, const Values &values);
    // what it needs besides the input. A double: the values can be anything
    double (*memory)(const Values &values);
};

// "argon2", "aes_gcm_encrypt", ... or nullptr
const Operation *find_operation(std::string_view name);

struct Job {
    const Operation *operation = nullptr;
    std::string_view input;
    Values values{};
    std::uint64_t memory = std::uint64_t{2} << 30;  // the most it may need
    std::uint64_t time_ms = 0;                      // then it is stopped, 0 is no limit. RSA keys can't be stopped, they take seconds
    const std::atomic<bool> *stop = nullptr;
};

struct Result {
    int status = kOk;
    std::string output{};  // empty after an error
};

// Never throws, also not when the memory is over.
Result process(const Job &job) noexcept;

// Overwrites secrets, the compiler can't leave it out.
void wipe(void *data, std::size_t size) noexcept;

}  // namespace lucid::crypto
