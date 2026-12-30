#include "rays.hpp"

#include <algorithm>
#include <cmath>
#include <array>
#include <utility>

namespace lucid::light {

namespace {

constexpr std::size_t kLeaf = 4, kBins = 16;
constexpr int kDeepest = 48;  // of one tree, both fit on the stack of a ray

float get(const Vector &vector, int axis) { return axis == 0 ? vector.x : axis == 1 ? vector.y : vector.z; }

struct Item {
    Box box;
    Vector center;
    std::uint32_t number = 0;
};

// The surface heuristic with bins.
std::vector<Node> build(std::vector<Item> &items) {
    std::vector<Node> nodes;
    if (items.empty()) return nodes;
    nodes.reserve(items.size() * 2);
    nodes.resize(2);  // the second one is empty, so pairs start at even numbers

    struct Job {
        std::uint32_t node, first, count;
        int depth;
    };
    std::vector<Job> jobs{{0, 0, static_cast<std::uint32_t>(items.size()), 0}};
    while (!jobs.empty()) {
        const Job job = jobs.back();
        jobs.pop_back();
        Box box, centers;
        for (std::uint32_t i = job.first; i < job.first + job.count; ++i) {
            box.add(items[i].box);
            centers.add(items[i].center);
        }
        nodes[job.node].mins = box.mins;
        nodes[job.node].maxs = box.maxs;

        int best_axis = -1;
        std::size_t best_bin = 0;
        float best = static_cast<float>(job.count) * box.area();
        const bool has_to = job.count > kLeaf;
        if (job.count > 1 && job.depth < kDeepest) {
            float lowest = 1e38f;
            for (int axis = 0; axis < 3; ++axis) {
                const float low = get(centers.mins, axis), size = get(centers.maxs, axis) - low;
                if (!(size > 0)) continue;
                const float scale = static_cast<float>(kBins) / size;
                std::array<Box, kBins> boxes;
                std::array<std::uint32_t, kBins> counts{};
                for (std::uint32_t i = job.first; i < job.first + job.count; ++i) {
                    const std::size_t bin = std::min(static_cast<std::size_t>((get(items[i].center, axis) - low) * scale), kBins - 1);
                    boxes[bin].add(items[i].box);
                    ++counts[bin];
                }
                std::array<float, kBins> right{};
                Box sum;
                std::uint32_t count = 0;
                for (std::size_t bin = kBins - 1; bin > 0; --bin) {
                    sum.add(boxes[bin]);
                    count += counts[bin];
                    right[bin] = static_cast<float>(count) * sum.area();
                }
                sum = {};
                count = 0;
                for (std::size_t bin = 0; bin + 1 < kBins; ++bin) {
                    sum.add(boxes[bin]);
                    count += counts[bin];
                    const float cost = static_cast<float>(count) * sum.area() + right[bin + 1];
                    if (count != 0 && count != job.count && cost < lowest) {
                        lowest = cost;
                        best_axis = axis;
                        best_bin = bin;
                    }
                }
            }
            // going down costs about as much as one triangle
            if (!has_to && !(lowest + box.area() < best)) best_axis = -1;
        }

        if (best_axis < 0 && (!has_to || job.depth >= kDeepest)) {
            nodes[job.node].first = job.first;
            nodes[job.node].count = job.count;
            continue;
        }

        auto middle = items.begin() + job.first + job.count / 2;
        if (best_axis >= 0) {
            const float low = get(centers.mins, best_axis), scale = static_cast<float>(kBins) / (get(centers.maxs, best_axis) - low);
            middle = std::partition(items.begin() + job.first, items.begin() + job.first + job.count, [&](const Item &item) { return std::min(static_cast<std::size_t>((get(item.center, best_axis) - low) * scale), kBins - 1) <= best_bin; });
        }
        const auto left = static_cast<std::uint32_t>(middle - items.begin()) - job.first;
        const auto child = static_cast<std::uint32_t>(nodes.size());
        nodes[job.node].first = child;
        nodes[job.node].count = 0;
        nodes.resize(nodes.size() + 2);
        jobs.push_back({child, job.first, left, job.depth + 1});
        jobs.push_back({child + 1, job.first + left, job.count - left, job.depth + 1});
    }
    return nodes;
}

struct Ray {
    Vector from, direction, inverse;
};

float invert(float value) { return value > 1e-20f || value < -1e-20f ? 1 / value : value < 0 ? -1e20f : 1e20f; }

// Where a ray enters the box, 1e30 if it does not.
inline float enter(const Node &node, const Ray &ray, float distance) {
    const float ax = (node.mins.x - ray.from.x) * ray.inverse.x, bx = (node.maxs.x - ray.from.x) * ray.inverse.x;
    const float ay = (node.mins.y - ray.from.y) * ray.inverse.y, by = (node.maxs.y - ray.from.y) * ray.inverse.y;
    const float az = (node.mins.z - ray.from.z) * ray.inverse.z, bz = (node.maxs.z - ray.from.z) * ray.inverse.z;
    const float near = std::max(std::max(std::min(ax, bx), std::min(ay, by)), std::max(std::min(az, bz), 0.0f));
    const float far = std::min(std::min(std::max(ax, bx), std::max(ay, by)), std::min(std::max(az, bz), distance));
    return near <= far * 1.00001f ? near : 1e30f;
}

// `leaf` gets the first item and the count, and answers if the ray is done.
template <typename Leaf>
bool walk(const std::vector<Node> &nodes, const Ray &ray, const float &distance, const Leaf &leaf) {
    if (nodes.empty() || enter(nodes[0], ray, distance) >= 1e30f) return false;
    struct Later {
        std::uint32_t node;
        float near;
    };
    std::array<Later, kDeepest + 2> stack;
    std::size_t size = 0;
    std::uint32_t at = 0;
    for (;;) {
        const Node &node = nodes[at];
        if (node.count != 0) {
            if (leaf(node.first, node.count)) return true;
        } else {
            std::uint32_t near = node.first, far = near + 1;
            float a = enter(nodes[near], ray, distance), b = enter(nodes[far], ray, distance);
            if (b < a) {
                std::swap(a, b);
                std::swap(near, far);
            }
            if (a < 1e30f) {
                if (b < 1e30f) stack[size++] = {far, b};
                at = near;
                continue;
            }
        }
        do {
            if (size == 0) return false;
            --size;
        } while (stack[size].near > distance);
        at = stack[size].node;
    }
}

}  // namespace

void Box::add(const Vector &point) {
    mins = {std::min(mins.x, point.x), std::min(mins.y, point.y), std::min(mins.z, point.z)};
    maxs = {std::max(maxs.x, point.x), std::max(maxs.y, point.y), std::max(maxs.z, point.z)};
}

void Box::add(const Box &box) {
    mins = {std::min(mins.x, box.mins.x), std::min(mins.y, box.mins.y), std::min(mins.z, box.mins.z)};
    maxs = {std::max(maxs.x, box.maxs.x), std::max(maxs.y, box.maxs.y), std::max(maxs.z, box.maxs.z)};
}

float Box::area() const {
    if (!(maxs.x >= mins.x)) return 0;
    const Vector size = maxs - mins;
    return size.x * size.y + size.y * size.z + size.z * size.x;
}

Chunk::Chunk(const float *corners, std::size_t count) {
    std::vector<Item> items;
    std::vector<Triangle> triangles;
    items.reserve(count);
    triangles.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const float *at = corners + i * 9;
        const Vector a{at[0], at[1], at[2]}, b{at[3], at[4], at[5]}, c{at[6], at[7], at[8]};
        const Vector normal = cross(b - a, c - a);
        if (!(dot(normal, normal) > 1e-12f)) continue;
        Item item;
        item.box.add(a);
        item.box.add(b);
        item.box.add(c);
        item.center = (item.box.mins + item.box.maxs) * 0.5f;
        item.number = static_cast<std::uint32_t>(triangles.size());
        items.push_back(item);
        triangles.push_back({a, b - a, c - a, static_cast<std::uint32_t>(i)});
    }
    nodes_ = build(items);
    if (!nodes_.empty()) {
        box_.mins = nodes_[0].mins;
        box_.maxs = nodes_[0].maxs;
    }
    triangles_.reserve(items.size());
    for (const Item &item : items) triangles_.push_back(triangles[item.number]);
}

void Scene::set(std::uint32_t id, std::shared_ptr<const Chunk> chunk) {
    const auto found = std::find_if(chunks_.begin(), chunks_.end(), [id](const Entry &entry) { return entry.id == id; });
    if (chunk == nullptr) {
        if (found != chunks_.end()) chunks_.erase(found);
    } else if (found != chunks_.end()) {
        found->chunk = std::move(chunk);
    } else {
        chunks_.push_back({id, std::move(chunk)});
    }
}

void Scene::update() {
    std::vector<Item> items;
    for (std::size_t i = 0; i < chunks_.size(); ++i) {
        const Box &box = chunks_[i].chunk->box();
        if (chunks_[i].chunk->size() != 0) items.push_back({box, (box.mins + box.maxs) * 0.5f, static_cast<std::uint32_t>(i)});
    }
    nodes_ = build(items);
    order_.clear();
    for (const Item &item : items) order_.push_back(item.number);
}

template <bool kAny>
bool Scene::trace(const Vector &from, const Vector &direction, float distance, Hit *hit) const {
    const Ray ray{from, direction, {invert(direction.x), invert(direction.y), invert(direction.z)}};
    bool is_hit = false;
    walk(nodes_, ray, distance, [&](std::uint32_t first_chunk, std::uint32_t chunk_count) {
        for (std::uint32_t i = first_chunk; i < first_chunk + chunk_count; ++i) {
            const Entry &entry = chunks_[order_[i]];
            const std::vector<Triangle> &triangles = entry.chunk->triangles_;
            const bool is_done = walk(entry.chunk->nodes_, ray, distance, [&](std::uint32_t first, std::uint32_t count) {
                for (std::uint32_t t = first; t < first + count; ++t) {
                    const Triangle &triangle = triangles[t];
                    const Vector p = cross(ray.direction, triangle.second);
                    const float area = dot(triangle.first, p);
                    const float sign = area < 0 ? -1.0f : 1.0f, size = area * sign;
                    if (!(size > 1e-9f)) continue;
                    const Vector way = ray.from - triangle.corner;
                    const float u = dot(way, p) * sign;
                    if (u < 0 || u > size) continue;
                    const Vector q = cross(way, triangle.first);
                    const float v = dot(ray.direction, q) * sign;
                    if (v < 0 || u + v > size) continue;
                    const float far = dot(triangle.second, q) * sign;
                    if (!(far > 0 && far < distance * size)) continue;
                    if constexpr (kAny) return true;
                    distance = far / size;
                    is_hit = true;
                    *hit = {distance, entry.id, triangle.number, cross(triangle.first, triangle.second) * sign, area < 0, triangle.corner + (triangle.first + triangle.second) * (1.0f / 3)};
                }
                return false;
            });
            if (is_done) {
                is_hit = true;
                return true;
            }
        }
        return false;
    });
    return is_hit;
}

bool Scene::blocked(const Vector &from, const Vector &direction, float distance) const { return trace<true>(from, direction, distance, nullptr); }
bool Scene::cast(const Vector &from, const Vector &direction, float distance, Hit &hit) const {
    if (!trace<false>(from, direction, distance, &hit)) return false;
    hit.normal = hit.normal * (1 / std::sqrt(dot(hit.normal, hit.normal)));
    return true;
}

}  // namespace lucid::light
