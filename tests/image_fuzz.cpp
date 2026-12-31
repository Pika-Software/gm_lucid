// libFuzzer for the image converter: every server can send such files to its players. Start it with the files of modules/image/tests/fixtures.
// cmake --preset fuzz && cmake --build --preset fuzz && build/fuzz/image_fuzz -max_total_time=60 -max_len=8192 corpus modules/image/tests/fixtures
#include "../src/core/image.hpp"

#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <string_view>

using namespace lucid;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *input, std::size_t size) {
    static constexpr std::string_view kOptions[] = {R"({"format":"frames"})", R"({"format":"frames"})", R"({"format":"gif"})", R"({"format":"png"})", R"({"format":"webp"})",
                                                    R"({"format":"jpeg"})", R"({"format":"vtf"})", R"({"format":"vtf","pixel_format":"DXT1"})"};
    if (size == 0) return 0;
    image::Job job;
    job.data = {reinterpret_cast<const char *>(input), size};
    job.options = kOptions[input[size - 1] % std::size(kOptions)];
    job.limit = 1 << 20;
    // the options are text of a server too
    if (input[0] == '{') {
        job.options = job.data;
        static constexpr std::string_view kFrames{"TCFR\1\0\0\0\1\0\0\0\1\0\0\0\0\0\0\0\0\0\0\0abcd", 28};
        job.data = kFrames;
    }
    const image::Result result = image::convert(job);
    if (result.error.empty() == result.output.empty()) std::abort();
    return 0;
}
