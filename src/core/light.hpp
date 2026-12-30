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
    std::uint32_t style = 0;                     // lamps that can be switched have their own light, only the one of 0 has a sky and bounces
};
static_assert(sizeof(Lamp) == 18 * 4);

struct Sample {
    Vector position, normal;
};
static_assert(sizeof(Sample) == 6 * 4);

// Surfaces with bumps have a light for the surface itself and one for each of 3 normals around it.
constexpr std::size_t kMostNormals = 4;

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

    // The light of a style. For 0 it is everything: lamps, the sun, the sky and what walls reflect, for the others only what comes straight
    // from their lamps. Each place has a position and `normals` normals, the first one is the one of the surface. `light` gets a color for each.
    void bake(const Vector *places, std::size_t count, std::size_t normals, std::uint32_t style, Vector *light);
    void bake(const Sample *samples, std::size_t count, Vector *light) { bake(&samples->position, count, 1, 0, light); }

    // From another thread: `bake` ends early from now on, its results are worth nothing.
    void stop() { is_stopped_ = true; }

    // The same for bytes from Lua, `false` if they are broken: nothing is changed then.
    // Changes are little endian numbers of 4 bytes, one record after the other. The first one is its kind:
    // 1: id, numbers of solid and sky triangles, 9 floats per solid one, 3 floats per solid one, 9 floats per sky one
    // 2: number of lamps, `Lamp` for each, they replace the ones before
    // 3: `Skybox`
    // 4: `Options`
    bool change(std::string_view records);
    // First the style and the number of normals as integers, then 3 floats for the position and each normal of every pixel. `light` gets
    // 3 floats for each normal.
    bool bake(std::string_view request, std::string &light);

    std::size_t size() const { return solids_.size(); }
    std::size_t patches() const { return patches_.size(); }

private:
    // A piece of a wall that reflects light. Pieces only take light from big ones, so a whole map needs few.
    // Where it is depends only on the scene, not on who saw it first: the same question always has the same answer.
    static constexpr std::size_t kMostSpots = 5;
    struct Patch {
        Sample spots[kMostSpots];  // lamps are looked for from all of them, the rest is only seen from the first one
        std::uint32_t spot_count = 0;
        Vector color;  // the reflected part
        std::vector<std::uint32_t> seen;
        bool is_big = false;
    };
    bool sees_sky(const Vector &from, const Vector &direction) const;
    bool is_sky_free(const Vector &from, const Vector &direction) const;
    void add_lamps(const Vector *place, std::size_t normals, std::uint32_t style, Vector *light) const;
    struct View {
        Vector position, normal, color, middle;
        std::uint32_t chunk = 0, triangle = 0;
        std::uint32_t kind = 0;
        bool is_big = false;
    };
    void add_sky(const Vector *place, std::size_t normals, bool is_patch, std::vector<View> &views, Vector *light) const;
    void add_bounces(const Vector *place, std::size_t normals, const std::uint32_t *seen, std::uint32_t bounce, Vector *light) const;
    std::uint32_t patch_of(const View &view);
    bool find_spots(const float (&cell)[3], float size, std::uint32_t side, Patch &patch) const;
    void forget();
    void solve();

    Scene solids_, skies_;
    std::unordered_map<std::uint32_t, std::vector<Vector>> colors_;
    std::vector<Lamp> lamps_;
    Skybox skybox_;
    Options options_{0, 0};
    std::vector<Vector> directions_;
    std::vector<Patch> patches_;
    std::vector<Vector> lights_;  // of every patch after 0, 1, 2 ... bounces. All are kept, patches that are found later need them too
    std::unordered_map<std::uint64_t, std::uint32_t> places_;     // patches of cells, `kNone` if the cell has none
    std::unordered_map<std::uint64_t, std::uint32_t> triangles_seen_;  // patches of triangles in such cells
    std::size_t solved_ = 0;
    std::unordered_map<std::uint32_t, std::size_t> sizes_;  // triangles of the parts
    std::size_t triangles_ = 0;
    std::atomic<bool> is_stopped_{false};
    std::mutex mutex_;  // of the patches
};

}  // namespace lucid::light
