#include "image.hpp"

#include "image_formats.hpp"

#include <algorithm>
#include <exception>

namespace lucid::image {

std::uint32_t read_u32(const std::uint8_t *from) {
    return static_cast<std::uint32_t>(from[0]) | static_cast<std::uint32_t>(from[1]) << 8 | static_cast<std::uint32_t>(from[2]) << 16 |
           static_cast<std::uint32_t>(from[3]) << 24;
}

void write_u32(std::uint8_t *to, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) to[i] = static_cast<std::uint8_t>(value >> (8 * i));
}

bool Context::check_size(std::uint64_t width, std::uint64_t height, std::uint64_t frames) {
    constexpr std::uint64_t kMaxSide = 16384;
    if (width == 0 || height == 0) return fail("image has no pixels");
    // with the 4 bytes of a delay. No overflow: sides are small when it is calculated
    if (width > kMaxSide || height > kMaxSide || frames > job.limit || (width * height * 4 + 4) * frames + 20 > std::uint64_t{job.limit} + 1024) {
        return fail("image too large: " + std::to_string(width) + "x" + std::to_string(height) + ", " + std::to_string(frames) + " frame(s)");
    }
    return true;
}

void Image::create(std::uint32_t new_width, std::uint32_t new_height, std::uint32_t new_count) {
    width = new_width;
    height = new_height;
    count = new_count;
    own_.assign(offset(count), '\0');
}

bool Image::view(Context &context, std::string_view container) {
    if (container.size() < kHead) return context.fail("truncated frames container");
    view_ = container;
    width = read_u32(bytes() + 4);
    height = read_u32(bytes() + 8);
    count = read_u32(bytes() + 12);
    loops = read_u32(bytes() + 16);
    if (!context.check_size(width, height, count)) return false;
    if (count == 0) return context.fail("frames container has no frames");
    if (container.size() < offset(count)) return context.fail("truncated frames container");
    return true;
}

void Image::set_delay(std::uint32_t frame, std::uint32_t ms) { write_u32(write(frame) - 4, ms); }

std::uint32_t Image::delay(std::uint32_t frame) const { return delay_override ? *delay_override : read_u32(pixels(frame) - 4); }

std::string Image::take() {
    if (own_.empty()) own_.assign(view_.substr(0, offset(count)));
    auto *head = reinterpret_cast<std::uint8_t *>(own_.data());
    kMagic.copy(own_.data(), 4);
    write_u32(head + 4, width);
    write_u32(head + 8, height);
    write_u32(head + 12, count);
    write_u32(head + 16, loops);
    if (delay_override) {
        for (std::uint32_t i = 0; i < count; ++i) set_delay(i, *delay_override);
    }
    return std::move(own_);
}

namespace {

struct Options {
    std::string format{};
    int quality = 90;
    std::optional<std::uint32_t> delay{};
    bool clamp = false, point_sample = false;
    VtfOptions vtf{};
};

// Only what the options need: one object of names to strings, numbers, booleans, null and lists of strings.
class Json {
public:
    Json(Context &context, std::string_view text) : context_(context), text_(text) {}

    bool read(Options &options) {
        if (!take('{')) return wrong("an object is expected");
        if (!take('}')) {
            do {
                std::string name;
                if (!string(name) || !take(':')) return wrong("a name is expected");
                if (!field(name, options)) return false;
            } while (take(','));
            if (!take('}')) return wrong("the object does not end");
        }
        space();
        if (at_ != text_.size()) return wrong("something follows the object");
        if (options.format.empty()) return wrong("missing `format`");
        return true;
    }

private:
    bool wrong(const std::string &message) { return !context_.error.empty() ? false : context_.fail("invalid options: " + message); }

    void space() {
        while (at_ < text_.size() && (text_[at_] == ' ' || text_[at_] == '\t' || text_[at_] == '\n' || text_[at_] == '\r')) ++at_;
    }
    bool take(char wanted) {
        space();
        if (at_ >= text_.size() || text_[at_] != wanted) return false;
        ++at_;
        return true;
    }
    bool take(std::string_view word) {
        space();
        if (text_.substr(at_, word.size()) != word) return false;
        at_ += word.size();
        return true;
    }

    bool string(std::string &out) {
        if (!take('"')) return false;
        while (at_ < text_.size()) {
            char c = text_[at_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (at_ >= text_.size()) return false;
                c = text_[at_++];
                // nothing that is known here needs more than this
                if (c == 'u') {
                    if (text_.size() - at_ < 4) return false;
                    at_ += 4;
                    c = '?';
                } else if (c != '"' && c != '\\' && c != '/') {
                    c = ' ';
                }
            }
            out += c;
        }
        return false;
    }

    bool number(double &out) {
        space();
        const std::size_t start = at_;
        const bool negative = at_ < text_.size() && text_[at_] == '-';
        if (negative) ++at_;
        double value = 0;
        int shift = 0;
        std::size_t digits = 0;
        const auto read_digits = [&](bool fraction) {
            for (; at_ < text_.size() && text_[at_] >= '0' && text_[at_] <= '9'; ++at_, ++digits) {
                value = value * 10 + (text_[at_] - '0');
                if (fraction) --shift;
            }
        };
        read_digits(false);
        if (at_ < text_.size() && text_[at_] == '.') {
            ++at_;
            read_digits(true);
        }
        if (digits == 0 || digits > 300) {
            at_ = start;
            return false;
        }
        if (at_ < text_.size() && (text_[at_] == 'e' || text_[at_] == 'E')) {
            ++at_;
            const bool down = at_ < text_.size() && text_[at_] == '-';
            if (down || (at_ < text_.size() && text_[at_] == '+')) ++at_;
            int exponent = 0;
            for (; at_ < text_.size() && text_[at_] >= '0' && text_[at_] <= '9'; ++at_) exponent = std::min(exponent * 10 + (text_[at_] - '0'), 1000);
            shift += down ? -exponent : exponent;
        }
        for (; shift > 0 && value != 0 && value < 1e300; --shift) value *= 10;
        for (; shift < 0 && value != 0; ++shift) value /= 10;
        out = negative ? -value : value;
        return true;
    }

    bool integer(const std::string &name, double limit, double &out) {
        if (!number(out)) return wrong("`" + name + "` must be a number");
        if (!(out >= 0 && out <= limit) || out != static_cast<double>(static_cast<std::uint32_t>(out))) return wrong("`" + name + "` is out of range");
        return true;
    }

    bool boolean(const std::string &name, bool &out) {
        if (take("true")) out = true;
        else if (take("false")) out = false;
        else return wrong("`" + name + "` must be a boolean");
        return true;
    }

    bool field(const std::string &name, Options &options) {
        if (take("null")) return true;
        double value = 0;
        if (name == "format") {
            options.format.clear();
            return string(options.format) || wrong("`format` must be a string");
        }
        if (name == "pixel_format") {
            options.vtf.pixel_format.clear();
            return string(options.vtf.pixel_format) || wrong("`pixel_format` must be a string");
        }
        if (name == "quality") {
            if (!integer(name, 255, value)) return false;
            options.quality = std::clamp(static_cast<int>(value), 1, 100);
            return true;
        }
        if (name == "delay") {
            if (!integer(name, 4294967295.0, value)) return false;
            options.delay = static_cast<std::uint32_t>(value);
            return true;
        }
        if (name == "mipmaps") return boolean(name, options.vtf.mipmaps);
        if (name == "clamp") return boolean(name, options.clamp);
        if (name == "point_sample") return boolean(name, options.point_sample);
        if (name == "flags") return flags(options.vtf.flags);
        return skip(0) || wrong("bad value of `" + name + "`");
    }

    bool flags(std::uint32_t &out) {
        double value = 0;
        // Lua has no lists: an empty table is an object
        if (take('{')) return take('}') || wrong("`flags` must be a number or a list of names");
        if (!take('[')) {
            if (!integer("flags", 4294967295.0, value)) return false;
            out = static_cast<std::uint32_t>(value);
            return true;
        }
        if (take(']')) return true;
        do {
            std::string name;
            if (!string(name)) return wrong("`flags` must be a number or a list of names");
            if (!add_vtf_flag(name, out)) return context_.fail("unknown VTF flag '" + name + "'");
        } while (take(','));
        return take(']') || wrong("the list of `flags` does not end");
    }

    // a value of an unknown name
    bool skip(int depth) {
        double value = 0;
        std::string text;
        if (depth > 16) return false;
        if (take("true") || take("false") || take("null") || number(value)) return true;
        const bool object = take('{');
        if (!object && !take('[')) return string(text);
        const char end = object ? '}' : ']';
        if (take(end)) return true;
        do {
            if (object && (!string(text) || !take(':'))) return false;
            if (!skip(depth + 1)) return false;
        } while (take(','));
        return take(end);
    }

    Context &context_;
    std::string_view text_;
    std::size_t at_ = 0;
};

bool decode(Context &context, std::string_view data, Image &image) {
    using namespace std::string_view_literals;
    if (data.starts_with(Image::kMagic)) return image.view(context, data);
    if (data.starts_with("\x89PNG\r\n\x1a\n"sv) || data.starts_with("GIF8"sv) || data.starts_with("\xff\xd8\xff"sv)) return decode_wuffs(context, data, image);
    if (data.starts_with("VTF\0"sv)) return decode_vtf(context, data, image);
    if (data.size() >= 12 && data.starts_with("RIFF"sv) && data.substr(8, 4) == "WEBP"sv) return decode_webp(context, data, image);
    return context.fail("unknown image format");
}

bool run(Context &context, std::string &out) {
    Options options;
    if (!Json(context, context.job.options).read(options)) return false;
    // before the work of decoding
    const std::string &format = options.format;
    const bool jpeg = format == "jpeg" || format == "jpg";
    if (format != "frames" && format != "png" && format != "gif" && format != "webp" && format != "vtf" && !jpeg) {
        return context.fail("unsupported target format '" + format + "'");
    }
    if (options.clamp) options.vtf.flags |= 0x4 | 0x8;
    if (options.point_sample) options.vtf.flags |= 0x1;

    Image image;
    if (!decode(context, context.job.data, image)) return false;
    image.delay_override = options.delay;
    if (context.stopped()) return false;
    if (format == "png") return encode_png(context, image, out);
    if (format == "gif") return encode_gif(context, image, out);
    if (format == "webp") return encode_webp(context, image, out);
    if (format == "vtf") return encode_vtf(context, image, options.vtf, out);
    if (jpeg) return encode_jpeg(context, image, options.quality, out);
    out = image.take();
    return true;
}

}  // namespace

Result convert(const Job &job) noexcept {
    Context context{job};
    Result result;
#ifdef __cpp_exceptions
    try {
        if (run(context, result.output)) return result;
    } catch (const std::exception &) {
        context.error = {};
    }
#else
    if (run(context, result.output)) return result;
#endif
    result.output = {};
    // fits into the string itself: there may be no memory left
    result.error = context.error.empty() ? std::string("out of memory") : std::move(context.error);
    return result;
}

}  // namespace lucid::image
