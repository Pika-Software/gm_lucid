#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// What the process and the computer tell about themselves. Nothing here identifies a computer: no serial numbers, names or
// addresses, every joined server can ask for it.
namespace lucid::system {

// Whether the game was started with this launch option. Asked from the system: Lua can change neither it nor the answer.
bool has_option(std::string_view option);

struct Hardware {
    std::string processor{};                 // empty if unknown
    unsigned threads = 0;                    // of the processor
    std::vector<std::string> instructions{};  // extensions that the processor and the system support, "avx2"
    std::uint64_t memory = 0;                // bytes
    std::vector<std::string> graphics{};     // empty if unknown
};

// Asked once, takes milliseconds.
const Hardware &hardware();

}  // namespace lucid::system
