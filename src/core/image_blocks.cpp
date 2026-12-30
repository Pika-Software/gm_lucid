// DXT1 ( BC1 ) and DXT5 ( BC3 ). The ends of the line through the colors of a block come from its principal axis, which starts
// with the row of the covariance that has the largest variance: a fixed start never finds axes like red to blue. Then up to two
// passes of least squares move them closer to the pixels. DXT1 always uses the opaque mode with 4 colors.
#include "image_formats.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace lucid::image {

namespace {

struct Color {
    float r, g, b;
};

Color operator+(Color a, Color b) { return {a.r + b.r, a.g + b.g, a.b + b.b}; }
Color operator-(Color a, Color b) { return {a.r - b.r, a.g - b.g, a.b - b.b}; }
Color operator*(Color a, float b) { return {a.r * b, a.g * b, a.b * b}; }
float dot(Color a, Color b) { return a.r * b.r + a.g * b.g + a.b * b.b; }

using Block = std::uint8_t[16][4];

struct Encoded {
    std::uint32_t c0 = 0, c1 = 0, indices = 0;
    float weights[16] = {};  // of the first end
    float error = 0;
};

std::uint32_t to_565(Color c) {
    const auto r = static_cast<std::uint32_t>(c.r * 31.0f / 255.0f + 0.5f);
    const auto g = static_cast<std::uint32_t>(c.g * 63.0f / 255.0f + 0.5f);
    const auto b = static_cast<std::uint32_t>(c.b * 31.0f / 255.0f + 0.5f);
    return r << 11 | g << 5 | b;
}

Color from_565(std::uint32_t v) {
    const std::uint32_t r = v >> 11, g = v >> 5 & 63, b = v & 31;
    return {static_cast<float>(r << 3 | r >> 2), static_cast<float>(g << 2 | g >> 4), static_cast<float>(b << 3 | b >> 2)};
}

void find_ends(const Color *pixels, Color &first, Color &last) {
    Color mean{};
    for (int i = 0; i < 16; ++i) mean = mean + pixels[i];
    mean = mean * (1.0f / 16.0f);
    float rr = 0, rg = 0, rb = 0, gg = 0, gb = 0, bb = 0;
    for (int i = 0; i < 16; ++i) {
        const Color d = pixels[i] - mean;
        rr += d.r * d.r;
        rg += d.r * d.g;
        rb += d.r * d.b;
        gg += d.g * d.g;
        gb += d.g * d.b;
        bb += d.b * d.b;
    }
    const Color rows[3] = {{rr, rg, rb}, {rg, gg, gb}, {rb, gb, bb}};
    Color axis = rows[0];
    for (int i = 1; i < 3; ++i) {
        if (dot(rows[i], rows[i]) > dot(axis, axis)) axis = rows[i];
    }
    for (int i = 0; i < 8; ++i) {
        const Color next{dot(rows[0], axis), dot(rows[1], axis), dot(rows[2], axis)};
        const float length = std::sqrt(dot(next, next));
        if (length < 1e-6f) break;
        axis = next * (1.0f / length);
    }
    int low = 0, high = 0;
    float min = dot(pixels[0], axis), max = min;
    for (int i = 1; i < 16; ++i) {
        const float value = dot(pixels[i], axis);
        if (value > max) max = value, high = i;
        if (value < min) min = value, low = i;
    }
    first = pixels[high];
    last = pixels[low];
}

void encode_ends(const Color *pixels, Color first, Color last, Encoded &out) {
    out.c0 = to_565(first);
    out.c1 = to_565(last);
    if (out.c0 < out.c1) std::swap(out.c0, out.c1);
    const Color a = from_565(out.c0), b = from_565(out.c1);
    const Color palette[4] = {a, b, a + (b - a) * (1.0f / 3.0f), a + (b - a) * (2.0f / 3.0f)};
    constexpr float kWeights[4] = {1.0f, 0.0f, 2.0f / 3.0f, 1.0f / 3.0f};
    out.indices = 0;
    out.error = 0;
    for (int i = 0; i < 16; ++i) {
        std::uint32_t best = 0;
        const Color d = palette[0] - pixels[i];
        float best_error = dot(d, d);
        // with equal ends the block would be one of the mode with 3 colors, there only the first ones are the same
        for (std::uint32_t k = 1; k < 4 && out.c0 != out.c1; ++k) {
            const Color other = palette[k] - pixels[i];
            const float error = dot(other, other);
            if (error < best_error) best_error = error, best = k;
        }
        out.error += best_error;
        out.weights[i] = kWeights[best];
        out.indices |= best << (2 * i);
    }
}

// The ends with the least squared error for these indices, false if they don't decide both.
bool least_squares(const Color *pixels, const Encoded &encoded, Color &first, Color &last) {
    float aa = 0, bb = 0, ab = 0;
    Color at{}, bt{};
    for (int i = 0; i < 16; ++i) {
        const float a = encoded.weights[i], b = 1.0f - a;
        aa += a * a;
        bb += b * b;
        ab += a * b;
        at = at + pixels[i] * a;
        bt = bt + pixels[i] * b;
    }
    const float det = aa * bb - ab * ab;
    if (std::fabs(det) < 1e-6f) return false;
    const auto limit = [](Color c) { return Color{std::clamp(c.r, 0.0f, 255.0f), std::clamp(c.g, 0.0f, 255.0f), std::clamp(c.b, 0.0f, 255.0f)}; };
    first = limit((at * bb - bt * ab) * (1.0f / det));
    last = limit((bt * aa - at * ab) * (1.0f / det));
    return true;
}

void encode_color(const Block &block, std::uint8_t *out) {
    Color pixels[16];
    bool flat = true;
    for (int i = 0; i < 16; ++i) {
        pixels[i] = {static_cast<float>(block[i][0]), static_cast<float>(block[i][1]), static_cast<float>(block[i][2])};
        flat = flat && std::memcmp(block[i], block[0], 3) == 0;
    }
    Encoded best;
    if (flat) {
        best.c0 = best.c1 = to_565(pixels[0]);
    } else {
        Color first, last;
        find_ends(pixels, first, last);
        encode_ends(pixels, first, last, best);
        for (int pass = 0; pass < 2 && best.error > 0 && least_squares(pixels, best, first, last); ++pass) {
            Encoded other;
            encode_ends(pixels, first, last, other);
            if (other.error >= best.error) break;
            best = other;
        }
    }
    write_u32(out, best.c0 | best.c1 << 16);
    write_u32(out + 4, best.indices);
}

void encode_alpha(const Block &block, std::uint8_t *out) {
    int max = 0, min = 255;
    for (const auto &pixel : block) {
        max = std::max<int>(max, pixel[3]);
        min = std::min<int>(min, pixel[3]);
    }
    out[0] = static_cast<std::uint8_t>(max);
    out[1] = static_cast<std::uint8_t>(min);
    std::uint64_t indices = 0;
    const int range = max - min;
    for (int i = 0; i < 16 && range != 0; ++i) {
        // 7 steps from the lowest one: the first two indices are the ends, the others go from the highest one down
        const auto step = static_cast<unsigned>(((block[i][3] - min) * 14 + range) / (range * 2));
        const std::uint64_t index = step == 7 ? 0 : step == 0 ? 1 : 8 - step;
        indices |= index << (3 * i);
    }
    for (int i = 0; i < 6; ++i) out[2 + i] = static_cast<std::uint8_t>(indices >> (8 * i));
}

}  // namespace

void compress_blocks(const std::uint8_t *rgba, std::size_t width, std::size_t height, bool dxt5, std::uint8_t *out) {
    Block block;
    for (std::size_t top = 0; top < height; top += 4) {
        for (std::size_t left = 0; left < width; left += 4) {
            for (std::size_t i = 0; i < 16; ++i) {
                const std::size_t x = std::min(left + i % 4, width - 1), y = std::min(top + i / 4, height - 1);
                std::memcpy(block[i], rgba + (y * width + x) * 4, 4);
            }
            if (dxt5) {
                encode_alpha(block, out);
                out += 8;
            }
            encode_color(block, out);
            out += 8;
        }
    }
}

}  // namespace lucid::image
