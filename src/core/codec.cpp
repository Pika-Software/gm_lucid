#include "codec.hpp"

#include "lzw.hpp"

#include <lz4.h>
#include <lzma.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <limits>
#include <new>
#include <stdexcept>

namespace lucid::codec {
namespace {

using Error = std::runtime_error;

// also how much is done between two looks at `stop`
constexpr std::size_t kChunk = 1 << 20;

void check_stop(const Job &job) {
    if (job.stop != nullptr && job.stop->load(std::memory_order_relaxed)) throw Error("stopped");
}

[[noreturn]] void too_large(const Job &job) { throw Error("the output is larger than " + std::to_string(job.limit) + " bytes"); }

const std::uint8_t *bytes(std::string_view text) { return reinterpret_cast<const std::uint8_t *>(text.data()); }

// Makes room behind `used` bytes and returns how much there is. Starts small: sizes in untrusted data mean nothing.
std::size_t grow(const Job &job, std::string &out, std::size_t used) {
    if (used < out.size()) return out.size() - used;
    if (used >= job.limit) return 0;
    const std::size_t wanted = std::max({out.size() * 2, job.data.size() * 2, std::size_t{4096}});
    out.resize(std::min(wanted, job.limit));
    return out.size() - used;
}

struct Deflater {
    z_stream stream{};
    bool open = false;
    ~Deflater() {
        if (open) deflateEnd(&stream);
    }
};

struct Inflater {
    z_stream stream{};
    bool open = false;
    ~Inflater() {
        if (open) inflateEnd(&stream);
    }
};

void deflate_all(const Job &job, Result &result) {
    static constexpr std::array strategies{Z_DEFAULT_STRATEGY, Z_FIXED, Z_FILTERED, Z_HUFFMAN_ONLY, Z_RLE};
    if (job.option > 9) throw Error("invalid DEFLATE level");
    if (job.flags >= strategies.size()) throw Error("invalid DEFLATE strategy");

    Deflater deflater;
    z_stream &stream = deflater.stream;
    if (deflateInit2(&stream, static_cast<int>(job.option), Z_DEFLATED, -MAX_WBITS, 8, strategies[job.flags]) != Z_OK) throw std::bad_alloc();
    deflater.open = true;
    if (!job.extra.empty() &&
        deflateSetDictionary(&stream, bytes(job.extra), static_cast<uInt>(job.extra.size())) != Z_OK) {
        throw Error("invalid dictionary");
    }

    std::string &out = result.output;
    std::size_t used = 0;
    out.resize(job.data.size() / 2 + 256);
    int status = Z_OK;
    for (std::size_t position = 0; status != Z_STREAM_END;) {
        check_stop(job);
        const std::size_t size = std::min(kChunk, job.data.size() - position);
        stream.next_in = const_cast<Bytef *>(bytes(job.data)) + position;
        stream.avail_in = static_cast<uInt>(size);
        position += size;
        const int flush = position == job.data.size() ? Z_FINISH : Z_NO_FLUSH;
        do {
            if (used == out.size()) out.resize(out.size() * 2);
            const auto room = static_cast<uInt>(std::min(out.size() - used, kChunk));
            stream.next_out = reinterpret_cast<Bytef *>(out.data()) + used;
            stream.avail_out = room;
            status = deflate(&stream, flush);
            if (status == Z_STREAM_ERROR) throw Error("DEFLATE encoding failed");
            used += room - stream.avail_out;
        } while (status != Z_STREAM_END && (stream.avail_out == 0 || flush == Z_FINISH));
    }
    out.resize(used);
}

void inflate_all(const Job &job, Result &result) {
    Inflater inflater;
    z_stream &stream = inflater.stream;
    if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) throw std::bad_alloc();
    inflater.open = true;
    if (!job.extra.empty() &&
        inflateSetDictionary(&stream, bytes(job.extra), static_cast<uInt>(job.extra.size())) != Z_OK) {
        throw Error("invalid dictionary");
    }

    std::string &out = result.output;
    std::size_t used = 0, position = 0;
    for (;;) {
        check_stop(job);
        std::size_t room = std::min(grow(job, out, used), kChunk);
        // the output can be exactly as large as allowed, only the end of the stream tells
        char spare = 0;
        const bool full = room == 0;
        if (full) room = 1;
        const std::size_t size = std::min(kChunk, job.data.size() - position);
        stream.next_in = const_cast<Bytef *>(bytes(job.data)) + position;
        stream.avail_in = static_cast<uInt>(size);
        stream.next_out = reinterpret_cast<Bytef *>(full ? &spare : out.data() + used);
        stream.avail_out = static_cast<uInt>(room);

        const int status = inflate(&stream, Z_NO_FLUSH);
        const std::size_t written = room - stream.avail_out, read = size - stream.avail_in;
        if (full && written != 0) too_large(job);
        used += written;
        position += read;
        if (status == Z_STREAM_END) break;
        if (status == Z_MEM_ERROR) throw std::bad_alloc();
        if (status == Z_DATA_ERROR || status == Z_NEED_DICT || status == Z_STREAM_ERROR) {
            throw Error(stream.msg != nullptr ? stream.msg : "invalid data");
        }
        if (read == 0 && written == 0) throw Error("truncated stream");
    }
    out.resize(used);
    result.consumed = position;
}

void lz4_encode(const Job &job, Result &result) {
    if (job.data.size() > LZ4_MAX_INPUT_SIZE) throw Error("LZ4 blocks hold up to " + std::to_string(LZ4_MAX_INPUT_SIZE) + " bytes");
    const int size = static_cast<int>(job.data.size());
    result.output.resize(static_cast<std::size_t>(LZ4_compressBound(size)));
    const int written = LZ4_compress_fast(job.data.data(), result.output.data(), size, static_cast<int>(result.output.size()),
                                          static_cast<int>(std::clamp<std::uint32_t>(job.option, 1, 65537)));
    if (written <= 0) throw Error("LZ4 encoding failed");
    result.output.resize(static_cast<std::size_t>(written));
}

// Blocks don't tell their size, but the lengths of all sequences are quick to add up.
std::size_t lz4_size(const Job &job) {
    const std::uint8_t *in = bytes(job.data), *const end = in + job.data.size();
    std::size_t size = 0;
    const auto length = [&](std::size_t value) {
        if (value != 15) return value;
        std::uint8_t part = 255;
        while (part == 255) {
            if (in == end) throw Error("truncated length");
            value += part = *in++;
        }
        return value;
    };
    for (;;) {
        if (in == end) throw Error("block must end with literals");
        const std::uint8_t token = *in++;
        const std::size_t literals = length(token >> 4);
        if (literals > static_cast<std::size_t>(end - in)) throw Error("truncated literals");
        in += literals;
        size += literals;
        if (size > job.limit) too_large(job);
        if (in == end) return size;
        if (end - in < 2) throw Error("truncated match offset");
        in += 2;
        size += length(token & 15) + 4;
        if (size > job.limit) too_large(job);
    }
}

void lz4_decode(const Job &job, Result &result) {
    if (job.data.empty()) return;
    if (job.data.size() > std::numeric_limits<int>::max()) throw Error("LZ4 block is too large");
    const std::size_t size = lz4_size(job);
    if (size > LZ4_MAX_INPUT_SIZE) throw Error("LZ4 block is too large");
    result.output.resize(size);
    const int written = LZ4_decompress_safe(job.data.data(), result.output.data(), static_cast<int>(job.data.size()), static_cast<int>(size));
    if (written < 0 || static_cast<std::size_t>(written) != size) throw Error("invalid match offset");
}

struct Lzma {
    lzma_stream stream = LZMA_STREAM_INIT;
    lzma_options_lzma options{};
    std::array<lzma_filter, 2> filters{{{LZMA_FILTER_LZMA1EXT, nullptr}, {LZMA_VLI_UNKNOWN, nullptr}}};
    Lzma() { filters[0].options = &options; }
    Lzma(const Lzma &) = delete;
    Lzma &operator=(const Lzma &) = delete;
    ~Lzma() { lzma_end(&stream); }

    void open(lzma_ret status) const {
        if (status == LZMA_MEM_ERROR) throw std::bad_alloc();
        if (status != LZMA_OK) throw Error("unsupported LZMA properties");
    }
};

// Of `util.Compress`: properties, size of the dictionary, size of the data, then the stream without an end marker.
constexpr std::size_t kLzmaHeader = 13;

void lzma_encode(const Job &job, Result &result) {
    if (job.option > 9) throw Error("invalid LZMA level");
    if (job.flags < LZMA_DICT_SIZE_MIN || job.flags > 0x30000000) throw Error("invalid LZMA dictionary size");

    Lzma lzma;
    if (lzma_lzma_preset(&lzma.options, job.option)) throw Error("invalid LZMA level");
    // a dictionary larger than the data only costs memory
    std::uint32_t dictionary = static_cast<std::uint32_t>(
        std::min<std::size_t>(job.flags, std::max<std::size_t>(job.data.size(), LZMA_DICT_SIZE_MIN)));
    lzma.options.dict_size = dictionary;
    lzma_set_ext_size(lzma.options, job.data.size());
    lzma.open(lzma_raw_encoder(&lzma.stream, lzma.filters.data()));

    std::string &out = result.output;
    out.resize(kLzmaHeader + job.data.size() / 2 + 256);
    out[0] = static_cast<char>((lzma.options.pb * 5 + lzma.options.lp) * 9 + lzma.options.lc);
    // some decoders only take 2^n and 2^n + 2^( n - 1 )
    --dictionary;
    for (const unsigned shift : {2, 3, 4, 8, 16}) dictionary |= dictionary >> shift;
    ++dictionary;
    for (unsigned i = 0; i < 4; ++i) out[1 + i] = static_cast<char>(dictionary >> (i * 8));
    for (unsigned i = 0; i < 8; ++i) out[5 + i] = static_cast<char>(static_cast<std::uint64_t>(job.data.size()) >> (i * 8));

    lzma_stream &stream = lzma.stream;
    std::size_t used = kLzmaHeader, position = 0;
    for (;;) {
        check_stop(job);
        if (used == out.size()) out.resize(out.size() * 2);
        // small steps: the slowest levels do about a megabyte per second
        const std::size_t size = std::min(kChunk / 16, job.data.size() - position), room = out.size() - used;
        stream.next_in = bytes(job.data) + position;
        stream.avail_in = size;
        stream.next_out = reinterpret_cast<std::uint8_t *>(out.data()) + used;
        stream.avail_out = room;
        const lzma_ret status = lzma_code(&stream, position + size == job.data.size() ? LZMA_FINISH : LZMA_RUN);
        position += size - stream.avail_in;
        used += room - stream.avail_out;
        if (status == LZMA_STREAM_END) break;
        if (status == LZMA_MEM_ERROR) throw std::bad_alloc();
        if (status != LZMA_OK) throw Error("LZMA encoding failed");
    }
    out.resize(used);
}

void lzma_decode(const Job &job, Result &result) {
    if (job.data.size() < kLzmaHeader) throw Error("truncated header");
    const std::uint8_t *in = bytes(job.data);
    std::uint32_t dictionary = 0;
    std::uint64_t size = 0;
    for (unsigned i = 0; i < 4; ++i) dictionary |= static_cast<std::uint32_t>(in[1 + i]) << (i * 8);
    for (unsigned i = 0; i < 8; ++i) size |= static_cast<std::uint64_t>(in[5 + i]) << (i * 8);
    const bool known = size != std::numeric_limits<std::uint64_t>::max();  // else there is an end marker
    if (known && size > job.limit) too_large(job);

    Lzma lzma;
    if (in[0] >= 9 * 5 * 5) throw Error("invalid properties");
    lzma.options.lc = in[0] % 9;
    lzma.options.lp = in[0] / 9 % 5;
    lzma.options.pb = in[0] / 9 / 5;
    // A match never goes back further than the start of the output: the header can't make us allocate more than that.
    lzma.options.dict_size = static_cast<std::uint32_t>(std::max<std::uint64_t>(
        std::min<std::uint64_t>(dictionary, known ? size : job.limit), LZMA_DICT_SIZE_MIN));
    lzma.options.ext_flags = LZMA_LZMA1EXT_ALLOW_EOPM;
    lzma_set_ext_size(lzma.options, size);
    lzma.open(lzma_raw_decoder(&lzma.stream, lzma.filters.data()));

    lzma_stream &stream = lzma.stream;
    std::string &out = result.output;
    std::size_t used = 0;
    stream.next_in = in + kLzmaHeader;
    stream.avail_in = job.data.size() - kLzmaHeader;
    for (;;) {
        check_stop(job);
        std::size_t room = std::min(grow(job, out, used), kChunk);
        std::uint8_t spare = 0;
        const bool full = room == 0;
        if (full) room = 1;
        stream.next_out = full ? &spare : reinterpret_cast<std::uint8_t *>(out.data()) + used;
        stream.avail_out = room;
        const lzma_ret status = lzma_code(&stream, LZMA_FINISH);
        const std::size_t written = room - stream.avail_out;
        if (full && written != 0) too_large(job);
        used += written;
        if (status == LZMA_STREAM_END) break;
        if (status == LZMA_MEM_ERROR) throw std::bad_alloc();
        if (status == LZMA_BUF_ERROR) throw Error("truncated stream");
        if (status != LZMA_OK) throw Error("invalid data");
    }
    if (known && used != size) throw Error("truncated stream");
    out.resize(used);
    result.consumed = job.data.size() - stream.avail_in;
}

}  // namespace

std::optional<Operation> find_operation(std::string_view name) {
    static constexpr std::array<std::string_view, 8> names{"deflate",     "inflate",     "lz4_encode", "lz4_decode",
                                                           "lzma_encode", "lzma_decode", "lzw_encode", "lzw_decode"};
    const auto found = std::find(names.begin(), names.end(), name);
    if (found == names.end()) return std::nullopt;
    return static_cast<Operation>(found - names.begin());
}

Result process(const Job &job) noexcept {
    Result result;
    try {
        switch (job.operation) {
        case Operation::Deflate: deflate_all(job, result); break;
        case Operation::Inflate: inflate_all(job, result); break;
        case Operation::Lz4Encode: lz4_encode(job, result); break;
        case Operation::Lz4Decode: lz4_decode(job, result); break;
        case Operation::LzmaEncode: lzma_encode(job, result); break;
        case Operation::LzmaDecode: lzma_decode(job, result); break;
        case Operation::LzwEncode: result.output = lzw_encode(job); break;
        case Operation::LzwDecode: result.output = lzw_decode(job); break;
        }
        return result;
    } catch (const std::bad_alloc &) {
        result.error = "out of memory";  // fits into the string itself
    } catch (const std::exception &fault) {
        try {
            result.error = fault.what();
        } catch (...) {
            result.error = "failed";
        }
    }
    result.output = {};
    return result;
}

}  // namespace lucid::codec
