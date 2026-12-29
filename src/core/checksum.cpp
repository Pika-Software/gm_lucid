#include "checksum.hpp"

#define XXH_INLINE_ALL
#include <xxhash.h>
#include <zlib.h>

#include <algorithm>

namespace lucid::checksum {
namespace {

const std::uint8_t *bytes(std::string_view data) { return reinterpret_cast<const std::uint8_t *>(data.data()); }

std::uint32_t reflect(std::uint32_t value, unsigned width) {
    std::uint32_t result = 0;
    for (unsigned i = 0; i < width; ++i) result |= (value >> i & 1u) << (width - 1 - i);
    return result;
}

}  // namespace

std::uint32_t adler32(std::uint32_t value, std::string_view data) {
    return static_cast<std::uint32_t>(::adler32_z(value, bytes(data), data.size()));
}

void fletcher16(Fletcher &state, std::string_view data) {
    std::uint64_t a = state.a, b = state.b;
    while (!data.empty()) {
        // far from an overflow, the modulo is what costs
        const std::string_view part = data.substr(0, 1 << 16);
        data.remove_prefix(part.size());
        for (const char byte : part) {
            a += static_cast<std::uint8_t>(byte);
            b += a;
        }
        a %= 255;
        b %= 255;
    }
    state.a = static_cast<std::uint32_t>(a);
    state.b = static_cast<std::uint32_t>(b);
}

void fletcher32(Fletcher &state, std::string_view data) {
    if (data.empty()) return;
    std::uint64_t a = state.a, b = state.b;
    if (state.pending) {
        a = (a + *state.pending + bytes(data)[0] * 256u) % 65535;
        b = (b + a) % 65535;
        data.remove_prefix(1);
        state.pending.reset();
    }
    if (data.size() % 2 != 0) {
        state.pending = static_cast<std::uint8_t>(data.back());
        data.remove_suffix(1);
    }
    while (!data.empty()) {
        const std::string_view part = data.substr(0, 1 << 16);
        data.remove_prefix(part.size());
        const std::uint8_t *in = bytes(part);
        for (std::size_t i = 0; i < part.size(); i += 2) {
            a += in[i] + in[i + 1] * 256u;
            b += a;
        }
        a %= 65535;
        b %= 65535;
    }
    state.a = static_cast<std::uint32_t>(a);
    state.b = static_cast<std::uint32_t>(b);
}

const Crc::Tables &Crc::tables(unsigned width, std::uint32_t polynomial, bool reflected) {
    const std::uint64_t key = std::uint64_t{width} << 33 | std::uint64_t{reflected} << 32 | polynomial;
    if (const auto found = tables_.find(key); found != tables_.end()) return *found->second;
    // the polynomial comes from Lua: a script that tries all of them must not fill the memory
    if (tables_.size() >= 64) tables_.clear();

    auto made = std::make_unique<Tables>();
    Tables &t = *made;
    // not reflected: at the top of 32 bits, so one loop does every width
    const std::uint32_t shifted = reflected ? reflect(polynomial, width) : polynomial << (32 - width);
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t value = reflected ? i : i << 24;
        for (int bit = 0; bit < 8; ++bit) {
            if (reflected) value = value >> 1 ^ (value & 1 ? shifted : 0);
            else value = value << 1 ^ (value & 0x80000000u ? shifted : 0);
        }
        t[0][i] = value;
    }
    for (std::size_t k = 1; k < t.size(); ++k) {
        for (std::size_t i = 0; i < 256; ++i) {
            const std::uint32_t value = t[k - 1][i];
            t[k][i] = reflected ? value >> 8 ^ t[0][value & 0xFF] : value << 8 ^ t[0][value >> 24];
        }
    }
    return *tables_.emplace(key, std::move(made)).first->second;
}

std::uint32_t Crc::update(unsigned width, std::uint32_t polynomial, bool reflected, std::uint32_t value, std::string_view data) {
    const std::uint8_t *in = bytes(data);
    std::size_t size = data.size();
    if (width == 32 && polynomial == 0x04C11DB7 && reflected) return ~static_cast<std::uint32_t>(::crc32_z(~value, in, size));

    const Tables &t = tables(width, polynomial, reflected);
    if (reflected) {
        for (; size >= 8; size -= 8, in += 8) {
            const std::uint32_t low = value ^ (in[0] | in[1] << 8 | in[2] << 16 | static_cast<std::uint32_t>(in[3]) << 24);
            value = t[7][low & 0xFF] ^ t[6][low >> 8 & 0xFF] ^ t[5][low >> 16 & 0xFF] ^ t[4][low >> 24] ^
                    t[3][in[4]] ^ t[2][in[5]] ^ t[1][in[6]] ^ t[0][in[7]];
        }
        for (; size != 0; --size, ++in) value = value >> 8 ^ t[0][(value ^ *in) & 0xFF];
        return value;
    }
    value <<= 32 - width;
    for (; size >= 8; size -= 8, in += 8) {
        const std::uint32_t high = value ^ (static_cast<std::uint32_t>(in[0]) << 24 | in[1] << 16 | in[2] << 8 | in[3]);
        value = t[7][high >> 24] ^ t[6][high >> 16 & 0xFF] ^ t[5][high >> 8 & 0xFF] ^ t[4][high & 0xFF] ^
                t[3][in[4]] ^ t[2][in[5]] ^ t[1][in[6]] ^ t[0][in[7]];
    }
    for (; size != 0; --size, ++in) value = value << 8 ^ t[0][value >> 24 ^ *in];
    return value >> (32 - width);
}

std::string xxh3(std::string_view data, bool wide, std::uint64_t seed) {
    if (wide) {
        XXH128_canonical_t digest;
        XXH128_canonicalFromHash(&digest, XXH3_128bits_withSeed(data.data(), data.size(), seed));
        return {reinterpret_cast<const char *>(digest.digest), sizeof(digest.digest)};
    }
    XXH64_canonical_t digest;
    XXH64_canonicalFromHash(&digest, XXH3_64bits_withSeed(data.data(), data.size(), seed));
    return {reinterpret_cast<const char *>(digest.digest), sizeof(digest.digest)};
}

}  // namespace lucid::checksum
