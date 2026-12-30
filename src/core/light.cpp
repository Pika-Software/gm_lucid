#include "light.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

namespace lucid::light {
namespace {

constexpr float kFar = 131072;       // through a whole map
constexpr float kOffset = 0.0625f;   // rays start that much in front of a surface
constexpr float kWeakest = 0.0002f;  // light nobody can see, far below one step of a lightmap

// The light of a lamp that arrives at a place without anything in between, for a surface that looks straight to it.
float strength(const Lamp &lamp, float square, float distance, const Vector &direction) {
    if (lamp.radius > 0 && distance > lamp.radius) return 0;
    const float shine = -dot(direction, lamp.normal);
    if (lamp.kind == LampKind::Surface) return shine <= 0 ? 0 : shine / std::max(square, 1.0f);

    const float far = std::max(distance, 1.0f);
    const float falloff = lamp.constant + lamp.linear * far + lamp.quadratic * far * far;
    if (falloff <= 0) return 0;
    if (lamp.kind == LampKind::Point) return 1 / falloff;

    if (shine <= lamp.outer) return 0;
    float cone = 1;
    if (shine <= lamp.inner && lamp.inner > lamp.outer) {
        cone = (shine - lamp.outer) / (lamp.inner - lamp.outer);
        if (lamp.exponent != 0 && lamp.exponent != 1) cone = std::pow(cone, lamp.exponent);
    }
    // the engine leaves the cosine out for models, `vrad` has it in lightmaps
    return cone * shine / falloff;
}

// Places in a ball of the size 1, evenly spread: a soft sun looks the same for every pixel, so there is no noise
constexpr int kSunSamples = 30;
Vector in_sphere(int number) {
    const auto fraction = [](int value, int base) {
        float result = 0, step = 1;
        for (; value > 0; value /= base) {
            step /= static_cast<float>(base);
            result += step * static_cast<float>(value % base);
        }
        return result;
    };
    const float z = 1 - 2 * fraction(number, 2), turn = 6.2831853f * fraction(number, 3);
    const float side = std::sqrt(std::max(1 - z * z, 0.0f));
    return {side * std::cos(turn), side * std::sin(turn), z};
}

constexpr float kSmall = 64, kBig = 256;  // sizes of patches
constexpr float kNear = 1024;             // farther walls are seen as big patches
constexpr float kLowest = 0.02f;          // rays that nearly touch the surface give no light worth it
constexpr std::uint32_t kNone = 0xFFFFFFFF;

constexpr std::size_t kMostTriangles = std::size_t{1} << 23;  // in one scene
constexpr float kFarthest = 1e6f;  // of places, `kFar` and cells of patches fit to it

bool are_fine(std::string_view data, float limit) {
    for (std::size_t i = 0; i + 4 <= data.size(); i += 4) {
        float value;
        std::memcpy(&value, data.data() + i, 4);
        if (!(std::abs(value) <= limit)) return false;
    }
    return true;
}

template <class T>
std::vector<T> copy(std::string_view data) {
    std::vector<T> result(data.size() / sizeof(T));
    if (!result.empty()) std::memcpy(static_cast<void *>(result.data()), data.data(), result.size() * sizeof(T));
    return result;
}

bool is_fine(const Lamp &lamp) {
    const float place[] = {lamp.origin.x, lamp.origin.y, lamp.origin.z}, way[] = {lamp.normal.x, lamp.normal.y, lamp.normal.z, lamp.inner, lamp.outer};
    const float amount[] = {lamp.color.x, lamp.color.y, lamp.color.z, lamp.constant, lamp.linear, lamp.quadratic, lamp.radius, lamp.exponent};
    const auto all = [](const auto &values, float limit) { return std::all_of(std::begin(values), std::end(values), [=](float value) { return std::abs(value) <= limit; }); };
    return lamp.kind <= LampKind::Sky && all(place, kFarthest) && all(way, 1.01f) && all(amount, 1e9f);
}

}  // namespace

void Baker::set_part(std::uint32_t id, const Part &part) {
    solids_.set(id, part.solid_count == 0 ? nullptr : std::make_shared<const Chunk>(part.solids, part.solid_count));
    skies_.set(id, part.sky_count == 0 ? nullptr : std::make_shared<const Chunk>(part.skies, part.sky_count));
    if (part.solid_count == 0 || part.colors == nullptr) {
        colors_.erase(id);
        return;
    }
    std::vector<Vector> &colors = colors_[id];
    colors.resize(part.solid_count);
    std::memcpy(static_cast<void *>(colors.data()), part.colors, part.solid_count * sizeof(Vector));
}

void Baker::set_lamps(const Lamp *lamps, std::size_t count) {
    lamps_.assign(lamps, lamps + count);
    forget();
}

void Baker::set_skybox(const Skybox &skybox) {
    skybox_ = skybox;
    forget();
}

void Baker::update() {
    solids_.update();
    skies_.update();
    forget();
}

void Baker::forget() {
    patches_.clear();
    places_.clear();
    solved_ = 0;
}

bool Baker::sees_sky(const Vector &from, const Vector &direction) const {
    // the sky has few triangles, so its distance is cheap. What is behind it does not count
    Hit hit;
    return skies_.cast(from, direction, kFar, hit) && !solids_.blocked(from, direction, hit.distance) && is_sky_free(from, direction);
}

// A ray that reached the sky goes on in the skybox.
bool Baker::is_sky_free(const Vector &from, const Vector &direction) const {
    if (skybox_.scale <= 0) return true;
    const Vector &mins = skybox_.mins, &maxs = skybox_.maxs;
    if (from.x >= mins.x && from.y >= mins.y && from.z >= mins.z && from.x <= maxs.x && from.y <= maxs.y && from.z <= maxs.z) return true;
    const Vector start = skybox_.origin + from * (1 / skybox_.scale);
    Hit hit;
    return !solids_.blocked(start, direction, skies_.cast(start, direction, kFar, hit) ? hit.distance : kFar);
}

void Baker::add_lamps(const Vector *place, std::size_t normals, std::uint32_t style, Vector *light) const {
    const Vector &normal = place[1];
    const Vector from = place[0] + normal * kOffset;
    // what is behind the surface lights none of its normals
    const auto add = [&](const Vector &color, const Vector &direction) {
        for (std::size_t i = 0; i < normals; ++i) light[i] = light[i] + color * std::max(dot(place[1 + i], direction), 0.0f);
    };
    for (const Lamp &lamp : lamps_) {
        if (lamp.kind == LampKind::Sky || lamp.style != style) continue;
        const float brightest = std::max({lamp.color.x, lamp.color.y, lamp.color.z});
        if (lamp.kind == LampKind::Sun) {
            const Vector way = lamp.normal * -1;
            if (dot(normal, way) <= 0 || brightest <= kWeakest) continue;
            const int needed = lamp.outer > 0 ? kSunSamples : 1;
            int seen = 0;
            for (int number = 0; number < needed; ++number) {
                Vector direction = way;
                if (number > 0) {
                    direction = direction + in_sphere(number) * lamp.outer;
                    direction = direction * (1 / std::sqrt(dot(direction, direction)));
                }
                seen += sees_sky(from, direction);
            }
            if (seen > 0) add(lamp.color * (static_cast<float>(seen) / static_cast<float>(needed)), way);
            continue;
        }
        const Vector way = lamp.origin - from;
        const float square = dot(way, way);
        const float distance = std::sqrt(square);
        if (distance <= 0) continue;
        const Vector direction = way * (1 / distance);
        if (dot(normal, direction) <= 0) continue;
        const float amount = strength(lamp, square, distance, direction);
        if (amount * brightest <= kWeakest) continue;
        // a lamp that is a surface lies in its wall
        const float end = lamp.kind == LampKind::Surface ? distance - kOffset / std::max(-dot(direction, lamp.normal), 0.05f) : distance;
        if (!solids_.blocked(from, direction, end)) add(lamp.color * amount, direction);
    }
}

std::uint32_t Baker::patch_of(const View &view) {
    if (view.kind != 0) return view.kind;
    const Vector &position = view.position, &normal = view.normal;
    const float size = view.is_big ? kBig : kSmall;
    const auto cell = [&](float value) { return static_cast<std::uint64_t>(static_cast<std::int64_t>(std::floor(value / size)) + 0x40000) & 0x7FFFF; };
    const float x = std::abs(normal.x), y = std::abs(normal.y), z = std::abs(normal.z);
    const std::uint64_t side = z >= x && z >= y ? (normal.z < 0 ? 5 : 4) : y >= x ? (normal.y < 0 ? 3 : 2) : (normal.x < 0 ? 1 : 0);
    const std::uint64_t key = cell(position.x) | cell(position.y) << 19 | cell(position.z) << 38 | side << 57 | static_cast<std::uint64_t>(view.is_big) << 60;
    const auto [found, is_new] = places_.try_emplace(key, static_cast<std::uint32_t>(patches_.size()));
    if (is_new) {
        Patch &patch = patches_.emplace_back();
        patch.place = {position, normal};
        patch.color = view.color;
        patch.is_big = view.is_big;
    }
    return found->second;
}

namespace {

// How much of the light from every direction counts for each normal. The surface hides one half of the sphere, so a tilted normal is compared
// with the part of its own half that is left, like `vrad` does.
struct Shares {
    float all = 0;
    std::uint32_t count = 0, counts[kMostNormals] = {};
    void add(const Vector *place, std::size_t normals, const Vector &direction, float amount, float (&amounts)[kMostNormals]) {
        all += amount;
        ++count;
        amounts[0] = amount;
        counts[0] = count;
        for (std::size_t i = 1; i < normals; ++i) {
            amounts[i] = std::max(dot(place[1 + i], direction), 0.0f);
            counts[i] += amounts[i] > 0;
        }
    }
    float of(std::size_t normal) const { return counts[normal] == 0 ? 0 : static_cast<float>(count) / (all * static_cast<float>(counts[normal])); }
};

}  // namespace

// Light of the sky, and what is seen in every direction.
void Baker::add_sky(const Vector *place, std::size_t normals, bool is_patch, std::vector<View> &views, Vector *light) const {
    Vector sky;
    for (const Lamp &lamp : lamps_) {
        if (lamp.kind == LampKind::Sky && lamp.style == 0) sky = sky + lamp.color;
    }
    const Vector from = place[0] + place[1] * kOffset;
    float visible[kMostNormals] = {}, amounts[kMostNormals];
    Shares shares;
    for (const Vector &direction : directions_) {
        const float amount = dot(place[1], direction);
        if (amount <= kLowest) continue;
        shares.add(place, normals, direction, amount, amounts);
        Hit end, hit;
        const bool is_open = skies_.cast(from, direction, kFar, end);
        if (!solids_.cast(from, direction, is_open ? end.distance : kFar, hit)) {
            if (is_open && is_sky_free(from, direction)) {
                for (std::size_t i = 0; i < normals; ++i) visible[i] += amounts[i];
            }
            views.emplace_back().kind = kNone;
            continue;
        }
        const auto colors = colors_.find(hit.chunk);
        // the back of a wall is only seen from inside of it
        if (hit.is_back || colors == colors_.end()) {
            views.emplace_back().kind = kNone;
            continue;
        }
        views.push_back({from + direction * hit.distance, hit.normal, colors->second[hit.triangle], 0, is_patch || hit.distance > kNear});
    }
    for (std::size_t i = 0; i < normals; ++i) light[i] = light[i] + sky * (visible[i] * shares.of(i));
}

void Baker::add_bounces(const Vector *place, std::size_t normals, const std::uint32_t *seen, Vector *light) const {
    Vector sums[kMostNormals];
    float amounts[kMostNormals];
    Shares shares;
    for (const Vector &direction : directions_) {
        const float amount = dot(place[1], direction);
        if (amount <= kLowest) continue;
        shares.add(place, normals, direction, amount, amounts);
        const std::uint32_t number = *seen++;
        if (number == kNone) continue;
        const Patch &patch = patches_[number];
        const Vector color{patch.light.x * patch.color.x, patch.light.y * patch.color.y, patch.light.z * patch.color.z};
        for (std::size_t i = 0; i < normals; ++i) sums[i] = sums[i] + color * amounts[i];
    }
    for (std::size_t i = 0; i < normals; ++i) light[i] = light[i] + sums[i] * shares.of(i);
}

void Baker::set_options(const Options &options) {
    options_ = options;
    const std::size_t count = std::clamp<std::size_t>(options.rays, 16, 4096);
    // a spiral from pole to pole, the same distance everywhere
    directions_.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        const float z = 1 - (2 * static_cast<float>(i) + 1) / static_cast<float>(count);
        const float side = std::sqrt(std::max(1 - z * z, 0.0f));
        const float turn = static_cast<float>(std::fmod(static_cast<double>(i) * 2.399963229728653, 6.283185307179586));
        directions_[i] = {side * std::cos(turn), side * std::sin(turn), z};
    }
    forget();
}

void Baker::solve() {
    const std::size_t known = solved_;
    if (known == patches_.size()) return;
    // looking around finds more of them, until all that see each other are known: these never need the ones that are found later
    for (; solved_ < patches_.size() && !is_stopped_; ++solved_) {
        const Sample place = patches_[solved_].place;
        std::vector<View> views;
        std::vector<std::uint32_t> seen;
        Vector light;
        add_lamps(&place.position, 1, 0, &light);
        add_sky(&place.position, 1, true, views, &light);
        seen.reserve(views.size());
        for (const View &view : views) seen.push_back(patch_of(view));
        Patch &patch = patches_[solved_];
        patch.first = patch.light = light;
        patch.seen = std::move(seen);
    }
    if (is_stopped_) return;
    std::vector<Vector> next(patches_.size() - known);
    // the last bounce goes to the pixels themselves
    for (std::uint32_t bounce = 1; bounce < options_.bounces; ++bounce) {
        for (std::size_t i = known; i < patches_.size(); ++i) {
            next[i - known] = patches_[i].first;
            add_bounces(&patches_[i].place.position, 1, patches_[i].seen.data(), &next[i - known]);
        }
        for (std::size_t i = known; i < patches_.size(); ++i) patches_[i].light = next[i - known];
    }
}

void Baker::bake(const Vector *places, std::size_t count, std::size_t normals, std::uint32_t style, Vector *light) {
    std::fill_n(light, count * normals, Vector{});
    std::vector<View> views;
    std::vector<std::uint32_t> seen;
    std::vector<std::size_t> starts(count);
    const bool has_bounces = style == 0 && options_.bounces > 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (is_stopped_) return;
        const Vector *place = places + i * (1 + normals);
        add_lamps(place, normals, style, light + i * normals);
        if (style != 0) continue;
        views.clear();
        add_sky(place, normals, false, views, light + i * normals);
        if (!has_bounces) continue;
        starts[i] = seen.size();
        const std::lock_guard lock(mutex_);
        for (const View &view : views) seen.push_back(patch_of(view));
    }
    if (!has_bounces) return;
    const std::lock_guard lock(mutex_);
    solve();
    if (is_stopped_) return;
    for (std::size_t i = 0; i < count; ++i) add_bounces(places + i * (1 + normals), normals, seen.data() + starts[i], light + i * normals);
}

bool Baker::change(std::string_view records) {
    // everything is read before anything is changed
    struct Read {
        std::uint32_t id = 0;
        std::vector<float> solids, colors, skies;
    };
    std::vector<Read> parts;
    std::vector<Lamp> lamps;
    Skybox skybox;
    Options options;
    bool has_lamps = false, has_skybox = false, has_options = false;

    const auto take = [&](std::uint64_t size, std::string_view &part) {
        if (size > records.size()) return false;
        part = records.substr(0, static_cast<std::size_t>(size));
        records.remove_prefix(part.size());
        return true;
    };
    const auto number = [&](std::uint32_t &value) {
        std::string_view part;
        if (!take(4, part)) return false;
        std::memcpy(&value, part.data(), 4);
        return true;
    };
    while (!records.empty()) {
        std::uint32_t kind = 0;
        if (!number(kind)) return false;
        std::string_view data;
        if (kind == 1) {
            Read &part = parts.emplace_back();
            std::uint32_t solids = 0, skies = 0;
            if (!number(part.id) || !number(solids) || !number(skies)) return false;
            if (!take(std::uint64_t{solids} * 36, data) || !are_fine(data, kFarthest)) return false;
            part.solids = copy<float>(data);
            if (!take(std::uint64_t{solids} * 12, data) || !are_fine(data, 1)) return false;
            part.colors = copy<float>(data);
            if (!take(std::uint64_t{skies} * 36, data) || !are_fine(data, kFarthest)) return false;
            part.skies = copy<float>(data);
        } else if (kind == 2) {
            std::uint32_t count = 0;
            if (!number(count) || !take(std::uint64_t{count} * sizeof(Lamp), data)) return false;
            lamps = copy<Lamp>(data);
            if (!std::all_of(lamps.begin(), lamps.end(), is_fine)) return false;
            has_lamps = true;
        } else if (kind == 3) {
            if (!take(sizeof(Skybox), data) || !are_fine(data, kFarthest)) return false;
            std::memcpy(static_cast<void *>(&skybox), data.data(), sizeof(Skybox));
            if (skybox.scale != 0 && skybox.scale < 1) return false;
            has_skybox = true;
        } else if (kind == 4) {
            if (!number(options.rays) || !number(options.bounces) || options.rays > 4096 || options.bounces > 16) return false;
            has_options = true;
        } else {
            return false;
        }
    }

    std::unordered_map<std::uint32_t, std::size_t> sizes;
    for (const Read &part : parts) sizes[part.id] = (part.solids.size() + part.skies.size()) / 9;
    std::size_t triangles = triangles_;
    for (const auto &[id, size] : sizes) {
        const auto old = sizes_.find(id);
        triangles += size - (old == sizes_.end() ? 0 : old->second);
    }
    if (triangles > kMostTriangles) return false;
    triangles_ = triangles;
    for (const auto &[id, size] : sizes) {
        if (size == 0) sizes_.erase(id);
        else sizes_[id] = size;
    }

    for (const Read &part : parts) set_part(part.id, {part.solids.data(), part.colors.data(), part.solids.size() / 9, part.skies.data(), part.skies.size() / 9});
    if (has_lamps) set_lamps(lamps.data(), lamps.size());
    if (has_skybox) set_skybox(skybox);
    if (has_options) set_options(options);
    if (!parts.empty()) update();
    return true;
}

bool Baker::bake(std::string_view request, std::string &light) {
    std::uint32_t style = 0, normals = 0;
    if (request.size() < 8) return false;
    std::memcpy(&style, request.data(), 4);
    std::memcpy(&normals, request.data() + 4, 4);
    request.remove_prefix(8);
    if (normals < 1 || normals > kMostNormals || request.size() % ((1 + normals) * sizeof(Vector)) != 0 || !are_fine(request, kFarthest)) return false;
    const std::vector<Vector> places = copy<Vector>(request);
    for (std::size_t i = 0; i < places.size(); ++i) {
        if (i % (1 + normals) != 0 && dot(places[i], places[i]) > 1.01f) return false;
    }
    const std::size_t count = places.size() / (1 + normals);
    std::vector<Vector> colors(count * normals);
    bake(places.data(), count, normals, style, colors.data());
    light.assign(reinterpret_cast<const char *>(colors.data()), colors.size() * sizeof(Vector));
    return true;
}

}  // namespace lucid::light
