#include "text.hpp"

#include <cstdint>
#include <cstring>

namespace lucid {

bool is_utf8(std::string_view text) {
    const auto *at = reinterpret_cast<const std::uint8_t *>(text.data()), *const end = at + text.size();
    while (at != end) {
        if (end - at >= 8) {
            std::uint64_t word;
            std::memcpy(&word, at, 8);
            if ((word & 0x8080808080808080u) == 0) {
                at += 8;
                continue;
            }
        }
        const std::uint8_t first = *at++;
        if (first < 0x80) continue;
        int more = 0;
        std::uint8_t low = 0x80, high = 0xBF;  // of the second byte: no overlong forms, no surrogates, up to U+10FFFF
        if (first >= 0xC2 && first <= 0xDF) more = 1;
        else if (first >= 0xE0 && first <= 0xEF) more = 2, low = first == 0xE0 ? 0xA0 : 0x80, high = first == 0xED ? 0x9F : 0xBF;
        else if (first >= 0xF0 && first <= 0xF4) more = 3, low = first == 0xF0 ? 0x90 : 0x80, high = first == 0xF4 ? 0x8F : 0xBF;
        else return false;
        while (more-- > 0) {
            if (at == end || *at < low || *at > high) return false;
            ++at;
            low = 0x80, high = 0xBF;
        }
    }
    return true;
}

}  // namespace lucid
