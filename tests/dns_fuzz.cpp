// libFuzzer for answers of DNS servers. The first byte is the type of the only record, the rest its data; or all of it is a message.
// cmake --preset fuzz && cmake --build --preset fuzz && build/fuzz/dns_fuzz -max_total_time=60 -max_len=1024
#include "../src/core/dns.hpp"

#include <cstdint>
#include <cstdlib>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *input, std::size_t size) {
    static constexpr int kTypes[] = {1, 2, 5, 6, 12, 13, 15, 16, 28, 33, 35, 43, 44, 46, 48, 52, 59, 60, 64, 65, 256, 257, 65280};
    if (size == 0) return 0;
    std::string data(reinterpret_cast<const char *>(input + 1), size - 1);
    if (input[0] < 200) {
        const int type = kTypes[input[0] % std::size(kTypes)];
        const auto u16 = [](std::size_t value) { return std::string{static_cast<char>(value >> 8), static_cast<char>(value)}; };
        data = std::string("\0\1\x81\x80\0\1\0\1\0\0\0\0\1a\0\0\1\0\1\1a\0", 22) + u16(static_cast<std::size_t>(type)) + std::string("\0\1\0\0\0\1", 6) + u16(data.size()) + data;
    }
    const lucid::dns::Reply all = lucid::dns::parse(data), open = lucid::dns::parse(data, true);
    if (open.answers.size() > all.answers.size()) std::abort();
    for (const auto &record : all.answers) {
        for (const char c : record.data) {
            if (c < 32) std::abort();
        }
    }
    return 0;
}
