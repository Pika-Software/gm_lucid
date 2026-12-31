// Tests of compression and checksums without Lua. Usage: codec_test [name], or for tests/codec.py: codec_test --serve
#include "../src/core/checksum.hpp"
#include "../src/core/runtime.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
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
using codec::Operation;

namespace {

int failures = 0;

#define CHECK(condition)                                                  \
    do {                                                                  \
        if (!(condition)) {                                               \
            std::printf("  %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

using namespace std::string_literals;

struct Format {
    const char *name;
    Operation encode, decode;
    std::string extra;
    std::uint32_t option, flags;
};

const std::vector<Format> &formats() {
    static const std::vector<Format> all{
        {"deflate 0", Operation::Deflate, Operation::Inflate, "", 0, 0},
        {"deflate 1", Operation::Deflate, Operation::Inflate, "", 1, 0},
        {"deflate 6", Operation::Deflate, Operation::Inflate, "", 6, 0},
        {"deflate 9", Operation::Deflate, Operation::Inflate, "", 9, 0},
        {"deflate fixed", Operation::Deflate, Operation::Inflate, "", 6, 1},
        {"deflate huffman", Operation::Deflate, Operation::Inflate, "", 6, 3},
        {"deflate rle", Operation::Deflate, Operation::Inflate, "", 6, 4},
        {"deflate dictionary", Operation::Deflate, Operation::Inflate, "the quick brown fox", 6, 0},
        {"lz4 1", Operation::Lz4Encode, Operation::Lz4Decode, "", 1, 0},
        {"lz4 100", Operation::Lz4Encode, Operation::Lz4Decode, "", 100, 0},
        {"lzma 0", Operation::LzmaEncode, Operation::LzmaDecode, "", 0, 65536},
        {"lzma 5", Operation::LzmaEncode, Operation::LzmaDecode, "", 5, 65536},
        // literal bits, max width, flags, pad
        {"lzw", Operation::LzwEncode, Operation::LzwDecode, "\x08\x10\x00\x00"s, 0, 0},
        {"lzw reset", Operation::LzwEncode, Operation::LzwDecode, "\x08\x0c\x08\x00"s, 0, 0},
        {"lzw gif", Operation::LzwEncode, Operation::LzwDecode, "\x08\x0c\x0b\x00"s, 0, 0},
        {"lzw tiff", Operation::LzwEncode, Operation::LzwDecode, "\x08\x0c\x1f\x00"s, 0, 0},
        {"lzw base64", Operation::LzwEncode, Operation::LzwDecode,
         "\x08\x10\x3a=ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"s, 0, 0},
    };
    return all;
}

codec::Result encode(const Format &format, std::string_view data) {
    codec::Job job;
    job.operation = format.encode;
    job.data = data;
    job.extra = format.extra;
    job.option = format.option;
    job.flags = format.flags;
    return codec::process(job);
}

codec::Result decode(const Format &format, std::string_view data, std::size_t limit = codec::kLimit) {
    codec::Job job;
    job.operation = format.decode;
    job.data = data;
    job.extra = format.extra;
    job.limit = limit;
    return codec::process(job);
}

std::string text(std::size_t size, unsigned seed) {
    static const char *words[] = {"local ", "function", "( ", " )", "end\n", "the quick brown fox ", "player", "return ", "0x7F", "\0\xFF\x80"};
    std::mt19937 random(seed);
    std::string out;
    while (out.size() < size) out += words[random() % 10];
    out.resize(size);
    return out;
}

std::string noise(std::size_t size, unsigned seed) {
    std::mt19937 random(seed);
    std::string out(size, '\0');
    for (char &byte : out) byte = static_cast<char>(random());
    return out;
}

void round_trips() {
    std::vector<std::string> inputs{"", "a", "ab", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", std::string(300000, 'x'), noise(200000, 1), text(3000000, 2)};
    for (unsigned size = 3; size < 70; ++size) inputs.push_back(text(size, size));
    for (const Format &format : formats()) {
        for (const std::string &input : inputs) {
            const codec::Result packed = encode(format, input);
            CHECK(packed.error.empty());
            const codec::Result out = decode(format, packed.output);
            if (!out.error.empty() || out.output != input) {
                std::printf("  %s, %zu bytes: %s\n", format.name, input.size(), out.error.c_str());
                ++failures;
            }
        }
    }
}

void limits() {
    const std::string bomb(5000000, '\0');
    for (const Format &format : formats()) {
        const std::string packed = encode(format, bomb).output;
        CHECK(decode(format, packed, bomb.size()).output == bomb);
        for (const std::size_t limit : {bomb.size() - 1, std::size_t{4096}, std::size_t{1}, std::size_t{0}}) {
            const codec::Result out = decode(format, packed, limit);
            CHECK(out.error.find("larger than") != std::string::npos && out.output.empty());
        }
        CHECK(decode(format, encode(format, "").output, 0).error.empty());
    }
}

void damaged() {
    std::mt19937 random(7);
    const std::string input = text(20000, 3);
    for (const Format &format : formats()) {
        const std::string packed = encode(format, input).output;
        // LZW has no way to know that the end is missing, and without the end code everything is there
        const bool notices = format.decode != Operation::LzwDecode;
        for (const std::size_t size : {std::size_t{0}, std::size_t{1}, std::size_t{12}, packed.size() / 2, packed.size() - 1}) {
            const codec::Result out = decode(format, std::string_view(packed).substr(0, size));
            CHECK(!notices || out.output != input);
            CHECK(!notices || !out.error.empty() || (size == 0 && format.decode == Operation::Lz4Decode));
        }
        for (int i = 0; i < 300; ++i) {
            std::string broken = packed;
            for (unsigned n = random() % 4 + 1; n != 0; --n) broken[random() % (i % 2 ? broken.size() : std::min<std::size_t>(broken.size(), 40))] = static_cast<char>(random());
            const codec::Result out = decode(format, broken, 1 << 20);
            CHECK(out.output.size() <= 1 << 20);
        }
        for (unsigned i = 0; i < 300; ++i) decode(format, noise(i, i), 1 << 20);
    }
    // a header that claims a dictionary and data of 4 GiB must not allocate them
    const codec::Result huge = decode(formats()[11], "\x5d\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\0\0\0\0\0\0\0"s);
    CHECK(!huge.error.empty());
}

void refused_options() {
    codec::Job job;
    job.data = "abc";
    job.option = 10;
    CHECK(!codec::process(job).error.empty());
    job.option = 6;
    job.flags = 5;
    CHECK(!codec::process(job).error.empty());
    job.operation = Operation::LzmaEncode;
    for (const std::uint32_t size : {0u, 4095u, 0xFFFFFFFFu}) {
        job.flags = size;
        CHECK(!codec::process(job).error.empty());
    }
    for (const std::string &extra : {""s, "\x08\x10\x00"s, "\x00\x10\x00\x00"s, "\x09\x10\x00\x00"s, "\x08\x08\x00\x00"s, "\x08\x11\x00\x00"s, "\x08\x10\x00\x00" "abc"s}) {
        job.operation = Operation::LzwEncode;
        job.extra = extra;
        CHECK(!codec::process(job).error.empty());
        job.operation = Operation::LzwDecode;
        CHECK(!codec::process(job).error.empty());
    }
    CHECK(!encode({"", Operation::LzwEncode, Operation::LzwDecode, "\x07\x10\x00\x00"s, 0, 0}, "\x80").error.empty());
}

void consumed() {
    const std::string input = text(100000, 4);
    const codec::Result packed = encode(formats()[2], input);
    const codec::Result out = decode(formats()[2], packed.output + "trailer");
    CHECK(out.output == input && out.consumed == packed.output.size());
}

void checksums() {
    using namespace checksum;
    const std::string digits = "123456789";
    Crc crc;
    // the check values of the catalogue of CRCs, register before the last xor
    CHECK(~crc.update(32, 0x04C11DB7, true, 0xFFFFFFFF, digits) == 0xCBF43926);
    CHECK(~crc.update(32, 0x1EDC6F41, true, 0xFFFFFFFF, digits) == 0xE3069283);
    CHECK(~crc.update(32, 0x04C11DB7, false, 0xFFFFFFFF, digits) == 0xFC891918);
    CHECK(crc.update(16, 0x1021, false, 0, digits) == 0x31C3);
    CHECK(crc.update(16, 0x8005, true, 0, digits) == 0xBB3D);
    CHECK(crc.update(8, 0x07, false, 0, digits) == 0xF4);
    CHECK(crc.update(8, 0x31, true, 0, digits) == 0xA1);
    CHECK(adler32(1, "Wikipedia") == 0x11E60398);
    CHECK(xxh3("", false, 0) == "\x2d\x06\x80\x05\x38\xd3\x94\xc2"s);
    Fletcher state;
    fletcher16(state, "abcde");
    CHECK((state.b << 8 | state.a) == 0xC8F0);
    state = {};
    fletcher32(state, "abcde");
    CHECK(state.pending == 'e');

    // in parts of any size
    const std::string data = noise(200001, 5);
    const auto parts = [&](auto update) {
        std::mt19937 random(9);
        for (std::size_t at = 0; at < data.size();) {
            const std::string_view part = std::string_view(data).substr(at, random() % 3000);
            update(part);
            at += part.size();
        }
    };
    for (const unsigned width : {8u, 16u, 32u}) {
        for (const bool reflected : {false, true}) {
            for (const std::uint32_t polynomial : {0x04C11DB7u, 0x1021u, 0x31u}) {
                const std::uint32_t mask = 0xFFFFFFFFu >> (32 - width);
                std::uint32_t value = 0x5A & mask;
                parts([&](std::string_view part) { value = crc.update(width, polynomial & mask, reflected, value, part); });
                CHECK(value == crc.update(width, polynomial & mask, reflected, 0x5A & mask, data));
            }
        }
    }
    Fletcher whole, split;
    fletcher32(whole, data);
    parts([&](std::string_view part) { fletcher32(split, part); });
    CHECK(whole.a == split.a && whole.b == split.b && whole.pending == split.pending);
    for (std::uint32_t polynomial = 0; polynomial < 1000; ++polynomial) crc.update(32, polynomial, false, 0, digits);
}

void threads() {
    Runtime runtime;
    std::map<Id, std::string> expected;
    for (unsigned i = 0; i < 100; ++i) {
        std::string input = text(50000, i);
        codec::Job job;
        job.operation = i % 2 ? Operation::Deflate : Operation::LzmaEncode;
        job.option = 5;
        job.flags = i % 2 ? 0 : 65536;
        expected.emplace(runtime.run(job, input, ""), input);
    }
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (!expected.empty() && std::chrono::steady_clock::now() < end) {
        const auto event = runtime.poll();
        if (!event) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        const auto found = expected.find(event->id);
        CHECK(event->type == Event::Type::Result && !event->failed && found != expected.end());
        if (found == expected.end()) return;
        const Format &format = formats()[event->data[0] == 0x5d ? 11 : 2];
        CHECK(decode(format, event->data).output == found->second);
        expected.erase(found);
    }
    CHECK(expected.empty());

    codec::Job job;
    job.operation = Operation::Inflate;
    const Id id = runtime.run(job, "\xFF\xFF", "");
    for (;;) {
        const auto event = runtime.poll();
        if (!event) continue;
        CHECK(event->id == id && event->failed && !event->data.empty());
        break;
    }
}

// The game changes the map or quits while jobs run: nobody waits for them.
void shutdown() {
    const std::string input = noise(8 << 20, 6);
    for (int i = 0; i < 6; ++i) {
        auto runtime = std::make_unique<Runtime>();
        for (int n = 0; n < 20; ++n) {
            codec::Job job;
            job.operation = n % 2 ? Operation::LzmaEncode : Operation::Lz4Encode;
            job.option = 9;
            job.flags = 1 << 24;
            runtime->run(job, input, "");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(i * 10));
        const auto start = std::chrono::steady_clock::now();
        runtime.reset();
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
    }
}

// Requests on stdin: a line "operation option flags size-of-extra size-of-data", then the bytes. Answers "ok|error size", then the bytes.
int serve() {
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    char name[32];
    unsigned option = 0, flags = 0;
    std::size_t extra_size = 0, size = 0;
    while (std::scanf("%31s %u %u %zu %zu", name, &option, &flags, &extra_size, &size) == 5) {
        std::getchar();
        std::string extra(extra_size, '\0'), data(size, '\0');
        if (std::fread(extra.data(), 1, extra_size, stdin) != extra_size || std::fread(data.data(), 1, size, stdin) != size) return 1;
        codec::Job job;
        const auto operation = codec::find_operation(name);
        if (!operation) return 1;
        job.operation = *operation;
        job.option = option;
        job.flags = flags;
        job.extra = extra;
        job.data = data;
        const codec::Result result = codec::process(job);
        const std::string &out = result.error.empty() ? result.output : result.error;
        std::printf("%s %zu\n", result.error.empty() ? "ok" : "error", out.size());
        std::fwrite(out.data(), 1, out.size(), stdout);
        std::fflush(stdout);
    }
    return 0;
}

// What a client has: a flood of jobs is refused, and what was taken never fails.
void memory() {
    Limits limits;
    limits.memory = 8 * 1024 * 1024;
    Runtime runtime;
    runtime.set_limits(limits);
    const std::string bomb(3 * 1024 * 1024, '\0');
    const std::string packed = encode(formats()[2], bomb).output;
    codec::Job job;
    job.operation = Operation::Inflate;
    std::size_t started = 0, refused = 0, done = 0;
    for (int i = 0; i < 5000; ++i) (runtime.run(job, packed, "") != 0 ? started : refused) += 1;
    CHECK(started > 10 && refused > 10);
    // nobody polls: the threads stop soon after the limit, each may still add one result
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(120);  // ThreadSanitizer is slow
    while (done < started && std::chrono::steady_clock::now() < limit) {
        const auto event = runtime.poll();
        if (!event) {
            std::this_thread::yield();
            continue;
        }
        CHECK(!event->failed && event->data.size() == bomb.size());
        ++done;
    }
    CHECK(done == started);
    // everything was given back, also for a job that is larger than the limit
    CHECK(runtime.run(job, std::string(20 * 1024 * 1024, 'x'), "") != 0);
    CHECK(runtime.run(job, packed, "") == 0);
    // the end while the threads wait
    Runtime full;
    full.set_limits(limits);
    while (full.run(job, packed, "") != 0) {
    }
}

}  // namespace

int main(int argc, char **argv) {
    if (argc > 1 && std::strcmp(argv[1], "--serve") == 0) return serve();
    const std::pair<const char *, void (*)()> tests[] = {
        {"round_trips", round_trips}, {"limits", limits}, {"damaged", damaged}, {"refused_options", refused_options},
        {"consumed", consumed}, {"checksums", checksums}, {"threads", threads}, {"shutdown", shutdown}, {"memory", memory},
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
