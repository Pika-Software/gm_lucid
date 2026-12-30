// Rays against triangles, for baked light. Triangles come in chunks that can be added, replaced and removed: every chunk has its own tree, and
// one tree over all chunks is made again after a change. Built natively and as WebAssembly without SIMD and exceptions ( Chrome 86 ).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace lucid::light {

struct Vector {
    float x = 0, y = 0, z = 0;
};

inline Vector operator+(const Vector &a, const Vector &b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vector operator-(const Vector &a, const Vector &b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vector operator*(const Vector &a, float b) { return {a.x * b, a.y * b, a.z * b}; }
inline float dot(const Vector &a, const Vector &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vector cross(const Vector &a, const Vector &b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }

struct Box {
    Vector mins{1e30f, 1e30f, 1e30f}, maxs{-1e30f, -1e30f, -1e30f};
    void add(const Vector &point);
    void add(const Box &box);
    float area() const;  // half of it, 0 if nothing is in it
};

// Two of them lie next to each other. 32 bytes, so a pair fits into a cache line.
struct Node {
    Vector mins;
    std::uint32_t first = 0;  // the left child, or the first item of a leaf
    Vector maxs;
    std::uint32_t count = 0;  // items of a leaf, 0 for a node with children
};

struct Triangle {
    Vector corner, first, second;  // a corner and the edges from there
    std::uint32_t number = 0;      // in the list it came from
};

struct Hit {
    float distance = 0;
    std::uint32_t chunk = 0, triangle = 0;
    Vector normal;         // of the side that was hit
    bool is_back = false;  // corners go against the clock seen from the front
    Vector middle;         // of the triangle
};

class Chunk {
public:
    // Three corners of three numbers for each triangle. The ones without an area are left out.
    Chunk(const float *corners, std::size_t count);
    const Box &box() const { return box_; }
    std::size_t size() const { return triangles_.size(); }
    std::size_t bytes() const { return triangles_.capacity() * sizeof(Triangle) + nodes_.capacity() * sizeof(Node); }

private:
    friend class Scene;
    Box box_;
    std::vector<Node> nodes_;
    std::vector<Triangle> triangles_;
};

class Scene {
public:
    void set(std::uint32_t id, std::shared_ptr<const Chunk> chunk);  // without a chunk it is removed
    void update();                                                   // after changes, before the next ray
    // The direction has the length 1. Rays start a bit in front of a surface, nothing is ignored here.
    bool blocked(const Vector &from, const Vector &direction, float distance) const;
    bool cast(const Vector &from, const Vector &direction, float distance, Hit &hit) const;
    std::size_t size() const { return chunks_.size(); }

private:
    struct Entry {
        std::uint32_t id = 0;
        std::shared_ptr<const Chunk> chunk;
    };
    template <bool kAny>
    bool trace(const Vector &from, const Vector &direction, float distance, Hit *hit) const;
    std::vector<Entry> chunks_;
    std::vector<std::uint32_t> order_;
    std::vector<Node> nodes_;
};

}  // namespace lucid::light
