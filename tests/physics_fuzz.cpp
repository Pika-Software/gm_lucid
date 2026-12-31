// libFuzzer for the physics: every server can make its players call these functions with any numbers. The input is a program:
// a byte for what to do, then its numbers. Jolt checks itself in this build.
// cmake --preset fuzz && cmake --build --preset fuzz && build/fuzz/physics_fuzz -max_total_time=60 -max_len=2048 corpus
#include "../src/core/physics.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

using namespace lucid::physics;

namespace {

struct Reader {
    const std::uint8_t *at, *end;

    bool empty() const { return at == end; }
    std::uint8_t byte() { return at == end ? 0 : *at++; }
    // mostly numbers of a game, sometimes any
    float number() {
        const std::uint8_t kind = byte();
        if (kind < 200) return static_cast<float>(static_cast<std::int8_t>(byte())) * (kind < 100 ? 1.0f : kind < 150 ? 0.1f : 16.0f);
        float value = 0;
        std::uint8_t bytes[4] = {byte(), byte(), byte(), byte()};
        std::memcpy(&value, bytes, 4);
        return value;
    }
    // like the binding: nothing else gets to the core
    Vector vector() {
        const Vector value{number(), number(), number()};
        return is_usable(value) ? value : Vector{};
    }
    Vector strength() {
        const float factor = byte() % 2 == 0 ? 1.0f : 1e9f;
        const Vector value{number() * factor, number() * factor, number() * factor};
        return is_strength(value) ? value : Vector{};
    }
    Rotation rotation() {
        if (byte() & 1) return {};
        const Rotation value{number(), number(), number(), number()};
        return is_usable(value) ? value : Rotation{};
    }
    float positive() {
        const float value = std::abs(number());
        return value <= 1e9f ? value : 0;
    }
};

ShapePtr make(Reader &in) {
    ShapeJob job;
    job.kind = static_cast<ShapeJob::Kind>(in.byte() % 4);
    job.materials.resize(1 + in.byte() % 2);
    job.materials[0].elasticity = in.number();
    if (!(job.materials[0].elasticity >= 0 && job.materials[0].elasticity <= 2) && in.byte() % 8 != 0) job.materials[0].elasticity = 0.5f;
    if (job.kind == ShapeJob::Kind::Sphere || job.kind == ShapeJob::Kind::Capsule) {
        job.radius = in.number();
        job.height = in.number();
    } else {
        const int count = in.byte() % 24 + (in.byte() % 16 == 0 ? 0 : 4);
        for (int i = 0; i < count * 3; ++i) job.points.push_back(in.number());
        if (job.kind == ShapeJob::Kind::Hulls) {
            if (count >= 8 && in.byte() % 2 == 0) job.counts = {count / 2, count - count / 2};
            else job.counts = {count};
        } else {
            for (int i = in.byte() % 24 * 3; i > 0; --i) job.triangles.push_back(in.byte() % (count + 1));
        }
    }
    const Built built = build(job);
    if ((built.shape == nullptr) == built.error.empty()) std::abort();
    if (built.shape != nullptr && !(built.shape->volume() >= 0 && std::isfinite(built.shape->radius()) && built.shape->size() > 0)) std::abort();
    return built.shape;
}

void check(const std::optional<Hit> &hit, const World &world) {
    if (!hit) return;
    if (!(hit->fraction >= 0 && hit->fraction <= 1 && hit->depth >= 0) || !world.find(hit->body)) std::abort();
    if (!std::isfinite(hit->normal.x + hit->normal.y + hit->normal.z + hit->position.x + hit->position.y + hit->position.z)) std::abort();
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *input, std::size_t size) {
    static Engine *engine = new Engine(0);
    Reader in{input, input + size};
    WorldSettings settings;
    settings.bodies = 24;
    const auto world = engine->open(settings);
    std::vector<ShapePtr> shapes;
    std::vector<Id> bodies{0};
    std::vector<State> states;
    std::vector<Id> portals{0};
    int steps = 0;
    while (!in.empty()) {
        const std::uint8_t what = in.byte() % 29;
        const Id body = bodies[in.byte() % bodies.size()];
        const ShapePtr shape = shapes.empty() ? nullptr : shapes[in.byte() % shapes.size()];
        const Filter filter{what % 2 == 0 ? ~0u : in.byte(), {body}};
        switch (what) {
        case 0:
        case 1:
            if (shapes.size() < 16) {
                if (ShapePtr made = make(in)) shapes.push_back(std::move(made));
            }
            break;
        case 2:
        case 3:
        case 4: {
            BodySettings next;
            next.shape = shape;
            next.kind = static_cast<Kind>(in.byte() % 3);
            next.position = in.vector();
            next.rotation = in.rotation();
            next.velocity = in.vector();
            next.spin = in.vector();
            next.mass = in.positive();
            next.layers = in.byte() % 4;
            next.mask = in.byte() % 4;
            next.group = in.byte() % 3;
            next.fast = in.byte() % 2 != 0;
            next.asleep = in.byte() % 4 == 0;
            if (const Id made = world->add(next)) bodies.push_back(made);
            break;
        }
        case 5: world->remove(body, in.byte() % 2 == 0); break;
        case 6:
        case 7: world->set(body, static_cast<Property>(in.byte() % 12), static_cast<double>(in.number())); break;
        case 8: world->set_shape(body, shape); break;
        case 9: world->place(body, in.vector(), in.rotation()); break;
        case 10: world->carry(body, in.vector(), in.rotation(), in.number()); break;
        case 11: world->set_velocity(body, in.vector()); break;
        case 12: world->set_spin(body, in.vector()); break;
        case 13: world->push(body, in.strength(), in.byte() % 2 == 0 ? std::nullopt : std::optional<Vector>(in.vector())); break;
        case 14: world->force(body, in.strength(), in.byte() % 2 == 0 ? std::nullopt : std::optional<Vector>(in.vector())); break;
        case 15: world->set_gravity(body, in.byte() % 2 == 0 ? std::nullopt : std::optional<Vector>(in.vector())); break;
        case 16: {
            Target target;
            target.position = in.vector();
            if (in.byte() % 2 == 0) target.rotation = in.rotation();
            target.max_speed = in.positive();
            target.max_spin = in.positive();
            target.max_force = in.positive();
            world->pull(body, target);
            break;
        }
        case 17:
            if (in.byte() % 2 == 0) {
                const Walk walk{in.vector(), in.byte() % 2 == 0 ? std::nullopt : std::optional<Vector>(in.vector()), in.positive(), in.vector()};
                if (world->follow(body, walk) != world->struck(body).has_value()) std::abort();
            } else if (in.byte() % 2 == 0) world->release(body);
            else if (in.byte() % 2 == 0) world->wake(body);
            else world->sleep(body);
            break;
        case 27: {
            PortalSettings next;
            for (int side = 0; side < 2; ++side) {
                next.position[side] = in.vector();
                next.rotation[side] = in.rotation();
            }
            next.width = in.number();
            next.height = in.number();
            if (portals.size() > 8) break;
            if (const Id made = world->open_portal(next)) portals.push_back(made);
            break;
        }
        case 28: world->close_portal(portals[in.byte() % portals.size()]); break;
        case 24: world->save(in.byte() % 8, 1 + in.byte() % 4); break;
        case 25: world->restore(in.byte() % 8); break;
        case 26: {
            const int number = in.byte() % 8;
            std::vector<State> known(in.byte() % 4);
            for (State &state : known) {
                state.body = bodies[in.byte() % bodies.size()];
                state.change = in.byte() % 4 == 0 ? State::Change::Slept : State::Change::Moved;
                state.position = in.vector();
                state.rotation = in.rotation();
                state.velocity = in.vector();
                state.spin = in.vector();
            }
            std::vector<State> heard;
            if (in.byte() % 2 == 0) {
                for (const Id id : bodies) {
                    if (const auto state = world->find(id); state && in.byte() % 2 == 0) heard.push_back(*state);
                }
            }
            world->correct(number, known, in.byte() % 2 == 0 ? 0 : in.positive(), heard);
            break;
        }
        case 18: world->tune(static_cast<Tuning>(in.byte() % 7), static_cast<double>(in.number())); break;
        case 19: check(world->ray(in.vector(), in.vector(), filter), *world); break;
        case 20:
            if (shape != nullptr) check(world->sweep(*shape, in.vector(), in.rotation(), in.vector(), filter), *world);
            else check(world->sweep_box(in.vector(), in.vector(), in.vector(), in.vector(), filter), *world);
            break;
        case 21:
            for (const Id id : shape != nullptr ? world->touching(*shape, in.vector(), in.rotation(), filter) : world->touching_box(in.vector(), in.vector(), filter)) {
                if (!world->find(id)) std::abort();
            }
            break;
        default:
            if (++steps > 40) break;
            world->step(what == 22 ? 1.0f / 66 : in.positive(), 1 + in.byte() % 3);
            world->moved(states);
            for (const State &state : states) {
                if (state.change != State::Change::Lost && (!is_usable(state.position) || !is_usable(state.rotation) || !is_usable(state.velocity) || !is_usable(state.spin))) std::abort();
            }
            for (const Crossing &crossing : world->crossings()) {
                if (!world->find(crossing.body) && std::none_of(states.begin(), states.end(), [&](const State &state) { return state.body == crossing.body; })) std::abort();
            }
            for (const Contact &contact : world->contacts()) {
                if (!std::isfinite(contact.speed + contact.position.x + contact.normal.x)) std::abort();
            }
        }
    }
    return 0;
}
