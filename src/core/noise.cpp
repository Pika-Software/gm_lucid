#include "noise.hpp"

#include <FastNoiseLite.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <utility>

namespace lucid::noise {

namespace {

// the bit operations of LuaJIT keep the low word
std::uint32_t mix(std::uint32_t n) {
    n = (n ^ (n >> 16)) * 25173u;
    n = (n ^ (n >> 11)) * 13849u;
    return n ^ (n >> 15);
}

double unit(std::uint32_t n) { return static_cast<double>(static_cast<std::int32_t>(n)) / 4294967296.0 + 0.5; }

std::uint32_t low(std::int64_t n) { return static_cast<std::uint32_t>(n); }

std::uint32_t cell(std::uint32_t seed, std::int64_t x, std::int64_t y) { return mix(mix(seed + low(x)) + low(y)); }

std::int64_t whole(double n) { return static_cast<std::int64_t>(std::floor(n)); }

double fade(double t) { return t * t * t * (t * (t * 6 - 15) + 10); }

double lerp(double t, double a, double b) { return a + (b - a) * t; }

double dot(std::size_t index, double x, double y, double z) {
    static constexpr std::int8_t kGradients[16][3] = {
        {1, 1, 0}, {-1, 1, 0}, {1, -1, 0}, {-1, -1, 0}, {1, 0, 1},  {-1, 0, 1},  {1, 0, -1}, {-1, 0, -1},
        {0, 1, 1}, {0, -1, 1}, {0, 1, -1}, {0, -1, -1}, {1, 1, 0},  {0, -1, 1},  {-1, 1, 0}, {0, -1, -1},
    };
    const auto &gradient = kGradients[index];
    return gradient[0] * x + gradient[1] * y + gradient[2] * z;
}

// The corners of the last cell of a row, most of the time the next place is in the same one.
struct Corners {
    std::int64_t column = std::numeric_limits<std::int64_t>::min();
    double values[8] = {};
};

// Random numbers for whole places, either from a table that repeats or without an end.
class Lattice {
public:
    void prepare(std::uint32_t seed, std::uint32_t size) {
        const std::size_t mask = size == 0 ? 0 : size - 1;
        if (mask_ == mask && seed_ == seed) return;
        mask_ = mask;
        seed_ = seed;
        if (size == 0) return;
        if (tables_ == nullptr) tables_ = std::make_unique<Tables>();
        auto &order = tables_->order;
        for (std::uint32_t i = 0; i < size; ++i) {
            order[i] = static_cast<std::uint16_t>(i);
            const std::uint32_t x = mix(seed + i * 3), y = mix(x + 1);
            tables_->offsets[i][0] = unit(x);
            tables_->offsets[i][1] = unit(y);
            tables_->offsets[i][2] = unit(mix(y + 2));
        }
        for (std::uint32_t i = size - 1; i > 0; --i) {
            const double at = unit(mix(seed + i)) * static_cast<double>(i + 1);
            std::swap(order[i], order[static_cast<std::size_t>(at)]);
        }
    }

    double grid(Corners &corners, bool is_perlin, double x, double y, double z, bool is_flat) const {
        const std::int64_t i = whole(x), j = whole(y), k = whole(z);
        if (corners.column != i) {
            corners.column = i;
            for (int q = 0; q < (is_flat ? 4 : 8); ++q) {
                const double n = at(i + (q & 1), j + ((q >> 1) & 1), k + (q >> 2));
                corners.values[q] = is_perlin ? static_cast<double>(static_cast<std::size_t>(n * 16)) : n;
            }
        }
        x -= static_cast<double>(i);
        y -= static_cast<double>(j);
        z -= static_cast<double>(k);
        const double u = fade(x), t = fade(y);
        const auto plane = [&](const double *values, double depth) {
            const auto sample = [&](int q, double sx, double sy) { return is_perlin ? dot(static_cast<std::size_t>(values[q]), sx, sy, depth) : values[q]; };
            return lerp(t, lerp(u, sample(0, x, y), sample(1, x - 1, y)), lerp(u, sample(2, x, y - 1), sample(3, x - 1, y - 1)));
        };
        double value = plane(corners.values, z);
        if (!is_flat) value = lerp(fade(z), value, plane(corners.values + 4, z - 1));
        return is_perlin ? value : 2 * value - 1;
    }

    double simplex(double x, double y, double z, bool is_triangle) const {
        const double root = std::sqrt(3.0);
        const double skew = is_triangle ? (x + y) * ((root - 1) / 2) : (x + y + z) / 3;
        const std::int64_t i = whole(x + skew), j = whole(y + skew), k = is_triangle ? 0 : whole(z + skew);
        const double g = (3 - root) / 6;
        const double shift = is_triangle ? static_cast<double>(i + j) * g : static_cast<double>(i + j + k) / 6;
        x = x - static_cast<double>(i) + shift;
        y = y - static_cast<double>(j) + shift;
        z = is_triangle ? 0 : z - static_cast<double>(k) + shift;
        const auto corner = [&](std::int64_t a, std::int64_t b, std::int64_t c, double offset) {
            const auto delta = [&](double v, std::int64_t step) { return !is_triangle && offset == 0.5 ? v - 0.5 : v - static_cast<double>(step) + offset; };
            const double dx = delta(x, a), dy = delta(y, b), dz = is_triangle ? 0 : delta(z, c);
            double w = 0.5 - dx * dx - dy * dy - dz * dz;
            if (w <= 0) return 0.0;
            double index;
            if (is_triangle) {
                index = (mask_ == 0 ? unit(cell(seed_, i + a, j + b)) : part(i + a + shuffled(j + b))) * 12;
            } else {
                index = at(i + a, j + b, k + c) * 16;
            }
            w *= w;
            return w * w * dot(static_cast<std::size_t>(index), dx, dy, dz);
        };
        const double first = corner(0, 0, 0, 0);
        if (is_triangle) {
            const std::int64_t a = x > y;
            return 70 * (first + corner(a, 1 - a, 0, g) + corner(1, 1, 0, 2 * g));
        }
        const std::int64_t a = x >= y && x >= z, b = y > x && y >= z, d = x >= y || x >= z, e = y > x || y >= z;
        return 32 * (first + corner(a, b, 1 - a - b, 1.0 / 6) + corner(d, e, 2 - d - e, 1.0 / 3) + corner(1, 1, 1, 0.5));
    }

    double cellular(double x, double y, double z, bool is_flat) const {
        double nearest = 1;
        const std::int64_t ix = whole(x), iy = whole(y), iz = whole(z), radius = is_flat ? 0 : 1;
        for (std::int64_t i = ix - 1; i <= ix + 1; ++i) {
            for (std::int64_t j = iy - 1; j <= iy + 1; ++j) {
                const std::int64_t hash = mask_ == 0 ? static_cast<std::int64_t>(cell(seed_, i, j)) : shuffled(j + shuffled(i));
                for (std::int64_t k = iz - radius; k <= iz + radius; ++k) {
                    double a, b, c;
                    if (mask_ == 0) {
                        const std::uint32_t h = low(hash + k * 3);
                        a = unit(mix(h));
                        b = unit(mix(h + 1));
                        c = unit(mix(h + 2));
                    } else {
                        const double *offsets = tables_->offsets[shuffled(hash + k)];
                        a = offsets[0];
                        b = offsets[1];
                        c = offsets[2];
                    }
                    const double dx = static_cast<double>(i) + a - x, dy = static_cast<double>(j) + b - y;
                    const double dz = is_flat ? 0 : static_cast<double>(k) + c - z;
                    const double distance = dx * dx + dy * dy + dz * dz;
                    if (distance < nearest) nearest = distance;
                }
            }
        }
        return 1 - 2 * std::sqrt(nearest);
    }

private:
    struct Tables {
        std::uint16_t order[65536];
        double offsets[65536][3];
    };

    std::int64_t shuffled(std::int64_t i) const { return tables_->order[static_cast<std::size_t>(i) & mask_]; }
    double part(std::int64_t i) const { return (static_cast<double>(shuffled(i)) + 0.5) / static_cast<double>(mask_ + 1); }
    double at(std::int64_t x, std::int64_t y, std::int64_t z) const {
        if (mask_ == 0) return unit(mix(cell(seed_, x, y) + low(z)));
        return part(x + shuffled(y + shuffled(z)));
    }

    std::uint32_t seed_ = 0;
    std::size_t mask_ = 0;
    std::unique_ptr<Tables> tables_;
};

int fill_fast(const Grid &grid, double *output) {
    static constexpr FastNoiseLite::NoiseType kTypes[] = {
        FastNoiseLite::NoiseType_OpenSimplex2, FastNoiseLite::NoiseType_OpenSimplex2S, FastNoiseLite::NoiseType_Cellular,
        FastNoiseLite::NoiseType_Perlin, FastNoiseLite::NoiseType_ValueCubic, FastNoiseLite::NoiseType_Value,
    };
    const float frequency = static_cast<float>(grid.frequency), lacunarity = static_cast<float>(grid.lacunarity);
    if (!std::isfinite(frequency) || !std::isfinite(lacunarity) || frequency <= 0 || lacunarity <= 0) return kBroken;
    // its cells are numbers of 32 bits, with some room for the neighbors
    const double extent = std::max({std::abs(grid.x) + grid.width, std::abs(grid.y) + grid.height, std::abs(grid.z) + grid.depth});
    double scale = frequency;
    for (std::int32_t octave = 0; octave < grid.octaves; ++octave) {
        if (!(extent * scale < 536870912.0)) return kBroken;
        scale *= lacunarity;
    }
    FastNoiseLite noise(static_cast<std::int32_t>(grid.seed));
    noise.SetNoiseType(kTypes[grid.algorithm - 5]);
    noise.SetFrequency(frequency);
    if (grid.octaves > 1) {
        noise.SetFractalType(FastNoiseLite::FractalType_FBm);
        noise.SetFractalOctaves(grid.octaves);
        noise.SetFractalLacunarity(lacunarity);
        noise.SetFractalGain(static_cast<float>(grid.persistence));
    }
    double *sample = output;
    for (std::uint32_t k = 0; k < grid.depth; ++k) {
        for (std::uint32_t j = 0; j < grid.height; ++j) {
            for (std::uint32_t i = 0; i < grid.width; ++i) {
                const double x = grid.x + i, y = grid.y + j;
                *sample++ = grid.is_flat ? noise.GetNoise(x, y) : noise.GetNoise(x, y, grid.z + k);
            }
        }
    }
    return static_cast<int>(sample - output);
}

void candidate(std::uint32_t hash, std::int64_t i, std::int64_t j, std::uint32_t number, double &x, double &y) {
    const std::uint32_t h = mix(hash + number * 3);
    x = static_cast<double>(i) + unit(h);
    y = static_cast<double>(j) + unit(mix(h));
}

// Neighbors outside of the wanted rectangle count too, so tiles next to each other fit.
bool is_alone(std::uint32_t seed, std::int64_t i, std::int64_t j, double x, double y, std::int32_t priority, double distance) {
    const std::int64_t radius = static_cast<std::int64_t>(std::ceil(distance));
    for (std::int64_t a = -radius; a <= radius; ++a) {
        for (std::int64_t b = -radius; b <= radius; ++b) {
            const std::uint32_t hash = cell(seed, i + a, j + b);
            const std::int32_t other = static_cast<std::int32_t>(mix(hash));
            if (other < priority || (other == priority && (a > 0 || (a == 0 && b >= 0)))) continue;
            double nx, ny;
            candidate(hash, i + a, j + b, 1, nx, ny);
            const double dx = nx - x, dy = ny - y;
            if (dx * dx + dy * dy < distance * distance) return false;
        }
    }
    return true;
}

}  // namespace

int fill(const Grid &grid, double *output) {
    const auto [seed, algorithm, size, octaves, first_frequency, lacunarity, persistence, x, y, z, width, height, depth, is_flat] = grid;
    if (algorithm > 10 || (algorithm > 4 && size != 0) || octaves < 1 || octaves > 32) return kBroken;
    if (size != 0 && (size < 256 || size > 65536 || (size & (size - 1)) != 0)) return kBroken;
    if (!(first_frequency > 0 && lacunarity > 0 && persistence >= 0 && persistence <= 1)) return kBroken;
    if (is_flat && (depth != 1 || z != 0)) return kBroken;
    if (width == 0 || height == 0 || depth == 0) return 0;
    if (width > kMost / height / depth) return kBroken;
    if (algorithm > 4) {
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return kBroken;
        return fill_fast(grid, output);
    }

    // the table of a seed takes longer than a small job
    static thread_local Lattice lattice;
    lattice.prepare(seed, size);
    const std::size_t count = static_cast<std::size_t>(width) * height * depth;
    double frequency = first_frequency, amplitude = 1, weight = 0;
    for (std::int32_t octave = 0; octave < octaves && amplitude != 0; ++octave) {
        // numbers that LuaJIT turns into bits without a loss
        constexpr double bound = 281474976710656.0;
        if (!((std::abs(x) + width) * frequency < bound && (std::abs(y) + height) * frequency < bound && (std::abs(z) + depth) * frequency < bound)) {
            return kTooFar;
        }
        double *sample = output;
        for (std::uint32_t k = 0; k < depth; ++k) {
            const double sz = (z + k) * frequency;
            for (std::uint32_t j = 0; j < height; ++j) {
                const double sy = (y + j) * frequency;
                Corners corners;
                for (std::uint32_t i = 0; i < width; ++i, ++sample) {
                    const double sx = (x + i) * frequency;
                    double value;
                    if (algorithm < 2) {
                        value = lattice.grid(corners, algorithm == 1, sx, sy, sz, is_flat);
                    } else if (algorithm == 4) {
                        value = lattice.cellular(sx, sy, sz, is_flat);
                    } else {
                        value = lattice.simplex(sx, sy, sz, is_flat && algorithm == 3);
                    }
                    *sample = octave == 0 ? value : *sample + amplitude * value;
                }
            }
        }
        weight += amplitude;
        frequency *= lacunarity;
        amplitude *= persistence;
    }
    if (weight != 1) {
        for (std::size_t i = 0; i < count; ++i) output[i] /= weight;
    }
    return static_cast<int>(count);
}

int scatter(const Points &points, double *output) {
    const auto [seed, candidates, size, distance, left, bottom, right, top] = points;
    constexpr double bound = 2147483648.0;
    if (!(size > 0 && std::isfinite(size) && distance >= 0 && distance <= 2 && (candidates == 1 || candidates == 16))) return kBroken;
    if (!(left <= right && bottom <= top && left / size >= -bound && bottom / size >= -bound && right / size <= bound && top / size <= bound)) return kBroken;
    if (left == right || bottom == top) return 0;
    const std::int64_t x0 = whole(left / size), y0 = whole(bottom / size);
    const std::int64_t x1 = static_cast<std::int64_t>(std::ceil(right / size)), y1 = static_cast<std::int64_t>(std::ceil(top / size));
    if (x1 <= x0 || y1 <= y0) return 0;
    if (x1 - x0 > static_cast<std::int64_t>(kMost) / 2 / candidates / (y1 - y0)) return kBroken;
    int count = 0;
    for (std::int64_t i = x0; i < x1; ++i) {
        for (std::int64_t j = y0; j < y1; ++j) {
            const std::uint32_t hash = cell(seed, i, j);
            for (std::int32_t number = 1; number <= candidates; ++number) {
                double x, y;
                candidate(hash, i, j, static_cast<std::uint32_t>(number), x, y);
                const double px = x * size, py = y * size;
                if (px < left || px >= right || py < bottom || py >= top) continue;
                if (distance != 0 && !is_alone(seed, i, j, x, y, static_cast<std::int32_t>(mix(hash)), distance)) continue;
                output[count] = px;
                output[count + 1] = py;
                count += 2;
            }
        }
    }
    return count;
}

}  // namespace lucid::noise
