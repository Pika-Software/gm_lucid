#pragma once

#include <algorithm>
#include <string>
#include <string_view>

namespace lucid {

// Only ASCII letters have two cases here, like in the engine.
inline char lower_letter(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

inline std::string lower_text(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), lower_letter);
    return out;
}

inline bool same_text(std::string_view a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return lower_letter(x) == lower_letter(y); });
}

bool is_utf8(std::string_view text);

}  // namespace lucid
