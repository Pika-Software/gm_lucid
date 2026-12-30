// Tests of the image converter without Lua. Usage: image_test [name], image_test --bench [file...], or for tests/image_native.mjs:
// image_test --serve
#include "../src/core/image.hpp"
#include "../src/core/runtime.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

using namespace lucid;
using namespace std::string_literals;
using Clock = std::chrono::steady_clock;

namespace {

int failures = 0;

#define CHECK(condition)                                                  \
    do {                                                                  \
        if (!(condition)) {                                               \
            std::printf("  %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

std::string u32(std::size_t value) {
    std::string out(4, '\0');
    for (std::size_t i = 0; i < 4; ++i) out[i] = static_cast<char>(value >> (8 * i));
    return out;
}

std::size_t read_u32(const std::string &data, std::size_t at) {
    std::size_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) value |= static_cast<std::size_t>(static_cast<unsigned char>(data.at(at + i))) << (8 * i);
    return value;
}

struct Picture {
    std::size_t width = 0, height = 0, loops = 0;
    std::vector<std::pair<std::size_t, std::string>> frames{};  // delay, pixels

    std::string pack() const {
        std::string out = "TCFR" + u32(width) + u32(height) + u32(frames.size()) + u32(loops);
        for (const auto &[delay, pixels] : frames) out += u32(delay) + pixels;
        return out;
    }
    static Picture unpack(const std::string &data) {
        Picture out;
        if (data.size() < 20 || data.compare(0, 4, "TCFR") != 0) return out;
        out.width = read_u32(data, 4);
        out.height = read_u32(data, 8);
        out.loops = read_u32(data, 16);
        const std::size_t size = out.width * out.height * 4;
        for (std::size_t i = 0; i < read_u32(data, 12); ++i) {
            const std::size_t at = 20 + i * (4 + size);
            out.frames.emplace_back(read_u32(data, at), data.substr(at + 4, size));
        }
        return out;
    }
    bool operator==(const Picture &) const = default;
};

image::Result convert(const std::string &data, const std::string &options) { return image::convert({data, options}); }

std::string made(const std::string &data, const std::string &options) {
    image::Result result = convert(data, options);
    if (!result.error.empty()) std::printf("  %s: %s\n", options.c_str(), result.error.c_str());
    CHECK(result.error.empty());
    return result.output;
}

Picture decoded(const std::string &data) { return Picture::unpack(made(data, R"({"format":"frames"})")); }

// Smooth colors with some noise. `alpha` 0 opaque, 1 only 0 and 255, 2 everything.
Picture photo(std::size_t width, std::size_t height, std::size_t frames, int alpha, std::uint32_t seed = 1) {
    std::mt19937 random(seed);
    Picture out{width, height, 0, {}};
    for (std::size_t f = 0; f < frames; ++f) {
        std::string pixels;
        pixels.reserve(width * height * 4);
        for (std::size_t y = 0; y < height; ++y) {
            for (std::size_t x = 0; x < width; ++x) {
                const double u = static_cast<double>(x) / 23 + static_cast<double>(f), v = static_cast<double>(y) / 17;
                const auto noise = static_cast<double>(random() % 9);
                pixels += static_cast<char>(static_cast<int>(120 + 100 * std::sin(u + v) + noise));
                pixels += static_cast<char>(static_cast<int>(120 + 100 * std::cos(u) + noise));
                pixels += static_cast<char>(static_cast<int>(120 + 100 * std::sin(v * 2) + noise));
                pixels += static_cast<char>(alpha == 0 ? 255 : alpha == 1 ? ((x / 5 + y / 5) % 3 == 0 ? 0 : 255) : static_cast<int>(127 + 127 * std::sin(u * 0.7)));
            }
        }
        out.frames.emplace_back(50 + f * 10, std::move(pixels));
    }
    return out;
}

double difference(const std::string &a, const std::string &b, bool alpha = true) {
    if (a.size() != b.size() || a.empty()) return 1e9;
    double sum = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!alpha && i % 4 == 3) continue;
        const double d = static_cast<unsigned char>(a[i]) - static_cast<double>(static_cast<unsigned char>(b[i]));
        sum += d * d;
    }
    return std::sqrt(sum / static_cast<double>(a.size()));
}

const std::pair<std::size_t, std::size_t> kSizes[] = {{1, 1}, {2, 3}, {5, 4}, {17, 9}, {64, 64}, {130, 71}, {1, 40}, {40, 1}};

// Formats that lose nothing.
void exact() {
    for (const auto &[width, height] : kSizes) {
        for (int alpha = 0; alpha < 3; ++alpha) {
            Picture source = photo(width, height, 1, alpha);
            source.frames[0].first = 0;
            for (const char *options : {R"({"format":"png"})", R"({"format":"webp"})", R"({"format":"vtf","pixel_format":"RGBA8888"})",
                                        R"({"format":"vtf","pixel_format":"bgra8888","mipmaps":false})", R"({"format":"vtf","pixel_format":"ABGR8888"})",
                                        R"({"format":"vtf","pixel_format":"ARGB8888"})", R"({"format":"frames"})"}) {
                CHECK(decoded(made(source.pack(), options)) == source);
            }
            if (alpha != 0) continue;
            for (const char *options : {R"({"format":"vtf","pixel_format":"RGB888"})", R"({"format":"vtf","pixel_format":"BGR888"})", R"({"format":"vtf","pixel_format":"BGRX8888"})"}) {
                CHECK(decoded(made(source.pack(), options)) == source);
            }
        }
    }
    Picture animation = photo(33, 21, 5, 1);
    animation.loops = 7;
    CHECK(decoded(made(animation.pack(), R"({"format":"webp"})")) == animation);
    Picture vtf = decoded(made(animation.pack(), R"({"format":"vtf","pixel_format":"BGRA8888"})"));
    CHECK(vtf.frames.size() == 5 && vtf.loops == 0);
    for (std::size_t i = 0; i < vtf.frames.size(); ++i) CHECK(vtf.frames[i].second == animation.frames[i].second);
}

void gif() {
    // few colors stay exact
    std::mt19937 random(3);
    for (const int colors : {1, 2, 3, 4, 5, 16, 17, 100, 255, 256}) {
        Picture source{50, 31, 0, {}};
        for (std::size_t f = 0; f < 3; ++f) {
            std::string pixels;
            for (int i = 0; i < 50 * 31; ++i) {
                const auto color = random() % static_cast<unsigned>(colors);
                if (color == 0) pixels += "\0\0\0\0"s;
                else pixels += {static_cast<char>(color * 7), static_cast<char>(color), static_cast<char>(color * 31), '\xff'};
            }
            source.frames.emplace_back(100 * (f + 1), pixels);
        }
        for (const std::size_t loops : {0u, 1u, 2u, 9u}) {
            source.loops = loops;
            const Picture back = decoded(made(source.pack(), R"({"format":"gif"})"));
            CHECK(back == source);
        }
    }
    // many are close, and alpha stays where it was
    for (const auto &[width, height] : kSizes) {
        const Picture source = photo(width, height, 2, 1);
        const Picture back = decoded(made(source.pack(), R"({"format":"gif","delay":44})"));
        CHECK(back.width == width && back.frames.size() == 2);
        for (std::size_t f = 0; f < back.frames.size(); ++f) {
            CHECK(back.frames[f].first == 50);
            const std::string &a = source.frames[f].second, &b = back.frames[f].second;
            double sum = 0;
            for (std::size_t i = 0; i < a.size(); i += 4) {
                CHECK(a[i + 3] == b[i + 3]);
                for (std::size_t c = 0; c < 3 && a[i + 3] != 0; ++c) sum += std::pow(static_cast<unsigned char>(a[i + c]) - static_cast<unsigned char>(b[i + c]), 2);
            }
            CHECK(std::sqrt(sum / static_cast<double>(a.size())) < 6);
        }
    }
}

void lossy() {
    for (const auto &[width, height] : kSizes) {
        const Picture source = photo(width, height, 1, 0);
        const Picture jpeg = decoded(made(source.pack(), R"({"format":"jpeg","quality":95})"));
        CHECK(jpeg.width == width && jpeg.height == height);
        CHECK(difference(source.frames[0].second, jpeg.frames.at(0).second) < 8);
        const Picture smooth = photo(width, height, 1, 2);
        const Picture dxt5 = decoded(made(smooth.pack(), R"({"format":"vtf"})"));
        CHECK(difference(smooth.frames[0].second, dxt5.frames.at(0).second) < 6);
        const Picture dxt1 = decoded(made(source.pack(), R"({"format":"vtf","pixel_format":"DXT1"})"));
        CHECK(difference(source.frames[0].second, dxt1.frames.at(0).second) < 6);
    }
}

// A file as the engine writes it, the first face and the largest mipmap have to be found in it.
std::string vtf_file(unsigned minor, std::size_t format, std::size_t width, std::size_t height, std::size_t flags, std::size_t frames, std::size_t first,
                     std::size_t mips, std::size_t depth, const std::string &body) {
    std::string head = "VTF\0"s + u32(7) + u32(minor) + u32(minor >= 3 ? 96 : minor == 2 ? 80 : 64) + u32(width | height << 16) + u32(flags) + u32(frames | first << 16);
    head.resize(52);
    head += u32(format) + static_cast<char>(mips) + u32(0xFFFFFFFF) + "\0\0"s + static_cast<char>(depth) + '\0';
    head.resize(minor >= 3 ? 96 : minor == 2 ? 80 : 64);
    if (minor >= 3) {
        head.replace(68, 4, u32(2));
        head.replace(80, 8, "CRC\2"s + u32(1234));
        head.replace(88, 8, "\x30\0\0\0"s + u32(96));
    }
    return head + body;
}

void vtf() {
    for (const unsigned minor : {1u, 2u, 3u, 5u}) {
        // 2x2 cubemap of one frame: 1x1 and 2x2 of every face, the values count up
        const std::size_t faces = minor == 5 ? 6 : 7;
        std::string body;
        for (std::size_t i = 0; i < faces * 5 * 4; ++i) body += static_cast<char>(i);
        const Picture cube = decoded(vtf_file(minor, 0, 2, 2, 0x4000, 1, 0, 2, 1, body));
        CHECK(cube.frames.at(0).second == body.substr(faces * 4, 16));
    }
    std::string volume;
    for (int i = 0; i < (2 + 16) * 4; ++i) volume += static_cast<char>(i);
    CHECK(decoded(vtf_file(2, 0, 2, 2, 0, 1, 0, 2, 4, volume)).frames.at(0).second == volume.substr(8, 16));
    const auto pixel = [](std::size_t format, const std::string &body) { return decoded(vtf_file(2, format, 1, 1, 0, 1, 0, 1, 1, body)).frames.at(0).second; };
    CHECK(pixel(4, "\x1f\x00"s) == "\xff\0\0\xff"s && pixel(17, "\x1f\x00"s) == "\0\0\xff\xff"s);
    CHECK(pixel(5, "\x40") == "\x40\x40\x40\xff" && pixel(6, "\x40\x10") == "\x40\x40\x40\x10");
    CHECK(pixel(19, "\x0f\x80"s) == "\0\0\xff\x88"s && pixel(21, "\x00\xfc"s) == "\xff\0\0\xff"s && pixel(18, "\x00\x7c"s) == "\xff\0\0\xff"s);
    CHECK(pixel(14, "\x03\0\0\0\0\0\0\0\x00\xf8\0\0\0\0\0\0"s) == "\xff\0\0\x33"s);
    // the mode of DXT1 with transparent black
    CHECK(pixel(20, "\0\0\x00\xf8\x03\0\0\0"s) == "\0\0\0\0"s);
    CHECK(convert(vtf_file(2, 24, 1, 1, 0, 1, 0, 1, 1, "12345678"), R"({"format":"png"})").error.find("unsupported image format 24") != std::string::npos);

    const std::string flags = made(photo(4, 4, 1, 0).pack(), R"({"format":"vtf","flags":["ssbump","TEXTUREFLAGS_SRGB"],"clamp":true,"point_sample":true})");
    CHECK(read_u32(flags, 20) == (0x8000000 | 0x40 | 0xC | 1) && flags[56] == 3);
    CHECK(read_u32(made(photo(4, 4, 1, 0).pack(), R"({"format":"vtf","flags":2.56e2,"mipmaps":false})"), 20) == 0x300);
}

void refused() {
    const std::string data = photo(4, 4, 1, 0).pack();
    const auto error = [](const std::string &bytes, const std::string &options) { return convert(bytes, options).error; };
    CHECK(error("nothing", R"({"format":"png"})") == "unknown image format");
    CHECK(error("", R"({"format":"png"})") == "unknown image format");
    CHECK(error(data, R"({"format":"bmp"})") == "unsupported target format 'bmp'");
    CHECK(error(data, R"({"format":"vtf","flags":["nope"]})") == "unknown VTF flag 'nope'");
    CHECK(error(data, R"({"format":"vtf","pixel_format":"P8"})").find("unsupported pixel format") != std::string::npos);
    for (const char *options : {"", "{", "[]", "{}", R"({"format"})", R"({"format":1})", R"({"format":"png"} x)", R"({"format":"png","quality":"x"})", R"({"format":"png","quality":-1})",
                                R"({"format":"png","delay":1.5})", R"({"format":"png","mipmaps":1})", R"({"format":"png","flags":[1]})", R"({"format":"png","flags":["ssbump")",
                                R"({"format":"png","other":[[[[[[[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]]]]]]]})"}) {
        CHECK(error(data, options).starts_with("invalid options"));
    }
    CHECK(error(data, R"( { "format" : "png" , "x" : { "a" : [ 1 , { } , "\u0041\"" ] , "b" : null } , "delay" : null , "flags" : { } } )").empty());
    const auto too_large = [&](const std::string &bytes) { return error(bytes, R"({"format":"png"})").find("too large") != std::string::npos; };
    CHECK(too_large("TCFR" + u32(20000) + u32(1) + u32(1) + u32(0)));
    CHECK(too_large("TCFR" + u32(16384) + u32(16384) + u32(1) + u32(0)));
    CHECK(too_large("TCFR" + u32(1) + u32(1) + u32(0xFFFFFFFF) + u32(0)));
    CHECK(too_large(vtf_file(2, 0, 16000, 16000, 0, 1, 0, 1, 1, "")));
    CHECK(error("TCFR" + u32(1) + u32(1) + u32(0) + u32(0), R"({"format":"png"})") == "frames container has no frames");
    image::Job job{data, R"({"format":"frames"})"};
    job.limit = 32;
    CHECK(convert(data, R"({"format":"frames"})").error.empty());
    job.limit = 1 << 20;
    const std::string big = photo(600, 600, 1, 0).pack();
    job.data = big;
    CHECK(image::convert(job).error.find("too large") != std::string::npos);
}

// Files that end too early or have wrong bytes: an error or some picture, never a crash.
void damaged() {
    std::mt19937 random(5);
    const std::string still = photo(40, 30, 1, 2).pack(), animation = photo(20, 15, 4, 1).pack();
    for (const char *options : {R"({"format":"png"})", R"({"format":"jpeg"})", R"({"format":"gif"})", R"({"format":"webp"})", R"({"format":"vtf"})", R"({"format":"vtf","pixel_format":"RGB888"})"}) {
        for (const std::string &source : {still, animation}) {
            const std::string file = made(source, options);
            for (std::size_t size = 0; size < file.size(); size += 1 + file.size() / 60) CHECK(!convert(file.substr(0, size), R"({"format":"frames"})").error.empty());
            for (int i = 0; i < 300; ++i) {
                std::string bad = file;
                for (int k = 0; k < 1 + i % 4; ++k) bad[random() % (i % 2 == 0 ? std::min<std::size_t>(bad.size(), 100) : bad.size())] = static_cast<char>(random());
                image::Job job{bad, R"({"format":"frames"})"};
                job.limit = 32 << 20;
                const image::Result result = image::convert(job);
                CHECK(result.error.empty() != result.output.empty());
            }
        }
    }
}

void threads() {
    Runtime runtime;
    std::map<Id, std::string> expected;
    for (std::uint32_t i = 0; i < 24; ++i) {
        const std::string source = photo(60 + i, 50, 1 + i % 3, 1, i).pack();
        for (const char *format : {"png", "jpeg", "gif", "webp", "vtf"}) {
            const std::string options = R"({"format":")"s + format + "\"}";
            expected.emplace(runtime.run_image(source, options), convert(source, options).output);
        }
    }
    const Id bad = runtime.run_image("nothing", R"({"format":"png"})");
    std::size_t done = 0;
    const auto limit = Clock::now() + std::chrono::seconds(60);
    while (done <= expected.size() && Clock::now() < limit) {
        const auto event = runtime.poll();
        if (!event) {
            std::this_thread::yield();
            continue;
        }
        ++done;
        if (event->id == bad) CHECK(event->failed && event->data == "unknown image format");
        else CHECK(!event->failed && event->data == expected.at(event->id));
    }
    CHECK(done == expected.size() + 1);
}

// The end of a Lua state does not wait for a large picture.
void shutdown() {
    const std::string source = photo(3000, 2500, 1, 2).pack();
    for (const char *format : {"png", "gif", "webp", "vtf"}) {
        auto runtime = std::make_unique<Runtime>();
        CHECK(runtime->run_image(source, R"({"format":")"s + format + "\"}") != 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        const auto start = Clock::now();
        runtime.reset();
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
        if (took > 1500) std::printf("  %s: %d ms\n", format, static_cast<int>(took));
        CHECK(took <= 1500);
    }
}

// Requests on stdin: sizes of data and options ( 4 bytes each ), then both. Answers: 0 or 1 and the size ( 4 bytes each ), then the bytes.
int serve() {
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    std::uint32_t head[2];
    while (std::fread(head, 1, sizeof head, stdin) == sizeof head) {
        std::string data(head[0], '\0'), options(head[1], '\0');
        if (std::fread(data.data(), 1, data.size(), stdin) != data.size() || std::fread(options.data(), 1, options.size(), stdin) != options.size()) return 1;
        const image::Result result = convert(data, options);
        const std::string &out = result.error.empty() ? result.output : result.error;
        head[0] = result.error.empty() ? 0 : 1;
        head[1] = static_cast<std::uint32_t>(out.size());
        std::fwrite(head, 1, sizeof head, stdout);
        std::fwrite(out.data(), 1, out.size(), stdout);
        std::fflush(stdout);
    }
    return 0;
}

int bench(int count, char **files) {
    std::vector<std::pair<std::string, std::string>> sources{{"1024x1024", photo(1024, 1024, 1, 2).pack()}};
    for (int i = 0; i < count; ++i) {
        std::ifstream stream(files[i], std::ios::binary);
        sources.emplace_back(files[i], decoded(std::string(std::istreambuf_iterator<char>(stream), {})).pack());
    }
    for (const auto &[name, source] : sources) {
        std::printf("%s\n", name.c_str());
        const Picture picture = Picture::unpack(source);
        for (const char *options : {R"({"format":"png"})", R"({"format":"jpeg"})", R"({"format":"gif"})", R"({"format":"webp"})", R"({"format":"vtf","pixel_format":"DXT1"})",
                                    R"({"format":"vtf","pixel_format":"DXT5"})", R"({"format":"vtf","pixel_format":"BGRA8888"})"}) {
            const auto start = Clock::now();
            const std::string file = made(source, options);
            const auto middle = Clock::now();
            const Picture back = decoded(file);
            const auto end = Clock::now();
            const auto ms = [](auto time) { return std::chrono::duration<double, std::milli>(time).count(); };
            std::printf("  %-44s write %7.1f ms, read %6.1f ms, %9zu bytes, error %.2f\n", options, ms(middle - start), ms(end - middle), file.size(),
                        difference(picture.frames[0].second, back.frames.at(0).second, false));
            std::fflush(stdout);
        }
    }
    return failures;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc > 1 && std::strcmp(argv[1], "--serve") == 0) return serve();
    if (argc > 1 && std::strcmp(argv[1], "--bench") == 0) return bench(argc - 2, argv + 2);
    const std::pair<const char *, void (*)()> tests[] = {
        {"exact", exact}, {"gif", gif}, {"lossy", lossy}, {"vtf", vtf}, {"refused", refused}, {"damaged", damaged}, {"threads", threads}, {"shutdown", shutdown},
    };
    for (const auto &[label, test] : tests) {
        if (argc > 1 && std::strcmp(argv[1], label) != 0) continue;
        const int before = failures;
        test();
        std::printf("%s: %s\n", label, failures == before ? "ok" : "FAILED");
        std::fflush(stdout);
    }
    return failures == 0 ? 0 : 1;
}
