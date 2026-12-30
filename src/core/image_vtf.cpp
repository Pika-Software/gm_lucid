// Valve Texture Format 7.0 - 7.5: the largest mipmap of every frame, of cubemaps and volumes the first face and slice.
#include "image_formats.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <iterator>

namespace lucid::image {

namespace {

constexpr std::uint32_t kNoFormat = 0xFFFFFFFF;
constexpr std::uint32_t kNoMip = 0x100, kNoLod = 0x200, kEnvMap = 0x4000;

enum class Layout : std::uint8_t { Bytes, Packed, Dxt1, Dxt3, Dxt5 };

// IMAGE_FORMAT_*, see imageformat.h of the SDK. The ones that can be written have `write`.
struct Format {
    std::uint32_t id;
    std::string_view name;
    Layout layout;
    std::uint8_t size;                  // bytes of a pixel, or of a block
    std::array<std::int8_t, 4> source;  // Bytes: where R, G, B and A are, -1 is opaque. Packed: their lowest bits
    std::array<std::uint8_t, 4> bits;   // Packed: how many they are, no alpha is opaque
    bool write;
};

constexpr Format kFormats[] = {
    {0, "RGBA8888", Layout::Bytes, 4, {0, 1, 2, 3}, {}, true},
    {1, "ABGR8888", Layout::Bytes, 4, {3, 2, 1, 0}, {}, true},
    {2, "RGB888", Layout::Bytes, 3, {0, 1, 2, -1}, {}, true},
    {3, "BGR888", Layout::Bytes, 3, {2, 1, 0, -1}, {}, true},
    {4, "RGB565", Layout::Packed, 2, {0, 5, 11, 0}, {5, 6, 5, 0}, false},
    {5, "I8", Layout::Bytes, 1, {0, 0, 0, -1}, {}, false},
    {6, "IA88", Layout::Bytes, 2, {0, 0, 0, 1}, {}, false},
    {11, "ARGB8888", Layout::Bytes, 4, {1, 2, 3, 0}, {}, true},
    {12, "BGRA8888", Layout::Bytes, 4, {2, 1, 0, 3}, {}, true},
    {13, "DXT1", Layout::Dxt1, 8, {}, {}, true},
    {14, "DXT3", Layout::Dxt3, 16, {}, {}, false},
    {15, "DXT5", Layout::Dxt5, 16, {}, {}, true},
    {16, "BGRX8888", Layout::Bytes, 4, {2, 1, 0, -1}, {}, true},
    {17, "BGR565", Layout::Packed, 2, {11, 5, 0, 0}, {5, 6, 5, 0}, false},
    {18, "BGRX5551", Layout::Packed, 2, {10, 5, 0, 0}, {5, 5, 5, 0}, false},
    {19, "BGRA4444", Layout::Packed, 2, {8, 4, 0, 12}, {4, 4, 4, 4}, false},
    {20, "DXT1_ONEBITALPHA", Layout::Dxt1, 8, {}, {}, false},
    {21, "BGRA5551", Layout::Packed, 2, {10, 5, 0, 15}, {5, 5, 5, 1}, false},
};

const Format *find_format(std::uint32_t id) {
    const auto *found = std::find_if(std::begin(kFormats), std::end(kFormats), [&](const Format &format) { return format.id == id; });
    return found == std::end(kFormats) ? nullptr : found;
}

bool is_block(const Format &format) { return format.layout >= Layout::Dxt1; }

std::uint64_t image_size(const Format &format, std::uint64_t width, std::uint64_t height) {
    return is_block(format) ? (width + 3) / 4 * ((height + 3) / 4) * format.size : width * height * format.size;
}

std::uint32_t mip_side(std::uint32_t side, unsigned level) { return std::max(side >> level, 1u); }

std::string upper(std::string_view text) {
    std::string out(text);
    for (char &c : out) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 32);
    }
    return out;
}

std::uint32_t read_u16(const std::uint8_t *from) { return static_cast<std::uint32_t>(from[0] | from[1] << 8); }

void decode_block(const std::uint8_t *in, Layout layout, std::uint8_t (&out)[16][4]) {
    std::uint8_t alpha[16];
    std::fill(std::begin(alpha), std::end(alpha), std::uint8_t{255});
    if (layout == Layout::Dxt3) {
        for (int i = 0; i < 16; ++i) alpha[i] = static_cast<std::uint8_t>((in[i / 2] >> (i % 2 * 4) & 15) * 17);
        in += 8;
    } else if (layout == Layout::Dxt5) {
        const int a0 = in[0], a1 = in[1];
        std::uint8_t palette[8] = {in[0], in[1], 0, 0, 0, 0, 0, 255};
        if (a0 > a1) {
            for (int i = 1; i < 7; ++i) palette[i + 1] = static_cast<std::uint8_t>(((7 - i) * a0 + i * a1) / 7);
        } else {
            for (int i = 1; i < 5; ++i) palette[i + 1] = static_cast<std::uint8_t>(((5 - i) * a0 + i * a1) / 5);
        }
        std::uint64_t indices = 0;
        for (int i = 0; i < 6; ++i) indices |= std::uint64_t{in[2 + i]} << (8 * i);
        for (int i = 0; i < 16; ++i) alpha[i] = palette[indices >> (3 * i) & 7];
        in += 8;
    }
    const std::uint32_t c0 = read_u16(in), c1 = read_u16(in + 2), indices = read_u32(in + 4);
    std::uint8_t palette[4][4] = {};
    const auto expand = [](std::uint32_t color, std::uint8_t *to) {
        const std::uint32_t r = color >> 11, g = color >> 5 & 63, b = color & 31;
        to[0] = static_cast<std::uint8_t>(r << 3 | r >> 2);
        to[1] = static_cast<std::uint8_t>(g << 2 | g >> 4);
        to[2] = static_cast<std::uint8_t>(b << 3 | b >> 2);
        to[3] = 255;
    };
    expand(c0, palette[0]);
    expand(c1, palette[1]);
    // only DXT1 has the mode with 3 colors and transparent black
    const bool four = layout != Layout::Dxt1 || c0 > c1;
    for (int i = 0; i < 3; ++i) {
        const int a = palette[0][i], b = palette[1][i];
        palette[2][i] = static_cast<std::uint8_t>(four ? (2 * a + b) / 3 : (a + b) / 2);
        if (four) palette[3][i] = static_cast<std::uint8_t>((a + 2 * b) / 3);
    }
    palette[2][3] = 255;
    palette[3][3] = four ? 255 : 0;
    for (int i = 0; i < 16; ++i) {
        std::memcpy(out[i], palette[indices >> (2 * i) & 3], 4);
        if (layout != Layout::Dxt1) out[i][3] = alpha[i];
    }
}

void to_rgba(const Format &format, const std::uint8_t *in, std::uint32_t width, std::uint32_t height, std::uint8_t *out) {
    const std::size_t count = std::size_t{width} * height;
    if (is_block(format)) {
        std::uint8_t block[16][4];
        for (std::uint32_t top = 0; top < height; top += 4) {
            for (std::uint32_t left = 0; left < width; left += 4, in += format.size) {
                decode_block(in, format.layout, block);
                const std::size_t row = std::size_t{std::min(4u, width - left)} * 4;
                for (std::uint32_t y = 0; y < 4 && top + y < height; ++y) std::memcpy(out + (std::size_t{top + y} * width + left) * 4, block[y * 4], row);
            }
        }
    } else if (format.layout == Layout::Packed) {
        for (std::size_t i = 0; i < count; ++i, in += 2) {
            const std::uint32_t pixel = read_u16(in);
            for (std::size_t c = 0; c < 4; ++c) {
                const std::uint32_t max = (1u << format.bits[c]) - 1;
                out[i * 4 + c] = max == 0 ? 255 : static_cast<std::uint8_t>(((pixel >> format.source[c] & max) * 255 + max / 2) / max);
            }
        }
    } else if (format.id == 0) {
        std::memcpy(out, in, count * 4);
    } else {
        for (std::size_t i = 0; i < count; ++i, in += format.size, out += 4) {
            for (std::size_t c = 0; c < 4; ++c) out[c] = format.source[c] < 0 ? 255 : in[format.source[c]];
        }
    }
}

void from_rgba(const Format &format, const std::uint8_t *in, std::uint32_t width, std::uint32_t height, std::uint8_t *out) {
    if (is_block(format)) return compress_blocks(in, width, height, format.layout == Layout::Dxt5, out);
    const std::size_t count = std::size_t{width} * height;
    if (format.id == 0) {
        std::memcpy(out, in, count * 4);
        return;
    }
    for (std::size_t i = 0; i < count; ++i, in += 4, out += format.size) {
        for (std::size_t c = 0; c < 4; ++c) {
            if (format.source[c] >= 0) out[format.source[c]] = in[c];
        }
    }
}

// Halves each side ( not below 1 ) with a 2x2 box, odd sides lose their last pixels like in the engine.
void downsample(const std::uint8_t *in, std::uint32_t width, std::uint32_t height, std::uint8_t *out) {
    const std::uint32_t new_width = std::max(width / 2, 1u), new_height = std::max(height / 2, 1u);
    for (std::uint32_t y = 0; y < new_height; ++y) {
        const std::uint8_t *top = in + std::size_t{y * 2} * width * 4;
        const std::uint8_t *bottom = in + std::size_t{std::min(y * 2 + 1, height - 1)} * width * 4;
        const std::size_t next = width > 1 ? 4 : 0;
        for (std::uint32_t x = 0; x < new_width; ++x, top += 8, bottom += 8) {
            for (std::size_t c = 0; c < 4; ++c) *out++ = static_cast<std::uint8_t>((top[c] + top[next + c] + bottom[c] + bottom[next + c] + 2) / 4);
        }
    }
}

struct Flag {
    std::string_view name;
    std::uint32_t bit;
};

// TEXTUREFLAGS_* of public/vtf/vtf.h, the ones the engine of the game reads.
constexpr Flag kFlags[] = {
    {"POINTSAMPLE", 0x1}, {"TRILINEAR", 0x2}, {"CLAMPS", 0x4}, {"CLAMPT", 0x8}, {"ANISOTROPIC", 0x10}, {"HINT_DXT5", 0x20}, {"SRGB", 0x40}, {"NORMAL", 0x80},
    {"NOMIP", kNoMip}, {"NOLOD", kNoLod}, {"ALL_MIPS", 0x400}, {"PROCEDURAL", 0x800}, {"ONEBITALPHA", 0x1000}, {"EIGHTBITALPHA", 0x2000}, {"ENVMAP", kEnvMap},
    {"RENDERTARGET", 0x8000}, {"DEPTHRENDERTARGET", 0x10000}, {"NODEBUGOVERRIDE", 0x20000}, {"SINGLECOPY", 0x40000}, {"STAGING_MEMORY", 0x80000},
    {"IMMEDIATE_CLEANUP", 0x100000}, {"IGNORE_PICMIP", 0x200000}, {"NODEPTHBUFFER", 0x800000}, {"CLAMPU", 0x2000000}, {"VERTEXTEXTURE", 0x4000000},
    {"SSBUMP", 0x8000000}, {"BORDER", 0x20000000},
};

}  // namespace

bool add_vtf_flag(std::string_view name, std::uint32_t &flags) {
    constexpr std::string_view kPrefix = "TEXTUREFLAGS_";
    const std::string text = upper(name);
    std::string_view wanted = text;
    if (wanted.starts_with(kPrefix)) wanted.remove_prefix(kPrefix.size());
    for (const Flag &flag : kFlags) {
        if (flag.name != wanted) continue;
        flags |= flag.bit;
        return true;
    }
    return false;
}

bool decode_vtf(Context &context, std::string_view data, Image &image) {
    const auto *in = reinterpret_cast<const std::uint8_t *>(data.data());
    if (data.size() < 63) return context.fail("vtf: truncated file");
    const std::uint32_t major = read_u32(in + 4), minor = read_u32(in + 8);
    if (major != 7 || minor > 5) return context.fail("vtf: unsupported version " + std::to_string(major) + "." + std::to_string(minor));
    if (data.size() < (minor >= 3 ? 80u : minor >= 2 ? 65u : 63u)) return context.fail("vtf: truncated file");
    const std::uint32_t width = read_u16(in + 16), height = read_u16(in + 18), flags = read_u32(in + 20);
    const std::uint32_t frames = std::max(read_u16(in + 24), 1u), first_frame = read_u16(in + 26);
    const Format *format = find_format(read_u32(in + 52));
    if (format == nullptr) return context.fail("vtf: unsupported image format " + std::to_string(read_u32(in + 52)));
    const unsigned mips = std::max<unsigned>(in[56], 1);
    const std::uint32_t small_format = read_u32(in + 57);
    const std::uint32_t depth = minor >= 2 ? std::max(read_u16(in + 63), 1u) : 1;
    // the 7th one is a sphere map
    const std::uint32_t faces = (flags & kEnvMap) == 0 ? 1 : minor == 5 || first_frame == 0xFFFF ? 6 : 7;
    if (!context.check_size(width, height, frames)) return false;
    if (mips > 15) return context.fail("vtf: too many mipmaps");

    std::uint64_t base = 0;
    if (minor >= 3) {
        // the sizes of what is before the image are not needed, its place is in the list of resources
        const std::uint64_t count = std::min<std::uint64_t>(read_u32(in + 68), (data.size() - 80) / 8);
        for (std::uint64_t i = 0; i < count && base == 0; ++i) {
            const std::uint8_t *entry = in + 80 + i * 8;
            if (entry[0] == 0x30 && entry[1] == 0 && entry[2] == 0) base = read_u32(entry + 4);
        }
        if (base == 0) return context.fail("vtf: no high resolution image resource");
    } else {
        base = read_u32(in + 12);
        if (small_format != kNoFormat) {
            const Format *small = find_format(small_format);
            if (small == nullptr) return context.fail("vtf: unsupported format of the thumbnail");
            base += image_size(*small, in[61], in[62]);
        }
    }

    // the smallest mipmap is the first one
    const auto mip_size = [&](unsigned level) {
        return image_size(*format, mip_side(width, level), mip_side(height, level)) * mip_side(depth, level) * faces;
    };
    for (unsigned level = 1; level < mips; ++level) base += mip_size(level) * frames;
    const std::uint64_t step = mip_size(0), size = image_size(*format, width, height);
    if (base > data.size() || step * (frames - 1) + size > data.size() - base) return context.fail("vtf: truncated file");

    image.create(width, height, frames);
    for (std::uint32_t i = 0; i < frames; ++i) {
        if (context.stopped()) return false;
        to_rgba(*format, in + base + i * step, width, height, image.write(i));
    }
    return true;
}

bool encode_vtf(Context &context, const Image &image, const VtfOptions &options, std::string &out) {
    constexpr std::size_t kHead = 80;
    const std::string name = upper(options.pixel_format);
    const auto *format = std::find_if(std::begin(kFormats), std::end(kFormats), [&](const Format &one) { return one.write && one.name == name; });
    if (format == std::end(kFormats)) return context.fail("vtf: unsupported pixel format '" + options.pixel_format + "'");
    if (image.count > 0xFFFF) return context.fail("vtf: too many frames");
    const std::uint32_t width = image.width, height = image.height;
    const unsigned mips = options.mipmaps ? static_cast<unsigned>(std::bit_width(std::max(width, height))) : 1;

    // where the frames of a mipmap start, the smallest one is the first
    std::array<std::uint64_t, 16> start{};
    std::uint64_t total = kHead;
    for (unsigned level = mips; level-- > 0;) {
        start[level] = total;
        total += image_size(*format, mip_side(width, level), mip_side(height, level)) * image.count;
    }
    out.assign(static_cast<std::size_t>(total), '\0');
    auto *bytes = reinterpret_cast<std::uint8_t *>(out.data());

    std::memcpy(bytes, "VTF", 3);
    write_u32(bytes + 4, 7);
    write_u32(bytes + 8, 2);
    write_u32(bytes + 12, kHead);
    write_u32(bytes + 16, width | height << 16);
    write_u32(bytes + 20, mips == 1 ? options.flags | kNoMip | kNoLod : options.flags);
    write_u32(bytes + 24, image.count);  // and 0, the first frame
    std::uint64_t sums[3] = {};
    const std::size_t pixels = std::size_t{width} * height;
    for (std::size_t i = 0; i < pixels; ++i) {
        for (std::size_t c = 0; c < 3; ++c) sums[c] += image.pixels(0)[i * 4 + c];
    }
    for (std::size_t c = 0; c < 3; ++c) write_u32(bytes + 32 + c * 4, std::bit_cast<std::uint32_t>(static_cast<float>(sums[c]) / (static_cast<float>(pixels) * 255.0f)));
    write_u32(bytes + 48, std::bit_cast<std::uint32_t>(1.0f));  // scale of bump maps
    write_u32(bytes + 52, format->id);
    bytes[56] = static_cast<std::uint8_t>(mips);
    write_u32(bytes + 57, kNoFormat);  // no thumbnail
    bytes[63] = 1;                     // depth

    std::string level_pixels, next_pixels;
    for (std::uint32_t frame = 0; frame < image.count; ++frame) {
        const std::uint8_t *source = image.pixels(frame);
        for (unsigned level = 0; level < mips; ++level) {
            const std::uint32_t w = mip_side(width, level), h = mip_side(height, level);
            const auto size = static_cast<std::size_t>(image_size(*format, w, h));
            // in strips, to look at `stop` between them
            const std::uint32_t strip = 64;
            for (std::uint32_t y = 0; y < h; y += strip) {
                if (context.stopped()) return false;
                const std::uint32_t rows = std::min(strip, h - y);
                from_rgba(*format, source + std::size_t{y} * w * 4, w, rows, bytes + start[level] + frame * size + image_size(*format, w, y));
            }
            if (level + 1 == mips) break;
            next_pixels.resize(std::size_t{mip_side(width, level + 1)} * mip_side(height, level + 1) * 4);
            downsample(source, w, h, reinterpret_cast<std::uint8_t *>(next_pixels.data()));
            level_pixels.swap(next_pixels);
            source = reinterpret_cast<const std::uint8_t *>(level_pixels.data());
        }
    }
    return true;
}

}  // namespace lucid::image
