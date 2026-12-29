#include "lzw.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <vector>

namespace lucid::codec {
namespace {

constexpr std::size_t kStopInterval = 1 << 20;
constexpr std::uint32_t kNone = 0xFFFFFFFF;

struct Format {
    std::uint32_t literals = 0, first = 0;
    std::uint32_t clear = kNone, end = kNone;
    unsigned width = 0, max_width = 0, early = 0, symbol_bits = 8;
    bool reset = false, msb = false, padded = false;
    unsigned char pad = 0;
    std::string_view alphabet;

    bool parse(std::string_view extra, Result &result) {
        if (extra.size() < 4) return fail(result, "missing LZW options");
        const auto at = [&](std::size_t i) { return static_cast<unsigned char>(extra[i]); };
        const unsigned literal_bits = at(0), flags = at(2);
        max_width = at(1);
        pad = at(3);
        alphabet = extra.substr(4);
        if (literal_bits < 1 || literal_bits > 8 || max_width < 2 || max_width > 16) return fail(result, "invalid LZW code width");
        if (!alphabet.empty()) {
            if (alphabet.size() < 2 || alphabet.size() > 256 || !std::has_single_bit(alphabet.size())) return fail(result, "invalid LZW alphabet");
            symbol_bits = static_cast<unsigned>(std::countr_zero(alphabet.size()));
        }

        literals = first = 1u << literal_bits;
        if (flags & 1) clear = first++;
        if (flags & 2) end = first++;
        early = (flags & 4) != 0;
        reset = (flags & 8) != 0;
        msb = (flags & 16) != 0;
        padded = (flags & 32) != 0;
        width = std::max(static_cast<unsigned>(std::bit_width(first + early)), literal_bits + 1);
        if (width > max_width) return fail(result, "invalid maximum LZW width");
        return true;
    }
};

class Writer {
public:
    explicit Writer(const Format &format) : format_(format), mask_((1u << format.symbol_bits) - 1) {}

    void put(std::uint32_t code, unsigned width) {
        if (format_.msb) buffer_ = (buffer_ << width) | code;
        else buffer_ |= code << bits_;
        bits_ += width;
        while (bits_ >= format_.symbol_bits) {
            bits_ -= format_.symbol_bits;
            std::uint32_t symbol = buffer_;
            if (format_.msb) symbol >>= bits_;
            else buffer_ >>= format_.symbol_bits;
            symbol &= mask_;
            out.push_back(format_.alphabet.empty() ? static_cast<char>(symbol) : format_.alphabet[symbol]);
        }
    }

    void finish() {
        if (bits_ != 0) put(0, format_.symbol_bits - bits_);
        if (format_.padded) {
            while (out.size() * format_.symbol_bits % 8 != 0) out.push_back(static_cast<char>(format_.pad));
        }
    }

    std::string out;

private:
    const Format &format_;
    const std::uint32_t mask_;
    std::uint32_t buffer_ = 0;  // at most 7 old bits and a code of 16
    unsigned bits_ = 0;
};

// ( prefix, byte ) -> code. Cleared often by formats that reset, so entries carry the round they belong to.
class Dictionary {
public:
    Dictionary() : slots_(kSize) {}

    // The slot of the pair or the empty one where it belongs.
    std::uint64_t &at(std::uint32_t prefix, unsigned char byte) {
        const std::uint64_t key = tag(prefix, byte);
        for (std::size_t i = static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> (64 - kBits));; i = (i + 1) & (kSize - 1)) {
            std::uint64_t &slot = slots_[i];
            if ((slot >> 16) == key || (slot >> 40) != round_) return slot;
        }
    }
    bool holds(std::uint64_t slot) const { return (slot >> 40) == round_; }
    void set(std::uint64_t &slot, std::uint32_t prefix, unsigned char byte, std::uint32_t code) { slot = tag(prefix, byte) << 16 | code; }

    void clear() {
        if (++round_ == 1u << 24) {
            std::fill(slots_.begin(), slots_.end(), 0);
            round_ = 1;
        }
    }

private:
    static constexpr unsigned kBits = 17;  // twice as many slots as codes
    static constexpr std::size_t kSize = std::size_t{1} << kBits;

    // 24 bits round, 16 bits prefix, 8 bits byte
    std::uint64_t tag(std::uint32_t prefix, unsigned char byte) const { return round_ << 24 | prefix << 8 | byte; }

    std::vector<std::uint64_t> slots_;
    std::uint64_t round_ = 1;
};

}  // namespace

bool lzw_encode(const Job &job, Result &result) {
    Format format;
    if (!format.parse(job.extra, result)) return false;
    Writer writer(format);
    writer.out.reserve(job.data.size() / 2 + 16);

    Dictionary dictionary;
    unsigned width = format.width;
    std::uint32_t next = format.first;
    const std::uint32_t limit = (1u << format.max_width) - (format.reset && format.clear != kNone ? 1 : 0);
    bool pending_reset = false;
    if (format.clear != kNone) writer.put(format.clear, width);

    std::uint32_t prefix = kNone;
    for (std::size_t i = 0; i < job.data.size(); ++i) {
        if (i % kStopInterval == 0 && stopped(job, result)) return false;
        const auto byte = static_cast<unsigned char>(job.data[i]);
        if (byte >= format.literals) return fail(result, "byte does not fit into options.literal_bits");
        if (prefix != kNone) {
            std::uint64_t &slot = dictionary.at(prefix, byte);
            if (dictionary.holds(slot)) {
                prefix = static_cast<std::uint32_t>(slot & 0xFFFF);
                continue;
            }
            writer.put(prefix, width);
            if (pending_reset) {
                width = format.width;
                pending_reset = false;
            }
            if (next < limit) {
                dictionary.set(slot, prefix, byte, next);
                ++next;
                if (width < format.max_width && next - 1 + format.early >= 1u << width) ++width;
                if (next == limit && format.reset) {
                    dictionary.clear();
                    next = format.first;
                    if (format.clear != kNone) {
                        writer.put(format.clear, width);
                        width = format.width;
                    } else {
                        pending_reset = true;
                    }
                }
            }
        }
        prefix = byte;
    }

    if (prefix != kNone) {
        writer.put(prefix, width);
        if (pending_reset) width = format.width;
        if (width < format.max_width && next + format.early >= 1u << width) ++width;
    }
    if (format.end != kNone) writer.put(format.end, width);
    writer.finish();
    result.output = std::move(writer.out);
    return true;
}

bool lzw_decode(const Job &job, Result &result) {
    Format format;
    if (!format.parse(job.extra, result)) return false;
    std::string_view input = job.data;
    if (format.padded) {
        while (!input.empty() && static_cast<unsigned char>(input.back()) == format.pad) input.remove_suffix(1);
    }

    std::array<std::int16_t, 256> values;
    values.fill(format.alphabet.empty() ? 0 : -1);
    for (std::size_t i = 0; i < format.alphabet.size(); ++i) values[static_cast<unsigned char>(format.alphabet[i])] = static_cast<std::int16_t>(i);

    // every entry is a part of the output
    struct Entry {
        std::size_t offset;
        std::size_t length;
    };
    std::vector<Entry> entries;
    entries.reserve(std::size_t{1} << format.max_width);
    Entry previous{0, 0};  // no length: none

    std::string &out = result.output;
    std::size_t used = 0, room = 0;  // out is larger than what is written
    const auto done = [&] {
        out.resize(used);
        return true;
    };
    const std::uint32_t limit = 1u << format.max_width;
    unsigned width = format.width, bits = 0;
    std::uint32_t buffer = 0;
    std::size_t position = 0, stop_at = 0;

    for (;;) {
        if (position >= stop_at) {
            if (stopped(job, result)) return false;
            stop_at = position + kStopInterval;
        }
        while (bits < width) {
            if (position == input.size()) return done();  // the rest is padding
            std::uint32_t symbol = static_cast<unsigned char>(input[position++]);
            if (!format.alphabet.empty()) {
                if (values[symbol] < 0) return fail(result, "invalid character at position " + std::to_string(position));
                symbol = static_cast<std::uint32_t>(values[symbol]);
            }
            if (format.msb) buffer = (buffer << format.symbol_bits) | symbol;
            else buffer |= symbol << bits;
            bits += format.symbol_bits;
        }
        bits -= width;
        const std::uint32_t code = (format.msb ? buffer >> bits : buffer) & ((1u << width) - 1);
        if (!format.msb) buffer >>= width;

        if (code == format.end) return done();
        if (code == format.clear) {
            entries.clear();
            previous.length = 0;
            width = format.width;
            continue;
        }

        const std::uint32_t next = format.first + static_cast<std::uint32_t>(entries.size());
        const std::size_t start = used;
        Entry entry{start, 1};
        if (code >= format.literals) {
            if (code >= format.first && code < next) entry = entries[code - format.first];
            else if (code == next && next < limit && previous.length != 0) entry = {previous.offset, previous.length + 1};
            else return fail(result, "unknown code " + std::to_string(code));
        }
        if (entry.length > job.limit - start) return too_large(job, result);
        if (start + entry.length > room) {
            room = std::min(std::max({room * 2, start + entry.length, std::size_t{4096}}), job.limit);
            out.resize(room);
        }
        char *const to = out.data() + start;
        if (code < format.literals) {
            *to = static_cast<char>(code);
        } else {
            // an entry that is defined by this very code overlaps what it writes, so byte by byte
            const char *const from = out.data() + entry.offset;
            for (std::size_t i = 0; i < entry.length; ++i) to[i] = from[i];
        }
        used += entry.length;

        if (previous.length != 0 && next < limit) {
            entries.push_back({previous.offset, previous.length + 1});
            if (next + 1 == limit && format.reset && format.clear == kNone) {
                entries.clear();
                width = format.width;
            } else if (width < format.max_width && next + 1 + format.early >= 1u << width) {
                ++width;
            }
        }
        previous = {start, entry.length};
    }
}

}  // namespace lucid::codec
