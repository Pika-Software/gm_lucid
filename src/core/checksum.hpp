#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

// The checksums of `std.checksum`. All of them continue from a state, so data can come in parts.
namespace lucid::checksum {

std::uint32_t adler32(std::uint32_t value, std::string_view data);

struct Fletcher {
    std::uint32_t a = 0, b = 0;
    std::optional<std::uint8_t> pending{};  // Fletcher-32: the first byte of a word that is not complete
};
void fletcher16(Fletcher &state, std::string_view data);
void fletcher32(Fletcher &state, std::string_view data);

// Any CRC of 8, 16 or 32 bits. The value is the bare register: no initial value, no final xor. With `reflected` the register
// is reflected too, the polynomial never is. Keeps the tables it made, for one thread.
class Crc {
public:
    std::uint32_t update(unsigned width, std::uint32_t polynomial, bool reflected, std::uint32_t value, std::string_view data);

private:
    using Tables = std::array<std::array<std::uint32_t, 256>, 8>;
    const Tables &tables(unsigned width, std::uint32_t polynomial, bool reflected);
    std::unordered_map<std::uint64_t, std::unique_ptr<Tables>> tables_;
};

// 8 or 16 bytes, big endian like the canonical form of xxHash.
std::string xxh3(std::string_view data, bool wide, std::uint64_t seed);

}  // namespace lucid::checksum
