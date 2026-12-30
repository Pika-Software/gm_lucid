#include "runtime.hpp"

#include <algorithm>
#include <thread>
#include <utility>

// The part of Runtime for physics: which shape and world belongs to which id. All of it is for the Lua thread.
namespace lucid {

namespace {

std::size_t size_of(const physics::ShapeJob &job) {
    return (job.points.size() + job.counts.size() + job.triangles.size() + job.surfaces.size()) * 4 + job.materials.size() * sizeof(physics::Material);
}

}  // namespace

bool Runtime::keep_shape(Id id, physics::ShapePtr shape) {
    const std::size_t size = shape->size(), used = shape_size_->load();
    if (size > limits_.shapes - std::min(used, limits_.shapes)) return false;
    *shape_size_ += size;
    // counted until the last body lets it go
    const physics::Shape *address = shape.get();
    shapes_.emplace(id, physics::ShapePtr(address, [shape = std::move(shape), size, count = shape_size_](const physics::Shape *) { *count -= size; }));
    return true;
}

Id Runtime::build_shape(physics::ShapeJob job) {
    const std::size_t size = size_of(job);
    if (!fits(size) || shape_size_->load() >= limits_.shapes) return 0;
    return start(size, [input = std::make_shared<physics::ShapeJob>(std::move(job))](Event &event, const Workers::Stop &) {
        physics::Built built = physics::build(*input);
        event.failed = built.shape == nullptr;
        event.data = std::move(built.error);
        event.shape = std::move(built.shape);
    });
}

Id Runtime::make_shape(const physics::ShapeJob &job, std::string &error) {
    physics::Built built = physics::build(job);
    error = std::move(built.error);
    if (built.shape == nullptr) return 0;
    const Id id = next_id_++;
    if (keep_shape(id, std::move(built.shape))) return id;
    error = "too many shapes";
    return 0;
}

physics::ShapePtr Runtime::find_shape(Id shape) const {
    const auto found = shapes_.find(shape);
    return found == shapes_.end() ? nullptr : found->second;
}

bool Runtime::free_shape(Id shape) { return shapes_.erase(shape) != 0; }

Id Runtime::open_world(const physics::WorldSettings &settings) {
    if (worlds_.size() >= limits_.worlds || settings.bodies > limits_.bodies - world_bodies_) return 0;
    if (physics_ == nullptr) {
        // the game needs the others itself, more than 3 gain little
        physics_ = std::make_unique<physics::Engine>(std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2 - 1, 0, 3));
    }
    const Id id = next_id_++;
    worlds_.emplace(id, Place{physics_->open(settings), settings.bodies});
    world_bodies_ += settings.bodies;
    return id;
}

bool Runtime::close_world(Id world) {
    const auto found = worlds_.find(world);
    if (found == worlds_.end()) return false;
    world_bodies_ -= found->second.bodies;
    worlds_.erase(found);
    return true;
}

physics::World *Runtime::find_world(Id world) const {
    const auto found = worlds_.find(world);
    return found == worlds_.end() ? nullptr : found->second.world.get();
}

}  // namespace lucid
