// PNG, GIF, JPEG and WebP.
#include "checksum.hpp"
#include "codec.hpp"
#include "image_formats.hpp"

#include <stb_image_write.h>
#include <webp/decode.h>
#include <webp/demux.h>
#include <webp/encode.h>
#include <wuffs.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace lucid::image {

namespace {

struct Free {
    void operator()(void *pointer) const { std::free(pointer); }
};
using Decoder = std::unique_ptr<wuffs_base__image_decoder, Free>;

struct WebpDelete {
    void operator()(WebPAnimDecoder *decoder) const { WebPAnimDecoderDelete(decoder); }
};

Decoder make_decoder(std::string_view data) {
    switch (data[0]) {
    case 'G': return Decoder(wuffs_gif__decoder__alloc_as__wuffs_base__image_decoder());
    case '\xff': return Decoder(wuffs_jpeg__decoder__alloc_as__wuffs_base__image_decoder());
    default: return Decoder(wuffs_png__decoder__alloc_as__wuffs_base__image_decoder());
    }
}

const char *format_name(std::string_view data) { return data[0] == 'G' ? "gif: " : data[0] == '\xff' ? "jpeg: " : "png: "; }

bool wuffs_error(Context &context, std::string_view data, const wuffs_base__status &status) {
    std::string_view message = status.message() == nullptr ? "unknown error" : status.message();
    // "#gif: bad header", also suspensions like "$base: short read" are errors here: there is no more data
    if (message.starts_with('#') || message.starts_with('$') || message.starts_with('@')) message.remove_prefix(1);
    return context.fail(format_name(data) + std::string(message));
}

wuffs_base__io_buffer reader(std::string_view data) {
    // it is only read
    auto *bytes = const_cast<std::uint8_t *>(reinterpret_cast<const std::uint8_t *>(data.data()));
    return wuffs_base__ptr_u8__reader(bytes, data.size(), true);
}

// The frames of an animation, without decoding their pixels. Reads a decoder of its own to the end.
bool count_frames(Context &context, std::string_view data, std::uint32_t &count) {
    const Decoder decoder = make_decoder(data);
    if (decoder == nullptr) return context.fail("out of memory");
    wuffs_base__io_buffer source = reader(data);
    wuffs_base__image_config config{};
    wuffs_base__status status = decoder->decode_image_config(&config, &source);
    if (!status.is_ok()) return wuffs_error(context, data, status);
    const std::uint32_t width = config.pixcfg.width(), height = config.pixcfg.height();
    if (!context.check_size(width, height, 1)) return false;
    for (count = 0;; ++count) {
        wuffs_base__frame_config frame{};
        status = decoder->decode_frame_config(&frame, &source);
        if (status.repr == wuffs_base__note__end_of_data) break;
        if (!status.is_ok()) return wuffs_error(context, data, status);
        if (!context.check_size(width, height, std::uint64_t{count} + 1)) return false;
        if (count % 256 == 0 && context.stopped()) return false;
    }
    return count != 0 || context.fail(format_name(data) + std::string("no frames"));
}

void put(std::string &out, std::uint32_t value, int size) {
    for (int i = 0; i < size; ++i) out += static_cast<char>(value >> (8 * i));
}

}  // namespace

bool decode_wuffs(Context &context, std::string_view data, Image &image) {
    const bool jpeg = data[0] == '\xff';
    std::uint32_t count = 1;
    if (!jpeg && !count_frames(context, data, count)) return false;
    const Decoder decoder = make_decoder(data);
    if (decoder == nullptr) return context.fail("out of memory");
    wuffs_base__io_buffer source = reader(data);
    wuffs_base__image_config config{};
    wuffs_base__status status = decoder->decode_image_config(&config, &source);
    if (!status.is_ok()) return wuffs_error(context, data, status);
    const std::uint32_t width = config.pixcfg.width(), height = config.pixcfg.height();
    if (!context.check_size(width, height, count)) return false;
    // progressive JPEG needs all coefficients
    const std::uint64_t work_size = decoder->workbuf_len().max_incl;
    if (work_size > std::uint64_t{context.job.limit} * 2) return context.fail(format_name(data) + std::string("image too large"));
    std::vector<std::uint8_t> work(static_cast<std::size_t>(work_size));

    // decoded into the first frame if there is only one
    image.create(width, height, count);
    const std::size_t size = image.pixels_size();
    std::vector<std::uint8_t> canvas(count == 1 ? 0 : size), saved;
    std::uint8_t *target = count == 1 ? image.write(0) : canvas.data();
    wuffs_base__pixel_config pixels{};
    pixels.set(WUFFS_BASE__PIXEL_FORMAT__RGBA_NONPREMUL, WUFFS_BASE__PIXEL_SUBSAMPLING__NONE, width, height);
    wuffs_base__pixel_buffer buffer{};
    status = buffer.set_from_slice(&pixels, wuffs_base__make_slice_u8(target, size));
    if (!status.is_ok()) return wuffs_error(context, data, status);

    for (std::uint32_t i = 0; i < count; ++i) {
        if (context.stopped()) return false;
        wuffs_base__frame_config frame{};
        status = decoder->decode_frame_config(&frame, &source);
        if (!status.is_ok()) return wuffs_error(context, data, status);
        if (count > 1 && frame.disposal() == WUFFS_BASE__ANIMATION_DISPOSAL__RESTORE_PREVIOUS) saved = canvas;
        const bool replaces = i == 0 || frame.overwrite_instead_of_blend();
        status = decoder->decode_frame(&buffer, &source, replaces ? WUFFS_BASE__PIXEL_BLEND__SRC : WUFFS_BASE__PIXEL_BLEND__SRC_OVER,
                                       wuffs_base__make_slice_u8(work.data(), work.size()), nullptr);
        if (!status.is_ok()) return wuffs_error(context, data, status);
        image.set_delay(i, static_cast<std::uint32_t>(std::clamp<std::int64_t>(frame.duration() / WUFFS_BASE__FLICKS_PER_MILLISECOND, 0, 0xFFFFFFFF)));
        if (count == 1) break;
        std::memcpy(image.write(i), canvas.data(), size);
        if (frame.disposal() == WUFFS_BASE__ANIMATION_DISPOSAL__RESTORE_PREVIOUS) {
            canvas.swap(saved);
            status = buffer.set_from_slice(&pixels, wuffs_base__make_slice_u8(canvas.data(), size));
            if (!status.is_ok()) return wuffs_error(context, data, status);
        } else if (frame.disposal() == WUFFS_BASE__ANIMATION_DISPOSAL__RESTORE_BACKGROUND) {
            const wuffs_base__rect_ie_u32 area = frame.bounds();
            const std::uint32_t right = std::min(area.max_excl_x, width), bottom = std::min(area.max_excl_y, height);
            for (std::uint32_t y = area.min_incl_y; y < bottom && area.min_incl_x < right; ++y) {
                std::memset(canvas.data() + (std::size_t{y} * width + area.min_incl_x) * 4, 0, std::size_t{right - area.min_incl_x} * 4);
            }
        }
    }
    // known only behind the first frame
    image.loops = data[0] == 'G' || count > 1 ? decoder->num_animation_loops() : 0;
    return true;
}

bool decode_webp(Context &context, std::string_view data, Image &image) {
    const WebPData file{reinterpret_cast<const std::uint8_t *>(data.data()), data.size()};
    WebPBitstreamFeatures features{};
    if (WebPGetFeatures(file.bytes, file.size, &features) != VP8_STATUS_OK) return context.fail("webp: bad header");
    // before the decoder allocates its canvases
    if (!context.check_size(static_cast<std::uint32_t>(std::max(features.width, 0)), static_cast<std::uint32_t>(std::max(features.height, 0)), 1)) return false;
    WebPAnimDecoderOptions options;
    if (!WebPAnimDecoderOptionsInit(&options)) return context.fail("webp: wrong version of the library");
    options.color_mode = MODE_RGBA;
    const std::unique_ptr<WebPAnimDecoder, WebpDelete> decoder(WebPAnimDecoderNew(&file, &options));
    WebPAnimInfo info{};
    if (decoder == nullptr || !WebPAnimDecoderGetInfo(decoder.get(), &info)) return context.fail("webp: bad file");
    if (info.frame_count == 0) return context.fail("webp: no frames");
    if (!context.check_size(info.canvas_width, info.canvas_height, info.frame_count)) return false;
    image.create(info.canvas_width, info.canvas_height, info.frame_count);
    image.loops = features.has_animation ? info.loop_count : 0;
    int before = 0;
    for (std::uint32_t i = 0; i < info.frame_count; ++i) {
        if (context.stopped()) return false;
        std::uint8_t *pixels = nullptr;
        int end = 0;
        if (!WebPAnimDecoderGetNext(decoder.get(), &pixels, &end)) return context.fail("webp: bad frame");
        std::memcpy(image.write(i), pixels, image.pixels_size());
        // the time is an int and can overflow in a file of nonsense
        image.set_delay(i, features.has_animation ? static_cast<std::uint32_t>(end) - static_cast<std::uint32_t>(before) : 0);
        before = end;
    }
    return true;
}

bool encode_png(Context &context, const Image &image, std::string &out) {
    const std::size_t row = std::size_t{image.width} * 4;
    std::string filtered((row + 1) * image.height, '\0');
    auto *to = reinterpret_cast<std::uint8_t *>(filtered.data());
    const std::uint8_t *line = image.pixels(0);
    const std::vector<std::uint8_t> zeros(row);
    std::vector<std::uint8_t> tries(row * 5);
    for (std::uint32_t y = 0; y < image.height; ++y, line += row) {
        if (y % 64 == 0 && context.stopped()) return false;
        const std::uint8_t *up = y == 0 ? zeros.data() : line - row;
        // the usual guess: the filter with the smallest sum
        std::uint64_t sums[5] = {};
        for (std::size_t x = 0; x < row; ++x) {
            const int a = x < 4 ? 0 : line[x - 4], b = up[x], c = x < 4 ? 0 : up[x - 4], value = line[x];
            const int pa = std::abs(b - c), pb = std::abs(a - c), pc = std::abs(a + b - 2 * c);
            const int guess = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
            const int differences[5] = {value, value - a, value - b, value - (a + b) / 2, value - guess};
            for (std::size_t i = 0; i < 5; ++i) {
                const auto byte = static_cast<std::uint8_t>(differences[i]);
                tries[i * row + x] = byte;
                sums[i] += static_cast<std::uint64_t>(std::abs(static_cast<std::int8_t>(byte)));
            }
        }
        const auto best = static_cast<std::size_t>(std::min_element(std::begin(sums), std::end(sums)) - std::begin(sums));
        *to++ = static_cast<std::uint8_t>(best);
        std::memcpy(to, tries.data() + best * row, row);
        to += row;
    }

    codec::Job job;
    job.operation = codec::Operation::Deflate;
    job.data = filtered;
    // zlib's strategy for filtered data makes textures a fifth larger
    job.option = 6;
    job.stop = context.job.stop;
    const codec::Result packed = codec::process(job);
    if (!packed.error.empty()) return context.fail("png: " + packed.error);

    const auto put_big = [&](std::uint32_t value) {
        for (int i = 3; i >= 0; --i) out += static_cast<char>(value >> (8 * i));
    };
    const auto chunk = [&](std::string_view name, std::initializer_list<std::string_view> parts) {
        std::size_t size = 0;
        for (const auto part : parts) size += part.size();
        put_big(static_cast<std::uint32_t>(size));
        const std::size_t start = out.size();
        out += name;
        for (const auto part : parts) out += part;
        put_big(static_cast<std::uint32_t>(crc32(0, reinterpret_cast<const Bytef *>(out.data() + start), static_cast<uInt>(out.size() - start))));
    };
    if (packed.output.size() > INT_MAX - 64) return context.fail("png: too large");
    out.reserve(packed.output.size() + 64);
    out += "\x89PNG\r\n\x1a\n";
    std::string head;
    for (const std::uint32_t side : {image.width, image.height}) {
        for (int i = 3; i >= 0; --i) head += static_cast<char>(side >> (8 * i));
    }
    head += std::string_view("\x08\x06\0\0\0", 5);
    chunk("IHDR", {head});
    const std::uint32_t sum = checksum::adler32(1, filtered);
    std::string tail;
    for (int i = 3; i >= 0; --i) tail += static_cast<char>(sum >> (8 * i));
    chunk("IDAT", {std::string_view("\x78\x9c", 2), packed.output, tail});
    chunk("IEND", {});
    return true;
}

bool encode_jpeg(Context &context, const Image &image, int quality, std::string &out) {
    struct Target {
        std::string &out;
        bool failed = false;
    } target{out};
    // the library is C, nothing may be thrown through it
    const auto write = [](void *pointer, void *data, int size) {
        auto &to = *static_cast<Target *>(pointer);
#ifdef __cpp_exceptions
        try {
            if (!to.failed) to.out.append(static_cast<const char *>(data), static_cast<std::size_t>(size));
        } catch (const std::exception &) {
            to.failed = true;
        }
#else
        to.out.append(static_cast<const char *>(data), static_cast<std::size_t>(size));
#endif
    };
    // the library halves the resolution of colors up to 90, which is the default here
    if (quality == 90) quality = 91;
    const int written = stbi_write_jpg_to_func(write, &target, static_cast<int>(image.width), static_cast<int>(image.height), 4, image.pixels(0), quality);
    if (target.failed) return context.fail("out of memory");
    return written != 0 || context.fail("jpeg: could not be written");
}

namespace {

// The colors of one frame. The first `count` of `colors` are used, pixels without alpha get `transparent`.
struct Palette {
    std::array<std::array<std::uint8_t, 3>, 256> colors{};
    int count = 0;
    int transparent = -1;
};

// Colors with 6 bits for every channel: the sums of the pixels and how many they are.
struct Bin {
    std::uint32_t key = 0, count = 0;
    std::uint64_t sum[3] = {};
};

std::uint32_t key_of(const std::uint8_t *pixel) {
    return static_cast<std::uint32_t>(pixel[0] >> 2) << 12 | static_cast<std::uint32_t>(pixel[1] >> 2) << 6 | static_cast<std::uint32_t>(pixel[2] >> 2);
}

// Exact if the frame has few colors, `indices` is only filled then.
bool exact_palette(const std::uint8_t *rgba, std::size_t pixels, Palette &palette, std::string &indices) {
    std::array<std::int32_t, 1024> table;
    table.fill(-1);
    std::array<std::uint32_t, 256> known{};
    const int limit = 256;
    for (std::size_t i = 0; i < pixels; ++i) {
        const std::uint8_t *pixel = rgba + i * 4;
        const std::uint32_t color = pixel[3] == 0 ? 0xFFFFFFFF : static_cast<std::uint32_t>(pixel[0] | pixel[1] << 8 | pixel[2] << 16);
        std::size_t slot = (color * 2654435761u) >> 22;
        while (table[slot] >= 0 && known[static_cast<std::size_t>(table[slot])] != color) slot = (slot + 1) % table.size();
        if (table[slot] < 0) {
            if (palette.count == limit) return false;
            const auto index = static_cast<std::size_t>(palette.count++);
            table[slot] = static_cast<std::int32_t>(index);
            known[index] = color;
            if (pixel[3] == 0) palette.transparent = static_cast<int>(index);
            else palette.colors[index] = {pixel[0], pixel[1], pixel[2]};
        }
        indices[i] = static_cast<char>(table[slot]);
    }
    return true;
}

// Splits the box with the largest variance at its mean until there are enough, then moves the colors to the middle of what is
// nearest to them.
bool best_palette(Context &context, const std::uint8_t *rgba, std::size_t pixels, Palette &palette, std::string &indices) {
    std::vector<std::uint32_t> places(1 << 18, 0);
    std::vector<Bin> bins;
    bool transparent = false;
    for (std::size_t i = 0; i < pixels; ++i) {
        const std::uint8_t *pixel = rgba + i * 4;
        if (pixel[3] == 0) {
            transparent = true;
            continue;
        }
        std::uint32_t &place = places[key_of(pixel)];
        if (place == 0) {
            bins.push_back({key_of(pixel)});
            place = static_cast<std::uint32_t>(bins.size());
        }
        Bin &bin = bins[place - 1];
        ++bin.count;
        for (std::size_t c = 0; c < 3; ++c) bin.sum[c] += pixel[c];
    }
    const int wanted = transparent ? 255 : 256;

    struct Point {
        float value[3];
        float count;
        std::uint32_t key;
    };
    std::vector<Point> points;
    points.reserve(bins.size());
    for (const Bin &bin : bins) {
        const auto count = static_cast<float>(bin.count);
        points.push_back({{static_cast<float>(bin.sum[0]) / count, static_cast<float>(bin.sum[1]) / count, static_cast<float>(bin.sum[2]) / count}, count, bin.key});
    }
    struct Box {
        std::size_t begin, end;
        std::size_t axis = 0;
        double mean = 0, score = 0;
    };
    const auto measure = [&](Box &box) {
        double count = 0, sum[3] = {}, square[3] = {};
        for (std::size_t i = box.begin; i < box.end; ++i) {
            count += points[i].count;
            for (std::size_t c = 0; c < 3; ++c) {
                const double weighted = double{points[i].value[c]} * points[i].count;
                sum[c] += weighted;
                square[c] += weighted * points[i].value[c];
            }
        }
        box.score = 0;
        for (std::size_t c = 0; c < 3; ++c) {
            const double variance = square[c] - sum[c] * sum[c] / count;
            if (box.end - box.begin > 1 && variance > box.score) box.score = variance, box.axis = c, box.mean = sum[c] / count;
        }
    };
    std::vector<Box> boxes{{0, points.size()}};
    measure(boxes[0]);
    while (static_cast<int>(boxes.size()) < wanted) {
        const auto largest = std::max_element(boxes.begin(), boxes.end(), [](const Box &a, const Box &b) { return a.score < b.score; });
        if (largest->score <= 1e-3) break;
        const auto first = points.begin() + static_cast<std::ptrdiff_t>(largest->begin), last = points.begin() + static_cast<std::ptrdiff_t>(largest->end);
        const auto middle = std::partition(first, last, [&](const Point &point) { return point.value[largest->axis] < largest->mean; });
        // rounding can put all of them on one side
        if (middle == first || middle == last) {
            largest->score = 0;
            continue;
        }
        Box other{static_cast<std::size_t>(middle - points.begin()), largest->end};
        largest->end = other.begin;
        measure(*largest);
        measure(other);
        boxes.push_back(other);
    }

    const std::size_t count = boxes.size();
    std::vector<std::array<float, 3>> centers(count);
    std::vector<std::uint8_t> nearest(points.size());
    for (std::size_t i = 0; i < count; ++i) {
        for (std::size_t k = boxes[i].begin; k < boxes[i].end; ++k) nearest[k] = static_cast<std::uint8_t>(i);
    }
    const auto move_centers = [&] {
        std::vector<std::array<double, 4>> sums(count);
        for (std::size_t i = 0; i < points.size(); ++i) {
            auto &sum = sums[nearest[i]];
            for (std::size_t c = 0; c < 3; ++c) sum[c] += double{points[i].value[c]} * points[i].count;
            sum[3] += points[i].count;
        }
        for (std::size_t i = 0; i < count; ++i) {
            for (std::size_t c = 0; c < 3 && sums[i][3] > 0; ++c) centers[i][c] = static_cast<float>(sums[i][c] / sums[i][3]);
        }
    };
    move_centers();
    for (int pass = 0; pass < 3; ++pass) {
        for (std::size_t i = 0; i < points.size(); ++i) {
            if (i % 4096 == 0 && context.stopped()) return false;
            // from the last one, so it is mostly found at once
            const auto distance = [&](std::size_t center) {
                const float r = points[i].value[0] - centers[center][0], g = points[i].value[1] - centers[center][1], b = points[i].value[2] - centers[center][2];
                return r * r + g * g + b * b;
            };
            std::size_t best = nearest[i];
            float least = distance(best);
            for (std::size_t k = 0; k < count; ++k) {
                const float other = distance(k);
                if (other < least) least = other, best = k;
            }
            nearest[i] = static_cast<std::uint8_t>(best);
        }
        if (pass < 2) move_centers();
    }
    for (std::size_t i = 0; i < count; ++i) {
        for (std::size_t c = 0; c < 3; ++c) palette.colors[i][c] = static_cast<std::uint8_t>(std::clamp(centers[i][c] + 0.5f, 0.0f, 255.0f));
    }
    palette.count = static_cast<int>(count);
    if (transparent) palette.transparent = palette.count++;
    for (std::size_t i = 0; i < points.size(); ++i) places[points[i].key] = nearest[i];
    for (std::size_t i = 0; i < pixels; ++i) {
        const std::uint8_t *pixel = rgba + i * 4;
        indices[i] = static_cast<char>(pixel[3] == 0 ? static_cast<std::uint32_t>(palette.transparent) : places[key_of(pixel)]);
    }
    return true;
}

}  // namespace

// Every frame is written whole with a palette of its own, pixels with alpha 0 become transparent and all others opaque.
bool encode_gif(Context &context, const Image &image, std::string &out) {
    using namespace std::string_view_literals;
    out += "GIF89a"sv;
    put(out, image.width, 2);
    put(out, image.height, 2);
    out += "\0\0\0"sv;
    if (image.count > 1 && image.loops != 1) {
        // how often it repeats after the first time
        out += "\x21\xff\x0bNETSCAPE2.0\x03\x01"sv;
        put(out, image.loops == 0 ? 0 : std::min(image.loops - 1, 0xFFFFu), 2);
        out += '\0';
    }
    const std::size_t pixels = image.pixels_size() / 4;
    std::string indices(pixels, '\0');
    for (std::uint32_t frame = 0; frame < image.count; ++frame) {
        if (context.stopped()) return false;
        Palette palette;
        if (!exact_palette(image.pixels(frame), pixels, palette, indices)) {
            palette = {};
            if (!best_palette(context, image.pixels(frame), pixels, palette, indices)) return false;
        }
        const std::uint32_t delay = image.delay(frame);
        // the area is cleared after the frame, else the next one could not have transparent pixels
        out += "\x21\xf9\x04"sv;
        out += static_cast<char>(2 << 2 | (palette.transparent >= 0 ? 1 : 0));
        put(out, std::min(delay / 10 + (delay % 10 != 0), 0xFFFFu), 2);
        out += static_cast<char>(std::max(palette.transparent, 0));
        out += "\0\x2c\0\0\0\0"sv;
        put(out, image.width, 2);
        put(out, image.height, 2);
        int bits = 1;
        while (1 << bits < palette.count) ++bits;
        out += static_cast<char>(0x80 | (bits - 1));
        for (int i = 0; i < 1 << bits; ++i) {
            for (const std::uint8_t value : palette.colors[static_cast<std::size_t>(i)]) out += static_cast<char>(value);
        }
        const int literal = std::max(bits, 2);
        out += static_cast<char>(literal);
        // clear and end codes, the width changes like in GIF, a new table when it is full
        std::string format{static_cast<char>(literal), '\x0c', '\x0b', '\0'};
        codec::Job job;
        job.operation = codec::Operation::LzwEncode;
        job.data = indices;
        job.extra = format;
        job.stop = context.job.stop;
        const codec::Result packed = codec::process(job);
        if (!packed.error.empty()) return context.fail("gif: " + packed.error);
        for (std::size_t at = 0; at < packed.output.size(); at += 255) {
            const std::string_view part = std::string_view(packed.output).substr(at, 255);
            out += static_cast<char>(part.size());
            out += part;
        }
        out += '\0';
    }
    out += '\x3b';
    return true;
}

bool encode_webp(Context &context, const Image &image, std::string &out) {
    if (image.width > WEBP_MAX_DIMENSION || image.height > WEBP_MAX_DIMENSION) return context.fail("webp: images are limited to 16383x16383");
    const bool animated = image.count > 1;
    const auto chunk_head = [&](std::string_view name, std::uint32_t size) {
        out += name;
        put(out, size, 4);
    };
    if (animated) {
        out += "RIFF";
        put(out, 0, 4);
        out += "WEBP";
        chunk_head("VP8X", 10);
        put(out, 0x10 | 0x02, 4);  // alpha, animation
        put(out, image.width - 1, 3);
        put(out, image.height - 1, 3);
        chunk_head("ANIM", 6);
        put(out, 0, 4);
        put(out, std::min(image.loops, 0xFFFFu), 2);
    }

    WebPConfig config;
    if (!WebPConfigInit(&config) || !WebPConfigLosslessPreset(&config, 0)) return context.fail("webp: wrong version of the library");
    config.exact = 1;  // also the colors of transparent pixels
    struct Picture {
        WebPPicture data;
        WebPMemoryWriter writer;
        ~Picture() {
            WebPPictureFree(&data);
            WebPMemoryWriterClear(&writer);
        }
    };
    for (std::uint32_t frame = 0; frame < image.count; ++frame) {
        Picture picture;
        WebPMemoryWriterInit(&picture.writer);
        if (!WebPPictureInit(&picture.data)) return context.fail("webp: wrong version of the library");
        picture.data.use_argb = 1;
        picture.data.width = static_cast<int>(image.width);
        picture.data.height = static_cast<int>(image.height);
        picture.data.writer = WebPMemoryWrite;
        picture.data.custom_ptr = &picture.writer;
        picture.data.user_data = &context;
        picture.data.progress_hook = [](int, const WebPPicture *data) { return static_cast<Context *>(data->user_data)->stopped() ? 0 : 1; };
        if (!WebPPictureImportRGBA(&picture.data, image.pixels(frame), static_cast<int>(image.width) * 4) || !WebPEncode(&config, &picture.data)) {
            if (!context.error.empty()) return false;
            return context.fail(picture.data.error_code == VP8_ENC_ERROR_OUT_OF_MEMORY ? "out of memory" : "webp: could not be written");
        }
        const std::string_view file(reinterpret_cast<const char *>(picture.writer.mem), picture.writer.size);
        if (!animated) {
            out = file;
            return true;
        }
        if (file.size() < 12 || file.size() + out.size() > INT_MAX) return context.fail("webp: too large");
        // the chunk behind "RIFF" size "WEBP", it already has an even size
        chunk_head("ANMF", static_cast<std::uint32_t>(16 + file.size() - 12));
        put(out, 0, 3);
        put(out, 0, 3);
        put(out, image.width - 1, 3);
        put(out, image.height - 1, 3);
        put(out, std::min(image.delay(frame), 0xFFFFFFu), 3);
        out += '\x02';  // replaces the last frame, which would shine through transparent pixels
        out += file.substr(12);
    }
    write_u32(reinterpret_cast<std::uint8_t *>(out.data()) + 4, static_cast<std::uint32_t>(out.size() - 8));
    return true;
}

}  // namespace lucid::image
