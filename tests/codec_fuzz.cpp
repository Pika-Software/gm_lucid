// libFuzzer for the decoders and the round trips: every server can send such data to its players.
// cmake --preset fuzz && cmake --build --preset fuzz && build/fuzz/codec_fuzz -max_total_time=60 -max_len=4096
#include "../src/core/codec.hpp"

#include <cstdint>
#include <cstdlib>
#include <string_view>

using namespace lucid::codec;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *input, std::size_t size) {
    if (size < 8) return 0;
    Job job;
    job.operation = static_cast<Operation>(input[0] % 8);
    job.option = input[1] % 12;
    job.flags = job.operation == Operation::LzmaEncode ? 4096u << input[2] % 8 : input[2] % 6;
    const std::size_t extra = input[3] % 8 == 0 ? std::size_t{input[4]} % (size - 7) : 4;
    const std::string_view text(reinterpret_cast<const char *>(input), size);
    job.extra = text.substr(4, extra);
    job.data = text.substr(4 + extra);
    job.limit = 1 << 18;

    const bool encodes = job.operation == Operation::Deflate || job.operation == Operation::Lz4Encode ||
                         job.operation == Operation::LzmaEncode || job.operation == Operation::LzwEncode;
    const Result result = process(job);
    if (!encodes) {
        if (result.output.size() > job.limit) std::abort();
        return 0;
    }
    // formats of LZW made of random bytes can have padding that nobody can tell from data, codec_test has the real ones
    if (!result.error.empty() || job.operation == Operation::LzwEncode) return 0;
    Job back = job;
    back.operation = static_cast<Operation>(static_cast<int>(job.operation) + 1);
    back.data = result.output;
    const Result again = process(back);
    if (!again.error.empty() || again.output != job.data) std::abort();
    return 0;
}
