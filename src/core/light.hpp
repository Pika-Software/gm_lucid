// Baked light like the one of `vrad`: how much light of lamps, the sun and the sky reaches the pixels of lightmaps.
// Plain C++ without threads and exceptions, for lucid and as the WebAssembly module `modules/lightcompiler`.
#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

#include "rays.hpp"

namespace lucid::light {

enum class LampKind : std::uint32_t { Point, Spot, Surface, Sun, Sky };

// All fields are numbers of 4 bytes, this is the layout Dreamwork writes.
struct Lamp {
    LampKind kind = LampKind::Point;
    Vector origin;
    Vector normal;  // where it shines to: spots, surfaces and the sun
    Vector color;   // linear
    float constant = 0, linear = 0, quadratic = 0;
    float radius = 0;                            // it ends there, 0 for no limit
    float inner = 0, outer = 0, exponent = 1;    // cosines of a spot. The outer one of the sun is the sine of its spread
};
static_assert(sizeof(Lamp) == 17 * 4);

struct Sample {
    Vector position, normal;
};
static_assert(sizeof(Sample) == 6 * 4);

struct Options {
    std::uint32_t rays = 256;    // directions all around, half of them look away from a surface
    std::uint32_t bounces = 4;   // how often light goes from wall to wall, 0 for only lamps and the sky
};

// A room with a small landscape: who sees the sky looks into it from there. Nothing of it with the scale 0.
struct Skybox {
    Vector origin;    // of the camera
    float scale = 0;  // 16 for a landscape that is 16 times smaller
    Vector mins, maxs;  // the room itself, places in it do not look into it again
};
static_assert(sizeof(Skybox) == 10 * 4);

// Triangles of a part of the scene, three corners of three numbers each.
struct Part {
    const float *solids = nullptr;  // they stop light
    const float *colors = nullptr;  // how much `r, g, b` every solid triangle reflects, nothing without it
    std::size_t solid_count = 0;
    const float *skies = nullptr;  // the sky is seen through them
    std::size_t sky_count = 0;
};

// Several threads can ask for light at the same time, but not while something is changed.
class Baker {
public:
    Baker() { set_options({}); }
    void set_part(std::uint32_t id, const Part &part);  // without any triangles it is removed
    void set_lamps(const Lamp *lamps, std::size_t count);
    void set_skybox(const Skybox &skybox);
    void set_options(const Options &options);
    void update();  // after changes, before the next question

    // The light of lamps and the sun, without anything that comes from walls or the sky.
    void direct(const Sample *samples, std::size_t count, Vector *light) const;
    // All light: lamps, the sun, the sky and what walls reflect.
    void bake(const Sample *samples, std::size_t count, Vector *light);

    // From another thread: `bake` ends early from now on, its results are worth nothing.
    void stop() { is_stopped_ = true; }

    // The same for bytes from Lua, `false` if they are broken: nothing is changed then.
    // Changes are little endian numbers of 4 bytes, one record after the other. The first one is its kind:
    // 1: id, numbers of solid and sky triangles, 9 floats per solid one, 3 floats per solid one, 9 floats per sky one
    // 2: number of lamps, `Lamp` for each
    // 3: `Skybox`
    // 4: `Options`
    bool change(std::string_view records);
    // A `Sample` for each pixel, `light` gets 3 floats for each.
    bool bake(std::string_view samples, std::string &light);

    std::size_t size() const { return solids_.size(); }
    std::size_t patches() const { return patches_.size(); }

private:
    // A piece of a wall that reflects light. Pieces only take light from big ones, so a whole map needs few.
    struct Patch {
        Sample place;
        Vector color, first, light;  // reflected part, light of lamps and the sky, light with bounces
        std::vector<std::uint32_t> seen;
        bool is_big = false;
    };
    bool sees_sky(const Vector &from, const Vector &direction) const;
    bool is_sky_free(const Vector &from, const Vector &direction) const;
    Vector lamps_at(const Sample &sample) const;
    struct View {
        Vector position, normal, color;
        std::uint32_t kind = 0;
        bool is_big = false;
    };
    Vector look_around(const Sample &sample, bool is_patch, std::vector<View> &views) const;
    Vector reflected(const Vector &normal, const std::vector<std::uint32_t> &seen, std::size_t start) const;
    std::uint32_t patch_of(const View &view);
    void forget();
    void solve();

    Scene solids_, skies_;
    std::unordered_map<std::uint32_t, std::vector<Vector>> colors_;
    std::vector<Lamp> lamps_;
    Skybox skybox_;
    Options options_{0, 0};
    std::vector<Vector> directions_;
    std::vector<Patch> patches_;
    std::unordered_map<std::uint64_t, std::uint32_t> places_;
    std::size_t solved_ = 0;
    std::unordered_map<std::uint32_t, std::size_t> sizes_;  // triangles of the parts
    std::size_t triangles_ = 0;
    std::atomic<bool> is_stopped_{false};
    std::mutex mutex_;  // of the patches
};

}  // namespace lucid::light
