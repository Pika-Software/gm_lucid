// Tests of the physics without Lua. Usage: physics_test [name], physics_test --hash prints numbers that have to be the same on
// every computer, physics_test --bench
#include "../src/core/physics.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace lucid::physics;
using Clock = std::chrono::steady_clock;

namespace {

int failures = 0;

#define CHECK(condition)                                                  \
    do {                                                                  \
        if (!(condition)) {                                               \
            std::printf("  %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

#define CHECK_NEAR(value, wanted, most)                                                                                            \
    do {                                                                                                                           \
        const double got_ = (value), want_ = (wanted);                                                                             \
        if (!(std::abs(got_ - want_) <= (most))) {                                                                                 \
            std::printf("  %s:%d: %s is %g and not %g\n", __FILE__, __LINE__, #value, got_, want_);                                \
            ++failures;                                                                                                            \
        }                                                                                                                          \
    } while (0)

constexpr float kTick = 1.0f / 66;
constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();

void add_box(ShapeJob &job, Vector mins, Vector maxs, std::int32_t material = 0) {
    for (int i = 0; i < 8; ++i) {
        job.points.push_back(i & 1 ? maxs.x : mins.x);
        job.points.push_back(i & 2 ? maxs.y : mins.y);
        job.points.push_back(i & 4 ? maxs.z : mins.z);
    }
    job.counts.push_back(8);
    job.surfaces.push_back(material);
}

ShapePtr shape(const ShapeJob &job) {
    Built built = build(job);
    if (built.shape == nullptr) std::printf("  no shape: %s\n", built.error.c_str()), ++failures;
    return built.shape;
}

ShapePtr box(Vector mins, Vector maxs, Material material = {}) {
    ShapeJob job;
    job.materials = {material};
    add_box(job, mins, maxs);
    return shape(job);
}
ShapePtr cube(float half, Material material = {}) { return box({-half, -half, -half}, {half, half, half}, material); }

ShapePtr ball(float radius, Material material = {}) {
    ShapeJob job;
    job.kind = ShapeJob::Kind::Sphere;
    job.radius = radius;
    job.materials = {material};
    return shape(job);
}

// Two triangles that look up at z = 0.
ShapeJob ground(float half) {
    ShapeJob job;
    job.kind = ShapeJob::Kind::Mesh;
    job.points = {-half, -half, 0, half, -half, 0, half, half, 0, -half, half, 0};
    job.triangles = {0, 1, 2, 0, 2, 3};
    job.materials = {{}};
    return job;
}

BodySettings body(ShapePtr shape, Vector position, Kind kind = Kind::Dynamic) {
    BodySettings settings;
    settings.shape = std::move(shape);
    settings.position = position;
    settings.kind = kind;
    return settings;
}

struct Place {
    explicit Place(WorldSettings settings = {}, int threads = 0) : engine(threads), world(engine.open(settings)) {}
    // its top is at z = 0
    Id floor() { return world->add(body(box({-2000, -2000, -50}, {2000, 2000, 0}), {}, Kind::Static)); }
    void run(double seconds) {
        for (int i = 0; i < seconds * 66; ++i) {
            const Step step = world->step(kTick, 1);
            awake = step.awake;
            overflow = overflow || step.overflow;
            contacts.insert(contacts.end(), world->contacts().begin(), world->contacts().end());
            std::vector<State> states;
            world->moved(states);
            for (const State &state : states) last[state.body] = state;
        }
    }
    State at(Id id) { return world->find(id).value_or(State{}); }

    Engine engine;
    std::unique_ptr<World> world;
    std::uint32_t awake = 0;
    bool overflow = false;
    std::vector<Contact> contacts;
    std::map<Id, State> last;
};

// --- shapes

void shapes() {
    {
        ShapeJob job;
        job.materials = {{}};
        add_box(job, {0, 0, 0}, {10, 10, 10});
        add_box(job, {20, 0, 0}, {30, 10, 0});
        CHECK(build(job).shape == nullptr);
        job.lenient = true;
        const ShapePtr rest = shape(job);
        CHECK(rest != nullptr && std::abs(rest->volume() - 1000) < 1);
        job.counts = {8};
        job.surfaces = {0};
        job.points.erase(job.points.begin(), job.points.begin() + 24);
        CHECK(build(job).shape == nullptr);
    }
    CHECK_NEAR(cube(16)->volume(), 32 * 32 * 32, 5);
    CHECK_NEAR(cube(16)->radius(), 16 * std::sqrt(3.0), 0.01);
    CHECK_NEAR(ball(10)->volume(), 4.0 / 3 * 3.14159265 * 1000, 1);
    CHECK(cube(16)->solid());
    CHECK(cube(16)->size() > 50);

    ShapeJob capsule;
    capsule.kind = ShapeJob::Kind::Capsule;
    capsule.radius = 16;
    capsule.height = 72;
    capsule.materials = {{}};
    Place place;
    const Id standing = place.world->add(body(shape(capsule), {0, 0, 0}, Kind::Static));
    const auto top = place.world->ray({0, 0, 100}, {0, 0, -200}, {});
    CHECK(top && top->body == standing);
    if (top) CHECK_NEAR(top->position.z, 36, 0.01);
    const auto side = place.world->ray({100, 0, 0}, {-200, 0, 0}, {});
    if (side) CHECK_NEAR(side->position.x, 16, 0.01);
    CHECK(side.has_value());
    capsule.height = 32;  // is a ball
    CHECK_NEAR(shape(capsule)->volume(), ball(16)->volume(), 1);

    // a tetrahedron
    ShapeJob tetra;
    tetra.points = {0, 0, 0, 30, 0, 0, 0, 30, 0, 0, 0, 30};
    tetra.counts = {4};
    tetra.materials = {{}};
    CHECK_NEAR(shape(tetra)->volume(), 30 * 30 * 30 / 6.0, 200);

    ShapeJob two;
    two.materials = {{}};
    add_box(two, {0, 0, 0}, {10, 10, 10});
    add_box(two, {20, 0, 0}, {30, 10, 10});
    CHECK_NEAR(shape(two)->volume(), 2000, 1);

    // a turned box is a hull
    ShapeJob turned;
    turned.materials = {{}};
    const float d = 10 * std::sqrt(2.0f);
    for (const float z : {-10.0f, 10.0f}) {
        for (const auto &[x, y] : {std::pair{d, 0.0f}, {0.0f, d}, {-d, 0.0f}, {0.0f, -d}}) turned.points.insert(turned.points.end(), {x, y, z});
    }
    turned.counts = {8};
    CHECK_NEAR(shape(turned)->volume(), 8000, 80);

    const auto fails = [](ShapeJob job, const char *what) {
        const Built built = build(job);
        if (built.shape != nullptr || built.error.empty()) std::printf("  %s was built\n", what), ++failures;
    };
    fails({}, "nothing");
    ShapeJob job = tetra;
    job.materials.clear();
    fails(job, "without a material");
    job = tetra;
    job.points[4] = kNaN;
    fails(job, "NaN");
    job = tetra;
    job.points[4] = 1e9f;
    fails(job, "far away");
    job = tetra;
    job.points[11] = 0;
    fails(job, "flat");
    job = tetra;
    job.counts = {5};
    fails(job, "missing corners");
    job = tetra;
    job.counts = {3};
    fails(job, "three corners");
    job = tetra;
    job.counts = {-1};
    fails(job, "negative count");
    job = tetra;
    job.surfaces = {1};
    fails(job, "unknown material");
    job = tetra;
    job.points.pop_back();
    fails(job, "half a corner");
    job = tetra;
    std::fill(job.points.begin(), job.points.end(), 5.0f);
    fails(job, "a single point");
    job = ground(100);
    job.triangles[3] = 4;
    fails(job, "unknown corner");
    job = ground(100);
    job.triangles[3] = -1;
    fails(job, "negative corner");
    job = ground(100);
    job.materials.resize(33);
    fails(job, "33 materials");
    job = ground(100);
    job.triangles = {0, 0, 1};
    fails(job, "a line as triangle");
    job = capsule;
    job.height = 10;
    fails(job, "short capsule");
    job.kind = ShapeJob::Kind::Sphere;
    job.radius = kNaN;
    fails(job, "NaN as radius");
    job = tetra;
    job.materials[0].density = 0;
    fails(job, "no density");
}

// --- movement

void fall() {
    Place place;
    const Id floor = place.floor();
    const Id crate = place.world->add(body(cube(16), {0, 0, 200}));
    CHECK(floor != 0 && crate != 0 && place.world->bodies() == 2);
    CHECK_NEAR(place.world->mass(crate), 32 * 32 * 32 * 2000 / 61023.7, 0.5);
    CHECK(place.world->mass(floor) == 0);
    place.run(0.5);
    // 1/2 g t²
    CHECK_NEAR(place.at(crate).position.z, 200 - 300 * 0.25, 8);
    CHECK_NEAR(place.at(crate).velocity.z, -300, 12);
    CHECK(place.last[crate].change == State::Change::Moved && place.awake == 1);
    place.run(3);
    CHECK_NEAR(place.at(crate).position.z, 16, 0.9);
    CHECK(place.awake == 0 && place.last[crate].change == State::Change::Slept);
    CHECK(place.contacts.size() >= 1);
    if (!place.contacts.empty()) {
        const Contact &hit = place.contacts[0];
        CHECK(std::min(hit.first, hit.second) == std::min(floor, crate) && std::max(hit.first, hit.second) == std::max(floor, crate));
        CHECK_NEAR(hit.speed, std::sqrt(2 * 600 * 184), 15);
        CHECK_NEAR(hit.normal.z, hit.first == crate ? 1 : -1, 0.01);
        CHECK_NEAR(hit.position.z, 0, 4);
    }
    std::vector<State> states;
    place.world->step(kTick, 1);
    place.world->moved(states);
    CHECK(states.empty());

    // the floor goes away: it falls again
    CHECK(place.world->remove(floor));
    CHECK(!place.world->remove(floor) && !place.world->find(floor));
    place.run(0.5);
    CHECK(place.at(crate).position.z < 0);
}

void tower() {
    Place place;
    place.floor();
    std::vector<Id> crates;
    const ShapePtr crate = cube(16);
    for (int i = 0; i < 10; ++i) crates.push_back(place.world->add(body(crate, {0, 0, 16.0f + 32 * static_cast<float>(i)})));
    place.run(5);
    for (std::size_t i = 0; i < crates.size(); ++i) {
        const State state = place.at(crates[i]);
        CHECK_NEAR(state.position.z, 16 + 32 * static_cast<double>(i), 5);
        CHECK_NEAR(std::hypot(state.position.x, state.position.y), 0, 3);
    }
    // the lowest one goes away from below the others that sleep
    for (const Id id : crates) place.world->sleep(id);
    const float before = place.at(crates[9]).position.z;
    place.world->remove(crates[0]);
    place.run(2);
    CHECK_NEAR(place.at(crates[9]).position.z, before - 32, 6);
}

void velocity() {
    Place place;
    WorldSettings empty;
    empty.gravity = {};
    const auto world = place.engine.open(empty);
    BodySettings settings = body(cube(10), {});
    settings.velocity = {100, 0, 0};
    settings.damping = settings.turn_damping = 0;
    const Id a = world->add(settings);
    for (int i = 0; i < 66; ++i) world->step(kTick, 2);
    CHECK_NEAR(world->find(a)->position.x, 100, 0.1);
    CHECK(world->set_spin(a, {0, 0, 1}));
    CHECK(world->set_velocity(a, {0, 50, 0}));
    CHECK_NEAR(world->find(a)->velocity.y, 50, 0.01);
    for (int i = 0; i < 66; ++i) world->step(kTick, 1);
    const State state = *world->find(a);
    CHECK_NEAR(2 * std::atan2(state.rotation.z, state.rotation.w), 1, 0.01);
    CHECK_NEAR(state.position.y, 50, 0.1);

    world->set_velocity(a, {});
    world->set_spin(a, {});
    const float mass = world->mass(a);
    CHECK(world->push(a, {0, 0, mass * 30}, std::nullopt));
    CHECK_NEAR(world->find(a)->velocity.z, 30, 0.01);
    CHECK_NEAR(world->find(a)->spin.y, 0, 0.001);
    CHECK(world->push(a, {0, 0, mass * 30}, Vector{state.position.x + 10, state.position.y, state.position.z}));
    CHECK(world->find(a)->spin.y < -0.1f);
    world->set_velocity(a, {});
    world->set_spin(a, {});
    // a force for one step
    CHECK(world->force(a, {mass * 660, 0, 0}, std::nullopt));
    world->step(kTick, 4);
    CHECK_NEAR(world->find(a)->velocity.x, 10, 0.05);
    world->step(kTick, 4);
    CHECK_NEAR(world->find(a)->velocity.x, 10, 0.05);
    // limits
    CHECK(world->push(a, {1e12f, 1e12f, 0}, Vector{3e6f, 0, -3e6f}));
    CHECK(world->force(a, {1e12f, 1e12f, 0}, Vector{3e6f, 0, -3e6f}));
    world->step(kTick, 1);
    CHECK_NEAR(std::hypot(world->find(a)->velocity.x, world->find(a)->velocity.y), 4000, 1);
    CHECK(is_strength({1e12f, 0, -1e12f}) && !is_strength({1e13f, 0, 0}) && !is_strength({0, kNaN, 0}));
    CHECK(world->set_velocity(a, {1e6f, 0, 0}));
    CHECK_NEAR(world->find(a)->velocity.x, 4000, 1);
    CHECK(world->set(a, Property::MaxSpeed, 100));
    CHECK_NEAR(world->find(a)->velocity.x, 100, 1);
    CHECK(world->set(a, Property::Mass, 7));
    CHECK_NEAR(world->mass(a), 7, 0.001);
}

void gravity() {
    Place place;
    const Id a = place.world->add(body(cube(10), {0, 0, 1000}));
    const Id b = place.world->add(body(cube(10), {100, 0, 1000}));
    CHECK(place.world->set_gravity(b, Vector{600, 0, 0}));
    place.run(0.5);
    CHECK_NEAR(place.at(b).position.z, 1000, 0.1);
    CHECK_NEAR(place.at(b).velocity.x, 300, 12);
    CHECK_NEAR(place.at(a).velocity.x, 0, 0.1);
    CHECK(place.world->set_gravity(b, std::nullopt));
    place.run(0.5);
    CHECK_NEAR(place.at(b).velocity.z, -300, 12);
    place.world->tune(Tuning::GravityZ, 0);
    place.world->set_velocity(a, {});
    place.run(0.5);
    CHECK_NEAR(place.at(a).velocity.z, 0, 0.1);
}

// Hanging in the air is not resting, however weak the gravity is. Without any it is.
void weak_gravity() {
    Place place;
    place.floor();
    const Id slow = place.world->add(body(cube(16), {0, 0, 200})), still = place.world->add(body(cube(16), {100, 0, 200}));
    CHECK(place.world->set_gravity(slow, Vector{0, 0, -3}) && place.world->set_gravity(still, Vector{}));
    place.run(3);
    CHECK_NEAR(place.at(slow).velocity.z, -9, 1);
    CHECK_NEAR(place.at(still).position.z, 200, 0.001);
    CHECK(place.awake == 1);
    place.run(12);
    CHECK_NEAR(place.at(slow).position.z, 16, 0.5);
    CHECK(place.awake == 0);
}

// A force against the movement, like air: what it slows down can rest, together with all it touches. A weak push that makes it faster can not.
void braking() {
    Place place;
    place.floor();
    std::vector<Id> crates;
    const ShapePtr crate = cube(20);
    for (int i = 0; i < 8; ++i) crates.push_back(place.world->add(body(crate, {0, 41.0f * static_cast<float>(i), 20})));
    const Id rolling = place.world->add(body(ball(24), {0, 100, 64.5f}));
    place.world->set_velocity(rolling, {0, 20, 0});
    const float mass = static_cast<float>(place.world->mass(rolling));
    for (int i = 0; i < 66 * 10; ++i) {
        const State state = place.at(rolling);
        const Vector &speed = state.velocity;
        if (speed.x != 0 || speed.y != 0) place.world->force(rolling, {-1.5f * mass * speed.x, -1.5f * mass * speed.y, 0}, std::nullopt);
        place.run(1.0 / 66);
    }
    CHECK(place.at(rolling).position.z > 60);
    CHECK(place.awake == 0);

    place.world->tune(Tuning::GravityZ, 0);
    const Id slow = place.world->add(body(crate, {0, 0, 500}));
    const float slow_mass = static_cast<float>(place.world->mass(slow));
    for (int i = 0; i < 66 * 3; ++i) {
        place.world->force(slow, {3 * slow_mass, 0, 0}, std::nullopt);
        place.run(1.0 / 66);
    }
    CHECK_NEAR(place.at(slow).velocity.x, 9, 1);
}

void lift() {
    Place place;
    place.floor();
    const Id plate = place.world->add(body(box({-50, -50, -5}, {50, 50, 5}), {0, 0, 5}, Kind::Kinematic));
    const Id crate = place.world->add(body(cube(10), {20, 0, 20}));
    place.run(2);
    CHECK(place.awake == 0);
    CHECK(place.world->carry(plate, {0, 100, 205}, {}, 2));
    CHECK(!place.world->carry(crate, {}, {}, 2));
    place.run(1);
    CHECK_NEAR(place.at(plate).position.z, 105, 5);
    CHECK_NEAR(place.at(plate).velocity.z, 100, 1);
    CHECK_NEAR(place.at(crate).position.z, 120, 6);
    CHECK_NEAR(place.at(crate).position.y, 50, 6);
    place.run(1.1);
    CHECK_NEAR(place.at(plate).position.z, 205, 0.01);
    CHECK_NEAR(place.at(plate).position.y, 100, 0.01);
    CHECK_NEAR(place.at(plate).velocity.z, 0, 0.001);
    place.run(2);
    CHECK_NEAR(place.at(plate).position.z, 205, 0.01);
    CHECK_NEAR(place.at(crate).position.z, 220, 1);
    CHECK_NEAR(place.at(crate).position.x, 20, 2);
    // it stops with it
    CHECK_NEAR(place.at(crate).position.y, 100, 0.5);
    CHECK(place.awake == 0);
    // in the next step
    CHECK(place.world->carry(plate, {0, 100, 200}, {}, 0));
    place.run(0.05);
    CHECK_NEAR(place.at(plate).position.z, 200, 0.01);
    // away from below
    CHECK(place.world->place(plate, {500, 0, 5}, {}));
    place.run(2);
    CHECK_NEAR(place.at(crate).position.z, 10, 1);
}

// A floor that could move does not wake everybody when one of them goes.
void far_away() {
    Place place;
    place.world->add(body(box({-1000, -1000, -5}, {1000, 1000, 0}), {0, 0, 0}, Kind::Kinematic));
    const Id gone = place.world->add(body(cube(16), {-300, 0, 16}));
    place.world->add(body(cube(16), {300, 0, 16}));
    const Id below = place.world->add(body(cube(16), {0, 0, 16})), above = place.world->add(body(cube(16), {0, 0, 48}));
    place.run(3);
    CHECK(place.awake == 0);
    CHECK(place.world->remove(gone));
    place.run(0.1);
    CHECK(place.awake == 0);
    CHECK(place.world->remove(below));
    place.run(3);
    CHECK_NEAR(place.at(above).position.z, 16, 0.5);
}

// What lies on something that moves stays at its place on it: stacks, sudden starts and stops, turns.
void ride() {
    Place place;
    place.floor();
    const Vector start{0, 0, 105};
    const Id plate = place.world->add(body(box({-100, -100, -5}, {100, 100, 5}), start, Kind::Kinematic));
    std::vector<Id> stack;
    for (int i = 0; i < 4; ++i) stack.push_back(place.world->add(body(cube(16), {40, 0, 126.2f + static_cast<float>(i) * 32})));
    const Id round = place.world->add(body(ball(10), {-50, 20, 120}));
    const Id beside = place.world->add(body(cube(16), {150, 0, 16}));
    place.run(3);
    std::vector<Vector> rests;
    for (const Id id : stack) rests.push_back(place.at(id).position);
    const Vector round_rest = place.at(round).position, beside_rest = place.at(beside).position;

    // every: 1 moves in each step, 3 in each third one
    const auto leg = [&](int every, Vector from, Vector way) {
        float worst = 0;
        for (int i = 1; i <= 60; ++i) {
            const float part = static_cast<float>((i - 1) / every + 1) / static_cast<float>(60 / every);
            const Vector at{from.x + way.x * part, from.y + way.y * part, from.z + way.z * part};
            if ((i - 1) % every == 0) place.world->carry(plate, {start.x + at.x, start.y + at.y, start.z + at.z}, {}, 0);
            place.world->step(kTick, 1);
            for (std::size_t k = 0; k < stack.size(); ++k) {
                const Vector now = place.at(stack[k]).position;
                worst = std::max({worst, std::abs(now.x - rests[k].x - at.x), std::abs(now.y - rests[k].y - at.y), std::abs(now.z - rests[k].z - at.z)});
            }
        }
        return worst;
    };
    CHECK_NEAR(leg(1, {}, {120, 60, 0}), 0, 0.5);
    CHECK_NEAR(leg(3, {120, 60, 0}, {-120, -60, 0}), 0, 0.5);
    CHECK_NEAR(leg(1, {}, {0, 0, 120}), 0, 0.5);
    CHECK_NEAR(leg(1, {0, 0, 120}, {0, 0, -120}), 0, 0.5);
    const Vector now = place.at(round).position;
    CHECK_NEAR(now.x, round_rest.x, 15);
    CHECK_NEAR(now.y, round_rest.y, 15);
    CHECK_NEAR(place.at(beside).position.x, beside_rest.x, 0.01);
    place.world->remove(round);

    // ten times around
    const auto angle = [](double turn) { return Rotation{0, 0, static_cast<float>(std::sin(turn / 2)), static_cast<float>(std::cos(turn / 2))}; };
    constexpr double kPi = 3.14159265358979;
    for (int i = 1; i <= 600; ++i) {
        place.world->carry(plate, start, angle(i * kPi / 30), 0);
        place.world->step(kTick, 1);
    }
    place.run(1);
    for (std::size_t k = 0; k < stack.size(); ++k) {
        CHECK_NEAR(place.at(stack[k]).position.x, rests[k].x, 1);
        CHECK_NEAR(place.at(stack[k]).position.y, rests[k].y, 1);
        CHECK(std::abs(place.at(stack[k]).rotation.w) > 0.999f);
    }
    place.run(2);
    CHECK(place.awake == 0);
}

// Drag does not leave a ball behind that nothing else holds, however the plate moves.
void ride_drag() {
    for (const int every : {1, 3}) {
        Place place;
        const Id plate = place.world->add(body(box({-100, -100, -5}, {100, 100, 5}), {0, 0, 0}, Kind::Kinematic));
        BodySettings options = body(ball(10), {0, 0, 15});
        options.damping = options.turn_damping = 0.05f;
        const Id round = place.world->add(options);
        place.run(1);
        const float rest = place.at(round).position.x;
        for (int i = 0; i < 270; ++i) {
            if (i % every == 0) place.world->carry(plate, {static_cast<float>(i + every), 0, 0}, {}, 0);
            place.world->step(kTick, 1);
        }
        CHECK_NEAR(place.at(round).position.x, rest + 270, 0.5);
        place.run(1);
        CHECK_NEAR(place.at(round).position.x, rest + 270, 0.5);
    }
}

// A wall holds it back, and it does not jump off when the plate stops. Without the plate it flies on.
void ride_ends() {
    Place place;
    place.floor();
    place.world->add(body(box({-8, -100, 0}, {8, 100, 200}), {100, 0, 0}, Kind::Static));
    const Id plate = place.world->add(body(box({-60, -60, -5}, {60, 60, 5}), {0, 0, 25}, Kind::Kinematic));
    const Id crate = place.world->add(body(cube(16), {30, 0, 46}));
    place.run(2);
    float fastest = 0;
    for (int i = 1; i <= 100; ++i) {
        place.world->carry(plate, {static_cast<float>(std::min(i, 70)), 0, 25}, {}, 0);
        place.world->step(kTick, 1);
        fastest = std::max(fastest, std::abs(place.at(crate).velocity.x));
    }
    CHECK_NEAR(place.at(crate).position.x, 76, 1);
    CHECK(fastest < 80);
    place.run(1);
    CHECK(place.awake == 0);

    for (int i = 1; i <= 30; ++i) {
        place.world->carry(plate, {static_cast<float>(70 - 3 * i), 0, 25}, {}, 0);
        place.world->step(kTick, 1);
    }
    CHECK_NEAR(place.at(crate).position.x, -14, 1);
    place.world->remove(plate);
    place.run(0.2);
    CHECK_NEAR(place.at(crate).velocity.x, -198, 5);
}

// Somebody who walks along x like code would do it: something solid stops them, and they are carried by nothing.
struct Walker {
    Place &place;
    Id body = 0;
    Vector at{};
    float speed = 0;
    float force = 40000;

    Walker(Place &in, Vector start, float bottom = 4) : place(in), at(start) {
        // the friction of the surface `player`
        BodySettings settings = ::body(box({-16, -16, bottom}, {16, 16, 72.5f}, {0, 0.5f, 0.25f, 2000}), start);
        settings.mass = 80;
        settings.layers = 4;
        settings.mask = 1;
        settings.damping = 0;
        body = place.world->add(settings);
    }
    // one step with the speed the legs want to have
    Vector step(float wish, int parts = 1) {
        const float way = wish * kTick;
        const auto hit = place.world->sweep_box({-16, -16, 18}, {16, 16, 72}, at, {way + 0.5f, 0, 0}, {~0u, {body}});
        const float free = hit ? std::max(hit->fraction * (way + 0.5f) - 0.05f, 0.0f) : way;
        at.x += std::min(free, way);
        place.world->follow(body, {at, free < way ? std::optional<Vector>({wish, 0, 0}) : std::nullopt, force});
        place.world->step(kTick, parts);
        return *place.world->struck(body);
    }
};

// The body of a walker is where they are, also when they start, stop and jump at once. Nothing strikes it.
void follow_free() {
    for (const int parts : {1, 3}) {
        Place place;
        Walker walker(place, {0, 0, 0});
        for (int i = 0; i < 60; ++i) {
            const Vector struck = walker.step(i < 20 ? 200.0f : i < 40 ? 0.0f : -400.0f, parts);
            if (i == 30) walker.at.z += 4;
            if (i == 50) walker.at.z -= 9;
            const State state = place.at(walker.body);
            if (i != 30 && i != 50) CHECK_NEAR(state.position.z, walker.at.z, 0.1);
            CHECK_NEAR(state.position.x, walker.at.x, 0.1);
            CHECK(std::abs(struck.x) < 0.1f && std::abs(struck.z) < 0.1f);
        }
        CHECK(place.world->set(walker.body, Property::Frozen, 1) && !place.world->struck(walker.body) && !place.world->follow(walker.body, {}));
        CHECK(place.world->set(walker.body, Property::Frozen, 0) && place.world->struck(walker.body));
        CHECK(!place.world->struck(0) && place.world->release(walker.body) && !place.world->struck(walker.body));
        place.run(1);
        CHECK(place.at(walker.body).position.z < -100);
    }
}

// The masses decide how fast something gets, the strength what is too heavy.
void follow_push() {
    const auto pushed = [](float mass, float side, float force) {
        Place place;
        place.floor();
        Walker walker(place, {0, 0, 0});
        walker.force = force;
        BodySettings settings = body(cube(20), {60, side, 20});
        settings.mass = mass;
        const Id crate = place.world->add(settings);
        place.run(1);
        for (int i = 0; i < 66; ++i) walker.step(200);
        const State state = place.at(crate);
        std::printf("  %4.0f kg, %2.0f beside: %6.1f units, %5.1f units/s, turned %.2f, walker %.1f behind\n", mass, side, state.position.x - 60, state.velocity.x, std::abs(state.rotation.z), state.position.x - 36 - walker.at.x);
        return state;
    };
    const float light = pushed(10, 0, 40000).position.x, middle = pushed(50, 0, 40000).position.x, heavy = pushed(500, 0, 40000).position.x;
    CHECK(light > middle + 1);
    CHECK(middle > 60 + 60);
    // the run into it moves it a bit, then the legs are too weak
    CHECK(heavy < 60 + 3);
    CHECK(pushed(500, 0, 2000000).position.x > 60 + 60);
    // not at its middle
    CHECK(std::abs(pushed(50, 24, 40000).rotation.z) > 0.03f);
    CHECK(std::abs(pushed(50, 0, 40000).rotation.z) < 0.02f);
}

// It holds what falls on its head, and feels what is thrown at it.
void follow_struck() {
    Place place;
    Walker walker(place, {0, 0, 0});
    BodySettings settings = body(cube(16), {0, 0, 100});
    settings.mass = 300;
    const Id crate = place.world->add(settings);
    for (int i = 0; i < 100; ++i) walker.step(0);
    CHECK_NEAR(place.at(crate).position.z, 72.5 + 16, 0.5);
    CHECK_NEAR(place.at(walker.body).position.z, 0, 1);
    place.world->remove(crate);

    settings.position = {-60, 0, 45};
    settings.mass = 40;
    settings.velocity = {400, 0, 0};
    const Id thrown = place.world->add(settings);
    float most = 0;
    for (int i = 0; i < 20; ++i) most = std::max(most, walker.step(0).x);
    // without any bounce it is 400 * 40 / 120
    CHECK(most > 130 && most < 270);
    CHECK(place.at(thrown).velocity.x < 140);
    // back at the walker, who did not move
    for (int i = 0; i < 60; ++i) walker.step(0);
    CHECK_NEAR(place.at(walker.body).position.x, 0, 0.5);
}

// A walker who flies away with a hit and brakes on the ground keeps their body, so nothing gets through them.
void follow_taken() {
    for (const float speed : {300.0f, 800.0f, 1500.0f}) {
        Place place;
        Walker walker(place, {0, 0, 0});
        walker.step(0);
        BodySettings settings = body(cube(16), {-60 - speed / 10, 0, 45});
        settings.mass = 50;
        settings.velocity = {speed, 0, 0};
        const Id crate = place.world->add(settings);
        CHECK(place.world->set_gravity(crate, Vector{0, 0, 0}));
        float velocity = 0, taken = 0;
        for (int i = 0; i < 100; ++i) {
            velocity *= 0.88f;
            walker.at.x += velocity * kTick;
            place.world->follow(walker.body, {walker.at, std::nullopt, walker.force, {taken, 0, 0}});
            place.world->step(kTick, 1);
            const float own = place.at(walker.body).position.x, struck = place.world->struck(walker.body)->x;
            CHECK_NEAR(own, walker.at.x, 12);
            CHECK(place.at(crate).position.x < own - 30);
            taken = struck > 20 || own - walker.at.x > 1 ? struck : 0;
            velocity += taken;
        }
        CHECK(walker.at.x > speed / 50 && walker.at.x < speed / 4);
    }
}

// Parked bodies are walls and wake nobody, also when they are let go.
void parked() {
    Place place;
    place.floor();
    const Id low = place.world->add(body(cube(16), {0, 0, 16})), high = place.world->add(body(cube(16), {0, 0, 48}));
    const Id plate = place.world->add(body(box({-50, -50, -1}, {50, 50, 0}), {500, 0, 0}, Kind::Static));
    place.run(3);
    CHECK(place.awake == 0);
    CHECK(place.world->set(low, Property::Parked, 1) && !place.world->set_velocity(low, {0, 0, 100}));
    CHECK(place.world->remove(plate, true));
    place.run(0.1);
    CHECK(place.awake == 0);
    CHECK(place.world->set(low, Property::Parked, 0));
    place.run(0.1);
    CHECK(place.awake == 0);
    CHECK(place.world->set_velocity(high, {200, 0, 0}));
    place.run(0.1);
    CHECK(place.awake >= 1);
    place.run(4);
    CHECK_NEAR(place.at(high).position.z, 16, 1);
    CHECK_NEAR(place.at(low).position.z, 16, 1);
}

void pull() {
    Place place;
    place.floor();
    const Id crate = place.world->add(body(cube(10), {0, 0, 10}));
    Target target;
    target.position = {100, 0, 100};
    target.rotation = Rotation{0, 0, std::sqrt(0.5f), std::sqrt(0.5f)};
    CHECK(place.world->pull(crate, target));
    float most = 0;
    for (int i = 0; i < 132; ++i) {
        place.run(0.01);
        most = std::max(most, place.at(crate).position.x);
    }
    CHECK_NEAR(place.at(crate).position.x, 100, 0.2);
    CHECK_NEAR(place.at(crate).position.z, 100, 0.2);
    CHECK_NEAR(place.at(crate).rotation.z, std::sqrt(0.5), 0.01);
    CHECK(most < 101);
    // it is allowed to rest in the air
    place.run(2);
    CHECK(place.awake == 0);
    CHECK_NEAR(place.at(crate).position.z, 100, 0.5);
    CHECK(place.world->release(crate));
    CHECK(!place.world->release(crate));
    place.run(2);
    CHECK_NEAR(place.at(crate).position.z, 10, 1);
    // less than its weight does not lift it, more does
    target.max_force = place.world->mass(crate) * 500;
    CHECK(place.world->pull(crate, target));
    place.run(1);
    CHECK(place.at(crate).position.z < 15);
    target.max_force = place.world->mass(crate) * 1200;
    CHECK(place.world->pull(crate, target));
    place.run(3);
    CHECK_NEAR(place.at(crate).position.z, 100, 0.5);
}

void properties() {
    Place place;
    const Id floor = place.floor();
    const Id crate = place.world->add(body(cube(10), {0, 0, 10}));
    CHECK(!place.world->set(floor, Property::Mass, 5) && !place.world->set(floor, Property::Damping, 5) && !place.world->set(floor, Property::Frozen, 1));
    CHECK(!place.world->set(crate, Property::Mass, std::numeric_limits<double>::quiet_NaN()));
    CHECK(!place.world->set(12345, Property::Mass, 1) && !place.world->set(0, Property::Mass, 1));
    CHECK(find_property("turn_damping") == Property::TurnDamping && !find_property("x"));
    CHECK(find_tuning("hit_speed") == Tuning::HitSpeed && !find_tuning(""));

    // ice
    place.run(1);
    place.world->set_velocity(crate, {200, 0, 0});
    place.run(2);
    const float rough = place.at(crate).position.x;
    CHECK(rough < 60 && rough > 10);
    CHECK(place.world->set(floor, Property::Friction, 0));
    place.world->set_velocity(crate, {200, 0, 0});
    place.run(2);
    CHECK(place.at(crate).position.x > rough + 300);

    // frozen in the air, others stand on it
    CHECK(place.world->place(crate, {0, 0, 100}, {}));
    CHECK(place.world->set(crate, Property::Frozen, 1));
    const Id rider = place.world->add(body(cube(5), {0, 0, 120}));
    place.run(2);
    CHECK_NEAR(place.at(crate).position.z, 100, 0.01);
    CHECK_NEAR(place.at(rider).position.z, 115, 0.5);
    CHECK(!place.world->set_velocity(crate, {0, 0, 1}) && !place.world->pull(crate, {}) && !place.world->push(crate, {1, 0, 0}, std::nullopt));
    CHECK(place.world->set(crate, Property::Frozen, 1));
    CHECK(place.world->set(crate, Property::Frozen, 0));
    place.run(2);
    CHECK(place.at(crate).position.z < 12);

    // another shape
    const float mass = place.world->mass(crate);
    CHECK(place.world->set_shape(crate, cube(20)));
    CHECK_NEAR(place.world->mass(crate), mass, 0.01);
    CHECK(!place.world->set_shape(crate, shape(ground(10))));
    CHECK(!place.world->set_shape(crate, nullptr));
    place.run(2);
    CHECK_NEAR(place.at(crate).position.z, 20, 1);
}

void bounce() {
    Place place;
    Material rubber;
    rubber.elasticity = 1;
    ShapeJob job = ground(500);
    job.materials = {rubber};
    place.world->add(body(shape(job), {}, Kind::Static));
    BodySettings settings = body(ball(10, rubber), {0, 0, 110});
    settings.damping = 0;
    const Id jumps = place.world->add(settings);
    const Id lies = place.world->add(body(ball(10), {100, 0, 110}));
    float highest = 0, other = 0;
    for (int i = 0; i < 100; ++i) {
        place.run(0.01);
        if (i > 45) highest = std::max(highest, place.at(jumps).position.z), other = std::max(other, place.at(lies).position.z);
    }
    CHECK_NEAR(highest, 110, 8);
    CHECK(other < 30);
}

void fast() {
    Place place;
    WorldSettings empty;
    empty.gravity = {};
    const auto world = place.engine.open(empty);
    world->add(body(box({0, -100, -100}, {1, 100, 100}), {500, 0, 0}, Kind::Static));
    BodySettings settings = body(ball(2), {});
    settings.velocity = {4000, 0, 0};
    const Id stopped = world->add(settings);
    settings.position = {0, 50, 0};
    settings.fast = false;
    const Id through = world->add(settings);
    for (int i = 0; i < 30; ++i) world->step(kTick, 1);
    CHECK(world->find(stopped)->position.x < 500);
    CHECK(world->find(through)->position.x > 600);
}

// --- who meets whom

void layers() {
    Place place;
    BodySettings floor = body(box({-500, -500, -10}, {500, 500, 0}), {}, Kind::Static);
    floor.layers = 2;
    place.world->add(floor);
    BodySettings settings = body(cube(10), {0, 0, 50});
    settings.mask = 2;
    const Id stands = place.world->add(settings);
    settings.position = {100, 0, 50};
    settings.mask = 1;
    const Id falls = place.world->add(settings);
    settings.mask = ~0u;
    settings.position = {200, 0, 50};
    settings.group = 7;
    const Id lower = place.world->add(settings);
    settings.position.z = 100;
    const Id upper = place.world->add(settings);
    place.run(3);
    CHECK_NEAR(place.at(stands).position.z, 10, 1);
    CHECK(place.at(falls).position.z < -100);
    CHECK_NEAR(place.at(lower).position.z, 10, 1);
    CHECK_NEAR(place.at(upper).position.z, 10, 1);
    CHECK(place.world->set(upper, Property::Group, 0));
    place.run(1);
    CHECK(std::hypot(place.at(upper).position.z - place.at(lower).position.z, place.at(upper).position.x - place.at(lower).position.x) > 15);
}

// --- queries

void rays() {
    Place place;
    ShapeJob job;
    Material wood, stone;
    wood.id = 11;
    stone.id = 0xFFFFFFFF;
    job.materials = {wood, stone};
    add_box(job, {-10, -10, -10}, {10, 10, 10}, 1);
    add_box(job, {30, -10, -10}, {50, 10, 10}, 0);
    BodySettings settings = body(shape(job), {100, 0, 0}, Kind::Static);
    settings.contents = 4;
    const Id two = place.world->add(settings);
    auto hit = place.world->ray({0, 0, 0}, {200, 0, 0}, {});
    CHECK(hit && hit->body == two && hit->part == 0 && hit->material == 0xFFFFFFFF);
    if (hit) {
        CHECK_NEAR(hit->fraction, 0.45, 0.0001);
        CHECK_NEAR(hit->position.x, 90, 0.01);
        CHECK_NEAR(hit->normal.x, -1, 0.001);
    }
    hit = place.world->ray({300, 0, 0}, {-300, 0, 0}, {});
    CHECK(hit && hit->part == 1 && hit->material == 11);
    if (hit) CHECK_NEAR(hit->position.x, 150, 0.01);
    CHECK(!place.world->ray({0, 0, 0}, {80, 0, 0}, {}));
    CHECK(!place.world->ray({0, 20, 0}, {200, 0, 0}, {}));
    CHECK(!place.world->ray({0, 0, 0}, {200, 0, 0}, {.mask = 3}));
    CHECK(place.world->ray({0, 0, 0}, {200, 0, 0}, {.mask = 6}).has_value());
    CHECK(!place.world->ray({0, 0, 0}, {200, 0, 0}, {.ignored = {two}}));
    place.world->set(two, Property::Contents, 1);
    CHECK(place.world->ray({0, 0, 0}, {200, 0, 0}, {.mask = 3}).has_value());
    // from inside
    hit = place.world->ray({100, 0, 0}, {200, 0, 0}, {});
    CHECK(hit && hit->fraction == 0);

    // a turned mesh: which triangle, from above only
    ShapeJob mesh = ground(100);
    mesh.materials = {wood, stone};
    mesh.surfaces = {0, 1};
    BodySettings wall = body(shape(mesh), {0, 500, 0}, Kind::Static);
    wall.rotation = {std::sqrt(0.5f), 0, 0, std::sqrt(0.5f)};  // up becomes -y
    const Id mesh_body = place.world->add(wall);
    hit = place.world->ray({50, 400, -20}, {0, 200, 0}, {});
    CHECK(hit && hit->body == mesh_body && hit->part == 0 && hit->material == 11);
    if (hit) {
        CHECK_NEAR(hit->normal.y, -1, 0.001);
        CHECK_NEAR(hit->fraction, 0.5, 0.0001);
    }
    hit = place.world->ray({-50, 400, 20}, {0, 200, 0}, {});
    CHECK(hit && hit->part == 1 && hit->material == 0xFFFFFFFF);
    CHECK(!place.world->ray({50, 600, -20}, {0, -200, 0}, {}));
    // no way at all
    CHECK(!place.world->ray({0, 0, 0}, {}, {}));
}

void sweeps() {
    Place place;
    const Id floor = place.floor();
    auto hit = place.world->sweep_box({-16, -16, 0}, {16, 16, 72}, {0, 0, 100}, {0, 0, -200}, {});
    CHECK(hit && hit->body == floor);
    if (hit) {
        CHECK_NEAR(hit->fraction, 0.5, 0.0005);
        CHECK_NEAR(hit->normal.z, 1, 0.001);
        CHECK_NEAR(hit->position.z, 0, 0.05);
        CHECK(hit->depth == 0);
    }
    // stuck in it
    hit = place.world->sweep_box({-16, -16, 0}, {16, 16, 72}, {0, 0, -3}, {0, 0, 50}, {});
    CHECK(hit && hit->fraction == 0);
    if (hit) {
        CHECK_NEAR(hit->depth, 3, 0.05);
        CHECK_NEAR(hit->normal.z, 1, 0.01);
    }
    CHECK(!place.world->sweep_box({-16, -16, 0}, {16, 16, 72}, {0, 0, 1}, {100, 0, 0}, {}));
    // it stands exactly on it
    CHECK(!place.world->sweep_box({-16, -16, 0}, {16, 16, 72}, {0, 0, 0}, {100, 0, 0}, {}));
    CHECK(!place.world->sweep_box({-16, -16, 0}, {16, 16, 72}, {0, 0, 0}, {0, 0, 10}, {}));
    hit = place.world->sweep_box({-16, -16, 0}, {16, 16, 72}, {0, 0, 0}, {0, 0, -10}, {});
    CHECK(hit && hit->fraction < 0.001f);
    if (hit) CHECK_NEAR(hit->normal.z, 1, 0.001);
    // from hit to hit without a gap: always there again, and it can always go on
    Vector at{0, 0, 0};
    for (int i = 1; i < 40; ++i) {
        at.z = static_cast<float>(i) * 1.7f;
        hit = place.world->sweep_box({-16, -16, 0}, {16, 16, 72}, at, {30, 7, -100}, {});
        CHECK(hit.has_value());
        if (!hit) break;
        at = {at.x + 30 * hit->fraction, at.y + 7 * hit->fraction, at.z - 100 * hit->fraction};
        CHECK_NEAR(at.z, 0, 0.0005);
        CHECK(!place.world->sweep_box({-16, -16, 0}, {16, 16, 72}, at, {30, -90, 0}, {}));
        CHECK(place.world->touching_box({at.x - 16, at.y - 16, at.z}, {at.x + 16, at.y + 16, at.z + 72}, {}).empty());
    }
    CHECK(!place.world->sweep_box({-16, -16, 0}, {16, 16, 72}, {0, 0, 100}, {0, 0, -200}, {.ignored = {floor}}));

    const auto wall = place.world->add(body(shape(ground(100)), {0, 0, 300}, Kind::Static));
    const float turn = std::sqrt(0.5f);
    // a long stick on its end
    const ShapePtr stick = box({-50, -2, -2}, {50, 2, 2});
    hit = place.world->sweep(*stick, {0, 0, 500}, {0, turn, 0, turn}, {0, 0, -300}, {});
    CHECK(hit && hit->body == wall);
    if (hit) CHECK_NEAR(hit->fraction, 0.5, 0.002);
    hit = place.world->sweep(*stick, {0, 0, 500}, {}, {0, 0, -300}, {});
    if (hit) CHECK_NEAR(hit->fraction, 198.0 / 300, 0.002);
    CHECK(hit.has_value());
    CHECK(!place.world->sweep(*shape(ground(10)), {0, 0, 500}, {}, {0, 0, -300}, {}));

    const Id crate = place.world->add(body(cube(10), {500, 0, 10}, Kind::Kinematic));
    CHECK((place.world->touching_box({485, -5, 5}, {495, 5, 15}, {}) == std::vector<Id>{crate}));
    CHECK((place.world->touching_box({485, -5, -5}, {495, 5, 15}, {}) == std::vector<Id>{std::min(floor, crate), std::max(floor, crate)}));
    CHECK(place.world->touching_box({470, -5, 5}, {480, 5, 15}, {}).empty());
    CHECK((place.world->touching(*stick, {450, 0, 10}, {}, {}) == std::vector<Id>{crate}));
    CHECK(place.world->touching(*stick, {450, 0, 20}, {0, 0, turn, turn}, {}).empty());
    CHECK(place.world->touching(*stick, {450, 0, 10}, {}, {.ignored = {crate}}).empty());
}

// --- limits

// Ways are divided by the time of a step.
void short_steps() {
    Place place;
    World &world = *place.world;
    BodySettings lift = body(cube(16), {0, 0, 16});
    lift.kind = Kind::Kinematic;
    const Id base = world.add(lift), load = world.add(body(cube(8), {0, 0, 40})), pulled = world.add(body(cube(8), {300, 0, 8}));
    place.run(1);
    const float height = place.at(load).position.z;
    for (const float seconds : {1e-44f, 1e-20f, 1e-8f, 9e-5f}) {
        CHECK(world.carry(base, {500, 0, 16}, {}, 0));
        world.step(seconds, 3);
        CHECK(place.at(base).position.x == 0 && place.at(load).position.z == height);
    }
    // more parts than such a short time has
    world.follow(pulled, {{400, 0, 8}, std::nullopt, 1e6f, {}});
    world.step(2e-4f, 32);
    std::vector<State> states;
    world.moved(states);
    for (const State &state : states) CHECK(is_usable(state.position) && is_usable(state.velocity) && is_usable(state.spin));
    // too fast for a way: it is there, what lay on it is not
    CHECK_NEAR(place.at(base).position.x, 500, 0.01);
    CHECK_NEAR(place.at(load).position.x, 0, 1);
    place.run(1);
    CHECK_NEAR(place.at(base).position.x, 500, 0.01);
    CHECK(place.at(load).position.z < -200);  // nothing is under it anymore
}

void limits() {
    WorldSettings settings;
    settings.bodies = 4;
    Place place(settings);
    const ShapePtr crate = cube(10);
    std::vector<Id> ids;
    for (int i = 0; i < 4; ++i) ids.push_back(place.world->add(body(crate, {static_cast<float>(i) * 100, 0, 0})));
    CHECK(std::find(ids.begin(), ids.end(), 0) == ids.end());
    CHECK(place.world->add(body(crate, {})) == 0);
    CHECK(place.world->remove(ids[1]));
    const Id again = place.world->add(body(crate, {}));
    CHECK(again != 0 && again != ids[1] && !place.world->find(ids[1]));
    for (const Id odd : {0u, ~0u, 1u << 31, 5000u, 0x80000001u}) CHECK(!place.world->find(odd) && !place.world->remove(odd));
    CHECK(place.world->add(body(shape(ground(10)), {})) == 0);
    CHECK(place.world->add(body(nullptr, {})) == 0);
    // it holds the shape as long as a body has it
    std::weak_ptr<const Shape> known;
    {
        const ShapePtr last = cube(5);
        known = last;
        place.world->set_shape(again, last);
    }
    CHECK(!known.expired());
    place.world->remove(again);
    CHECK(known.expired());

    // who leaves the world is gone
    BodySettings away = body(crate, {3.99e6f, 0, 0});
    away.velocity = {4000, 0, 0};
    away.damping = 0;
    const Id lost = place.world->add(away);
    CHECK(lost != 0);
    place.world->tune(Tuning::GravityZ, 0);
    place.run(4);
    CHECK(place.last[lost].change == State::Change::Lost && !place.world->find(lost));
    CHECK(place.world->bodies() == 3);
    CHECK(!is_usable(Vector{kNaN, 0, 0}) && !is_usable(Vector{0, 5e6f, 0}) && is_usable(Vector{0, -3e6f, 1}));
    CHECK(!is_usable(Rotation{0, 0, 0, 0}) && !is_usable(Rotation{kNaN, 0, 0, 1}) && is_usable(Rotation{}));

    // far too many contacts: it says so and goes on
    WorldSettings small;
    small.bodies = 600;
    Place crowd(small);
    for (int i = 0; i < 600; ++i) crowd.world->add(body(crate, {static_cast<float>(i % 5), static_cast<float>(i % 7), static_cast<float>(i % 3)}));
    for (int i = 0; i < 5; ++i) crowd.run(0.01);
    CHECK(crowd.overflow);
}

// --- the same everywhere

std::uint64_t hash(int threads) {
    Place place({}, threads);
    ShapeJob hills;
    hills.kind = ShapeJob::Kind::Mesh;
    hills.materials = {{}};
    constexpr int kSide = 24;
    for (int y = 0; y <= kSide; ++y) {
        for (int x = 0; x <= kSide; ++x) {
            hills.points.insert(hills.points.end(), {static_cast<float>(x * 50 - 600), static_cast<float>(y * 50 - 600), static_cast<float>((x * 7 + y * 13) % 11 * 4)});
        }
    }
    for (int y = 0; y < kSide; ++y) {
        for (int x = 0; x < kSide; ++x) {
            const int a = y * (kSide + 1) + x, b = a + 1, c = a + kSide + 1, d = c + 1;
            hills.triangles.insert(hills.triangles.end(), {a, b, d, a, d, c});
        }
    }
    place.world->add(body(shape(hills), {}, Kind::Static));
    ShapeJob wedge;
    wedge.materials = {{}};
    wedge.points = {-10, -10, -10, 10, -10, -10, 10, 10, -10, -10, 10, -10, -10, 0, 10, 10, 0, 10};
    wedge.counts = {6};
    const ShapePtr kinds[] = {cube(10), ball(9), shape(wedge)};
    std::vector<Id> ids;
    for (int i = 0; i < 300; ++i) {
        BodySettings settings = body(kinds[i % 3], {static_cast<float>(i % 6 * 21), static_cast<float>(i / 6 % 6 * 21), 80 + static_cast<float>(i / 36 * 22)});
        settings.velocity = {static_cast<float>(i % 5 * 20), 0, 0};
        ids.push_back(place.world->add(settings));
    }
    const Id plate = place.world->add(body(box({-100, -100, -5}, {100, 100, 5}), {-200, 0, 50}, Kind::Kinematic));
    std::uint64_t value = 1469598103934665603u;
    const auto mix = [&value](const void *data, std::size_t size) {
        for (std::size_t i = 0; i < size; ++i) value = (value ^ static_cast<const unsigned char *>(data)[i]) * 1099511628211u;
    };
    std::vector<State> states;
    for (int tick = 0; tick < 300; ++tick) {
        if (tick == 50) place.world->carry(plate, {200, 0, 90}, {0, 0, 0.3f, 0.95f}, 1.5f);
        if (tick == 80) place.world->pull(ids[7], {.position = {0, 0, 300}, .rotation = Rotation{0.5f, 0.5f, 0.5f, 0.5f}, .max_force = 1e6f});
        if (tick == 100) place.world->set_gravity(ids[20], Vector{0, 100, 100});
        if (tick % 20 == 0) place.world->remove(ids[static_cast<std::size_t>(tick / 20 * 11)]);
        place.world->step(kTick, 1);
        place.world->moved(states);
        for (const State &state : states) {
            mix(&state.body, 4);
            mix(&state.position, 12);
            mix(&state.rotation, 16);
            mix(&state.velocity, 12);
        }
        for (const Contact &contact : place.world->contacts()) {
            mix(&contact.first, 8);
            mix(&contact.position, 28);
        }
    }
    return value;
}

constexpr std::uint64_t kHash = 0xf3522d287c47d130;  // another one after a change of Jolt or of what the test does

void same() {
    const std::uint64_t wanted = hash(0);
    CHECK(hash(0) == wanted);
    CHECK(hash(3) == wanted);
    // what one computer calculates has to fit to another one: Linux, Windows and every processor
    CHECK(wanted == kHash);
    if (wanted != kHash) std::printf("  hash %016llx\n", static_cast<unsigned long long>(wanted));
}

// --- portals

// Two rooms, far from each other. The floor of the upper one has a portal that leads out of the ceiling of the lower one, `height` above its floor.
struct Rooms {
    explicit Rooms(float height, float yaw = 0.7f, float size = 64, int threads = 0) : place({}, threads) {
        place.floor();
        const ShapePtr slab = box({-600, -600, 0}, {600, 600, 20});
        place.world->add(body(slab, {0, 0, height}, Kind::Static));  // the ceiling, without a hole
        place.world->add(body(slab, {5000, 300, 980}, Kind::Static));
        settings.position[0] = {0, 0, height};
        settings.rotation[0] = {0, kHalf, 0, kHalf};  // x looks down
        settings.position[1] = {5000, 300, 1000};
        // x looks up, then a turn around the vertical axis
        const float s = std::sin(yaw / 2), c = std::cos(yaw / 2);
        settings.rotation[1] = {s * kHalf, -c * kHalf, s * kHalf, c * kHalf};
        settings.width = settings.height = size;
        // like the settings say it: where y of the first one goes
        portal = place.world->open_portal(settings);
        CHECK(portal != 0);
    }
    // of the lower room -> of the room where it is
    Vector upper(Vector at) const {
        const Vector y = turned(settings.rotation[0], {0, 1, 0}), z = turned(settings.rotation[0], {0, 0, 1});
        const Vector to_x = turned(settings.rotation[1], {1, 0, 0}), to_y = turned(settings.rotation[1], {0, 1, 0}), to_z = turned(settings.rotation[1], {0, 0, 1});
        const Vector from{at.x - settings.position[0].x, at.y - settings.position[0].y, at.z - settings.position[0].z};
        const Vector x = turned(settings.rotation[0], {1, 0, 0});
        const float a = -(from.x * x.x + from.y * x.y + from.z * x.z), b = -(from.x * y.x + from.y * y.y + from.z * y.z), c = from.x * z.x + from.y * z.y + from.z * z.z;
        return {settings.position[1].x + a * to_x.x + b * to_y.x + c * to_z.x, settings.position[1].y + a * to_x.y + b * to_y.y + c * to_z.y, settings.position[1].z + a * to_x.z + b * to_y.z + c * to_z.z};
    }
    static Vector turned(Rotation q, Vector v) {
        const Vector t{2 * (q.y * v.z - q.z * v.y), 2 * (q.z * v.x - q.x * v.z), 2 * (q.x * v.y - q.y * v.x)};
        return {v.x + q.w * t.x + q.y * t.z - q.z * t.y, v.y + q.w * t.y + q.z * t.x - q.x * t.z, v.z + q.w * t.z + q.x * t.y - q.y * t.x};
    }

    static constexpr float kHalf = 0.70710678f;
    Place place;
    PortalSettings settings;
    Id portal = 0;
};

double apart(Vector a, Vector b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }

// A stack that stands in one room and ends in the other one stays where it is and rests.
void portal_stack() {
    for (const int count : {3, 6}) {
        for (const float height : {20.0f, 50.0f, 60.0f, 80.0f, 100.0f}) {
            for (const float yaw : {0.0f, 0.7f, 3.0f}) {
                Rooms rooms(height, yaw);
                const ShapePtr crate = cube(20);
                std::vector<Id> ids;
                std::vector<Vector> at;
                for (int i = 0; i < count; ++i) {
                    const Vector below{0, 0, 20 + static_cast<float>(i * 40)};
                    at.push_back(below.z > height ? rooms.upper(below) : below);
                    BodySettings settings = body(crate, at.back());
                    if (below.z > height) settings.rotation = {0, 0, std::sin(yaw / 2), std::cos(yaw / 2)};
                    ids.push_back(rooms.place.world->add(settings));
                }
                rooms.place.run(5);
                CHECK(rooms.place.awake == 0 && rooms.place.world->bodies() == static_cast<std::size_t>(count) + 3);
                for (int i = 0; i < count; ++i) {
                    // resting on the plane a middle can be on both sides
                    const Vector now = rooms.place.at(ids[static_cast<std::size_t>(i)]).position;
                    CHECK(apart(now, at[static_cast<std::size_t>(i)]) < 1.5 || (height == 20.0f && i == 0));
                }
            }
        }
    }
}

// It falls into the floor and out of a wall, one side has only a thin mesh. Nothing of its speed is lost.
void portal_fall() {
    for (const bool is_mesh : {false, true}) {
        Place place;
        World &world = *place.world;
        if (is_mesh) {
            const ShapePtr sheet = shape(ground(2000));
            world.add(body(sheet, {}, Kind::Static));
        } else {
            place.floor();
        }
        BodySettings wall = body(box({-20, -500, -500}, {0, 500, 500}), {3000, 0, 3000}, Kind::Static);
        world.add(wall);
        PortalSettings settings;
        settings.rotation[0] = {0, -Rooms::kHalf, 0, Rooms::kHalf};
        settings.position[1] = {3000, 0, 3000};
        settings.width = settings.height = 64;
        const Id portal = world.open_portal(settings);
        for (const float size : {8.0f, 20.0f}) {
            BodySettings settings_of = body(cube(size), {0, 0, 200});
            settings_of.damping = settings_of.turn_damping = 0;
            const Id crate = world.add(settings_of);
            int crossed = 0;
            float before = 0;
            for (int tick = 0; tick < 100 && crossed == 0; ++tick) {
                before = place.at(crate).velocity.z;
                world.step(kTick, 1);
                for (const Crossing &crossing : world.crossings()) {
                    CHECK(crossing.body == crate && crossing.portal == portal && crossing.side == 0);
                    ++crossed;
                }
            }
            CHECK(crossed == 1);
            for (int tick = 0; tick < 5; ++tick) world.step(kTick, 1);
            const State out = place.at(crate);
            CHECK(out.position.x > 3000 && std::abs(out.position.z - 3000) < 20);
            CHECK_NEAR(out.velocity.x, -before, 40);
            CHECK(std::abs(out.spin.x) + std::abs(out.spin.y) + std::abs(out.spin.z) < 1.5);
            world.remove(crate);
        }
    }
}

// What does not fit lies on the edge, what comes beside the opening on the wall.
void portal_edge() {
    Place place;
    World &world = *place.world;
    place.floor();
    PortalSettings settings;
    settings.rotation[0] = {0, -Rooms::kHalf, 0, Rooms::kHalf};
    settings.position[1] = {3000, 0, 3000};
    settings.width = settings.height = 64;
    CHECK(world.open_portal(settings) != 0);
    const Id wide = world.add(body(box({-60, -60, -10}, {60, 60, 10}), {0, 0, 60}));
    const Id beside = world.add(body(cube(20), {200, 0, 60}));
    const Id half = world.add(body(cube(20), {25, 300, 60}));
    place.run(3);
    CHECK_NEAR(place.at(wide).position.z, 10, 0.5);
    CHECK_NEAR(place.at(beside).position.z, 20, 0.5);
    CHECK_NEAR(place.at(half).position.z, 20, 0.5);
    CHECK(place.awake == 0);
    world.remove(wide);
    // its middle is over the edge: it does not fall in
    const Id edge = world.add(body(cube(20), {40, 0, 60}));
    place.run(3);
    CHECK_NEAR(place.at(edge).position.z, 20, 0.5);
    CHECK(place.awake == 0);
}

// Something heavy on one side holds what is on the other one, and a push goes through.
void portal_push() {
    Rooms rooms(60);
    World &world = *rooms.place.world;
    const Id low = world.add(body(cube(20), {0, 0, 20}));
    const Id middle = world.add(body(cube(20), {0, 0, 60}));
    rooms.place.run(2);
    CHECK(rooms.place.awake == 0);
    // up through the ceiling: speed and mass are the ones of a whole body
    CHECK_NEAR(world.mass(middle), world.mass(low), 0.01);
    const float mass = world.mass(middle);
    world.push(middle, {0, 0, mass * 300}, std::nullopt);
    CHECK_NEAR(rooms.place.at(middle).velocity.z, 300, 1);
    for (int i = 0; i < 12; ++i) world.step(kTick, 1);
    const State up = rooms.place.at(middle);
    CHECK(up.position.x > 4900 && up.position.z > 1020 && up.velocity.z > 150);
    rooms.place.run(3);
    // back on the first one
    CHECK_NEAR(rooms.place.at(low).position.z, 20, 0.5);
    CHECK(rooms.place.awake == 0);
    CHECK_NEAR(world.mass(middle), mass, 0.01);
}

void portal_close() {
    for (const float at : {52.0f, 68.0f}) {  // more in the lower room, more in the upper one
        Rooms rooms(60);
        World &world = *rooms.place.world;
        const Id low = world.add(body(cube(at / 2 - 10), {0, 0, at / 2 - 10}));
        const Id middle = world.add(body(cube(20), {0, 0, at}));
        rooms.place.run(1);
        CHECK(world.close_portal(rooms.portal) && !world.close_portal(rooms.portal));
        CHECK(world.bodies() == 5);
        rooms.place.run(3);
        const State now = rooms.place.at(middle);
        if (at > 60) CHECK(now.position.x > 4900 && std::abs(now.position.z - 1020) < 1);
        else CHECK(now.position.x < 100 && now.position.z < 60 && now.position.z > 10);
        CHECK(rooms.place.awake == 0 && rooms.place.at(low).position.z > 0);
        // the wall is one again
        const Id last = world.add(body(cube(10), {5000, 300, 1200}));
        world.remove(middle);
        rooms.place.run(3);
        CHECK_NEAR(rooms.place.at(last).position.z, 1010, 0.5);
    }
}

// So fast that it is behind the wall in one step.
void portal_fast() {
    WorldSettings empty;
    empty.gravity = {};
    Place place(empty);
    World &world = *place.world;
    world.add(body(box({500, -500, -500}, {520, 500, 500}), {}, Kind::Static));
    world.add(body(box({-20, -500, -500}, {0, 500, 500}), {3000, 0, 0}, Kind::Static));
    world.add(body(box({500, -500, -500}, {520, 500, 500}), {3000, 0, 0}, Kind::Static));
    PortalSettings settings;
    settings.position[0] = {500, 0, 0};
    settings.rotation[0] = {0, 0, 1, 0};
    settings.position[1] = {3000, 0, 0};
    settings.width = settings.height = 64;
    CHECK(world.open_portal(settings) != 0);
    for (const float start : {0.0f, 13.0f, 31.0f, 47.0f}) {
        BodySettings ball_of = body(ball(4), {start, 0, 0});
        ball_of.velocity = {4000, 0, 0};
        ball_of.damping = 0;
        const Id id = world.add(ball_of);
        ball_of.position.y = 100;
        const Id other = world.add(ball_of);
        bool was_there = false;
        for (int i = 0; i < 40; ++i) {
            world.step(kTick, 1);
            const State now = place.at(id);
            was_there = was_there || now.position.x > 3000;
            CHECK(now.position.x < 500 || (now.position.x > 2990 && now.position.x < 3500));
            CHECK(place.at(other).position.x < 500);
        }
        CHECK(was_there);
        world.remove(id);
        world.remove(other);
    }
}

// Queries know both halves by the number of the body, and nobody else sees the parts of a portal.
void portal_queries() {
    Rooms rooms(60);
    World &world = *rooms.place.world;
    world.add(body(cube(20), {0, 0, 20}));
    const Id middle = world.add(body(cube(20), {0, 0, 60}));
    rooms.place.run(1);
    const auto below = world.ray({300, 0, 50}, {-600, 0, 0}, {});
    const auto above = world.ray({5300, 300, 1010}, {-600, 0, 0}, {});
    CHECK(below && below->body == middle && above && above->body == middle);
    CHECK(!world.ray({5300, 300, 1010}, {-600, 0, 0}, {.ignored = {middle}}));
    CHECK(world.touching_box({4990, 290, 1005}, {5010, 310, 1015}, {}) == std::vector<Id>{middle});
    CHECK(!world.ray({35, 0, 30}, {0, 0, 25}, {}));
    // the mask of the layer 1 only, a frozen or removed one has no other half
    CHECK(world.set(middle, Property::Frozen, 1));
    world.step(kTick, 1);
    CHECK(!world.ray({5300, 300, 1010}, {-600, 0, 0}, {}));
    CHECK(world.set(middle, Property::Frozen, 0));
    world.step(kTick, 1);
    CHECK(world.ray({5300, 300, 1010}, {-600, 0, 0}, {}));
    CHECK(world.remove(middle));
    CHECK(!world.ray({5300, 300, 1010}, {-600, 0, 0}, {}));
    CHECK(world.bodies() == 4);
}

// Crates that fall through a floor again and again, with a pile below. The same steps have the same bits, also after restore() and correct().
void portal_rewind() {
    for (const int threads : {0, 3}) {
        Rooms rooms(200, 0.7f, 100, threads);
        World &world = *rooms.place.world;
        std::vector<Id> ids;
        const ShapePtr kinds[] = {cube(16), ball(14), cube(20)};
        for (int i = 0; i < 24; ++i) ids.push_back(world.add(body(kinds[i % 3], {5000 + static_cast<float>(i % 3 * 25 - 25), 300 + static_cast<float>(i / 3 % 2 * 30 - 15), 1040 + static_cast<float>(i / 6 * 45)})));
        const auto hash = [&] {
            std::uint64_t value = 1469598103934665603u;
            for (const Id id : ids) {
                const State state = rooms.place.at(id);
                for (const float number : {state.position.x, state.position.y, state.position.z, state.rotation.x, state.rotation.w, state.velocity.x, state.velocity.z, state.spin.y}) value = (value ^ std::bit_cast<std::uint32_t>(number)) * 1099511628211u;
            }
            return value;
        };
        std::map<int, std::uint64_t> wanted;
        std::map<int, std::vector<State>> states;
        std::size_t crossed = 0;
        const auto step = [&](int tick) {
            if (tick % 40 == 20) world.push(ids[static_cast<std::size_t>(tick / 40)], {0, 0, 90000}, std::nullopt);
            world.step(kTick, 1);
            crossed += world.crossings().size();
        };
        for (int tick = 0; tick < 200; ++tick) {
            world.save(tick, 256);
            wanted[tick] = hash();
            for (const Id id : ids) states[tick].push_back(rooms.place.at(id));
            step(tick);
        }
        const std::uint64_t end = hash();
        CHECK(crossed > 10);
        for (const int back : {198, 150, 60, 30, 10}) {
            CHECK(world.correct(back, {}) == Correction::Changed && hash() == end);
            CHECK(world.correct(back, states[back]) == Correction::Changed && hash() == end);
        }
        for (const int back : {190, 80, 35, 5}) {
            CHECK(world.restore(back));
            CHECK(hash() == wanted[back]);
            for (int tick = back; tick < 200; ++tick) {
                if (tick > back) world.save(tick, 256);
                step(tick);
            }
            CHECK(hash() == end);
        }
        // told that one is already on the other side, or not yet
        std::vector<State> moved = states[40];
        for (State &state : moved) state.position.x = state.position.x > 2500 ? state.position.x - 5000 : state.position.x + 5000;
        CHECK(world.correct(40, moved) == Correction::Changed && hash() != end);
        // a portal that is closed since then does not come back
        CHECK(world.close_portal(rooms.portal));
        CHECK(world.restore(60));
        for (int tick = 0; tick < 30; ++tick) world.step(kTick, 1);
        CHECK(world.crossings().empty());
    }
}

// What portals cost: nothing for a world without them, little for the ones nobody is in.
void portal_cost() {
    for (const int count : {0, 1, 32}) {
        for (const bool is_across : {false, true}) {
            Rooms rooms(60);
            World &world = *rooms.place.world;
            if (count == 0) world.close_portal(rooms.portal);
            for (int i = 1; i < count; ++i) {
                PortalSettings more = rooms.settings;
                more.position[0].x += 3000 + static_cast<float>(i * 200);
                more.position[1].x += 3000 + static_cast<float>(i * 200);
                CHECK(world.open_portal(more) != 0);
            }
            const ShapePtr crate = cube(10);
            for (int i = 0; i < 300; ++i) world.add(body(crate, {static_cast<float>(i % 20 * 40 - 1000), static_cast<float>(i / 20 * 40), 200}));
            if (is_across) {
                world.add(body(cube(20), {0, 0, 20}));
                world.add(body(cube(20), {0, 0, 60}));
            }
            const auto start = Clock::now();
            for (int i = 0; i < 60; ++i) world.step(kTick, 1);
            const double time = std::chrono::duration<double, std::milli>(Clock::now() - start).count() / 60;
            std::printf("  %2d portals, %s, 300 awake bodies: %.3f ms for a step\n", count, is_across ? "a crate in one" : "nobody in one ", time);
            CHECK(time < 20);
        }
    }
}

// --- back in time

// A bit of everything, code does the same in the same tick.
struct Story {
    explicit Story(int threads, int count = 150) : place({}, threads) {
        place.floor();
        const ShapePtr kinds[] = {cube(10), ball(9), cube(14)};
        for (int i = 0; i < count; ++i) {
            BodySettings settings = body(kinds[i % 3], {static_cast<float>(i % 5 * 24), static_cast<float>(i / 5 % 5 * 24), 60 + static_cast<float>(i / 25 * 30)});
            settings.velocity = {static_cast<float>(i % 5 * 20), 0, 0};
            ids.push_back(place.world->add(settings));
        }
        plate = place.world->add(body(box({-60, -60, -5}, {60, 60, 5}), {-150, 0, 10}, Kind::Kinematic));
        for (int i = 0; i < 6; ++i) ids.push_back(place.world->add(body(cube(12), {-150, 0, 28 + static_cast<float>(i * 25)})));
        walker = std::make_unique<Walker>(place, Vector{-20, 40, 0});
        place.world->pull(ids[7], {.position = {0, 0, 200}, .rotation = Rotation{0.5f, 0.5f, 0.5f, 0.5f}, .max_force = 1e6f});
        place.world->set_gravity(ids[20], Vector{0, 100, 100});
    }
    void step(int tick) {
        World &world = *place.world;
        if (tick % 60 == 0) world.carry(plate, {tick % 120 == 0 ? 150.0f : -150.0f, 0, tick % 120 == 0 ? 60.0f : 10.0f}, {}, 0.8f);
        world.force(ids[9], {tick % 30 < 15 ? 90000.0f : -90000.0f, 0, 0}, std::nullopt);
        if (tick % 25 == 0) world.push(ids[12], {0, 3000, 9000}, std::nullopt);
        walker->step(tick % 80 < 40 ? 200.0f : -200.0f);
    }
    std::uint64_t hash() {
        std::uint64_t value = 1469598103934665603u;
        for (const Id id : ids) {
            const State state = place.at(id);
            for (const float number : {state.position.x, state.position.y, state.position.z, state.rotation.x, state.rotation.y, state.rotation.z, state.rotation.w, state.velocity.x, state.velocity.y,
                                       state.velocity.z, state.spin.x, state.spin.y, state.spin.z, state.change == State::Change::Slept ? 1.0f : 0.0f}) {
                value = (value ^ std::bit_cast<std::uint32_t>(number)) * 1099511628211u;
            }
        }
        return value;
    }

    Place place;
    std::vector<Id> ids;
    Id plate = 0;
    std::unique_ptr<Walker> walker;
};

// The same steps after restore() give the same bits as before, also when it goes back many times.
void rewind_same() {
    for (const int threads : {0, 3}) {
        Story story(threads);
        World &world = *story.place.world;
        std::map<int, std::uint64_t> wanted;
        std::map<int, Vector> feet;
        for (int tick = 0; tick < 200; ++tick) {
            world.save(tick, 32);
            wanted[tick] = story.hash();
            feet[tick] = story.walker->at;
            story.step(tick);
        }
        CHECK(!world.restore(167) && !world.restore(200) && world.saved() > 10000);
        for (const int back : {199, 190, 168}) {
            CHECK(world.restore(back));
            story.walker->at = feet[back];
            for (int tick = back; tick < 200; ++tick) {
                CHECK(story.hash() == wanted[tick]);
                if (tick > back) world.save(tick, 32);
                story.step(tick);
            }
        }
        // other steps have another end, the numbers after it are gone
        CHECK(world.restore(180));
        world.save(180, 32);
        CHECK(!world.restore(181) && world.restore(180) && world.restore(170));
        story.walker->at = feet[170];
        world.set_velocity(story.ids[0], {0, 0, 500});
        for (int tick = 170; tick < 199; ++tick) story.step(tick);
        CHECK(story.hash() != wanted[199]);
    }
}

// What code changed since then stays, the rest goes back.
void rewind_changes() {
    Place place;
    place.floor();
    const Id still = place.world->add(body(cube(16), {500, 0, 16}));
    std::vector<Id> ids;
    for (int i = 0; i < 8; ++i) ids.push_back(place.world->add(body(cube(16), {static_cast<float>(i * 100), 200, 16})));
    std::vector<Id> tower;
    for (int i = 0; i < 5; ++i) tower.push_back(place.world->add(body(cube(16), {0, -300, 16 + static_cast<float>(i * 32)})));
    place.run(4);
    CHECK(place.awake == 0);
    const Vector rest = place.at(still).position;
    for (const Id id : ids) place.world->set_velocity(id, {0, 300, 0});
    place.run(0.1);
    std::map<Id, State> then;
    for (const Id id : ids) then[id] = place.at(id);
    place.world->save(1, 8);
    place.world->set_velocity(still, {0, 0, 300});
    place.run(0.3);

    World &world = *place.world;
    CHECK(world.remove(ids[0]) && world.set_shape(ids[1], box({-16, -16, -16}, {16, 16, 48})) && world.set(ids[2], Property::Frozen, 1));
    CHECK(world.set(ids[3], Property::Mass, 700) && world.set_shape(tower[0], cube(15)) && world.remove(tower[2]));
    const Id added = world.add(body(ball(10), {0, 600, 200}));
    const Vector frozen = place.at(ids[2]).position;
    std::vector<State> states;
    world.moved(states);
    CHECK(world.restore(1));
    CHECK(!world.find(ids[0]) && world.find(added)->position.z > 199);
    for (const std::size_t i : {std::size_t{1}, std::size_t{3}, std::size_t{4}, std::size_t{7}}) {
        CHECK_NEAR(place.at(ids[i]).position.y, then[ids[i]].position.y, 0.01);
        CHECK_NEAR(place.at(ids[i]).position.z, then[ids[i]].position.z, 0.01);
        CHECK_NEAR(place.at(ids[i]).velocity.y, then[ids[i]].velocity.y, 0.01);
    }
    CHECK(place.at(ids[2]).position.y == frozen.y);
    CHECK_NEAR(world.mass(ids[3]), 700, 0.1);
    // it slept, so nobody would hear about it in the next step
    const State back = place.at(still);
    CHECK(back.change == State::Change::Slept && back.position.z == rest.z);
    world.step(kTick, 1);
    world.step(kTick, 1);
    world.moved(states);
    CHECK(std::any_of(states.begin(), states.end(), [&](const State &state) { return state.body == still && state.position.z == rest.z; }));
    world.step(kTick, 1);
    world.moved(states);
    CHECK(std::none_of(states.begin(), states.end(), [&](const State &state) { return state.body == still; }));
    place.run(5);
    CHECK(place.awake == 0);
    CHECK_NEAR(place.at(tower[0]).position.z, 15, 1);

    // a number of a body that is used again is another one
    world.save(2, 8);
    const Vector last = place.at(ids[7]).position;
    CHECK(world.remove(ids[7]));
    Id again = 0;
    for (int i = 0; i < 300 && again != ids[7]; ++i) {
        if (again != 0) world.remove(again);
        again = world.add(body(cube(16), {900, 900, 300}));
    }
    CHECK(again == ids[7]);
    CHECK(world.restore(2) && std::abs(last.x - 900) > 100);
    CHECK_NEAR(place.at(again).position.x, 900, 0.01);
}

// The same story again without anything new has to end the same, with a wrong body it ends right.
void correct_same() {
    Story story(0);
    World &world = *story.place.world;
    std::uint64_t wanted = 0;
    std::vector<State> states;
    for (int tick = 0; tick < 120; ++tick) {
        world.save(tick, 32);
        if (tick == 100) {
            for (const Id id : story.ids) states.push_back(story.place.at(id));
        }
        story.step(tick);
    }
    wanted = story.hash();
    CHECK(world.correct(80, {}) == Correction::Unknown && world.correct(121, {}) == Correction::Unknown);
    CHECK(world.correct(110, {}) == Correction::Changed && story.hash() == wanted);
    CHECK(world.correct(100, states) == Correction::Changed && story.hash() == wanted);
    CHECK(world.correct(100, states, 0.01f) == Correction::Right && story.hash() == wanted);
    CHECK(world.correct(101, states, 0.01f) == Correction::Changed);
    CHECK(world.correct(100, states) == Correction::Changed && story.hash() == wanted);
    CHECK(world.contacts().empty());

    // one is moved away at 100, the right states bring everything back
    CHECK(world.restore(100));
    CHECK(world.place(story.ids[30], {500, 0, 300}, {}));
    for (int tick = 100; tick < 120; ++tick) {
        if (tick > 100) world.save(tick, 32);
        story.step(tick);
    }
    CHECK(story.hash() != wanted);
}

// A player with a delay: the server gets every step `delay` ticks later, and its places come back after the same time.
// Somebody has to hear about a sleeping one that is at another place after a correction, there is no step that tells it.
void correct_asleep() {
    Place place;
    World &world = *place.world;
    place.floor();
    const Id crate = world.add(body(cube(16), {0, 0, 16.5f}));
    const auto find = [&]() -> std::optional<State> {
        std::vector<State> states;
        world.moved(states);
        for (const State &state : states) {
            if (state.body == crate) return state;
        }
        return std::nullopt;
    };
    int tick = 0;
    const auto run = [&](int count) {
        for (; count > 0; --count) {
            world.step(1 / 66.f, 1);
            world.save(++tick, 64);
        }
    };
    run(200);
    const State rest = place.at(crate);
    CHECK(rest.change == State::Change::Slept);

    // only code was wrong, it sleeps since then
    CHECK(world.place(crate, {rest.position.x + 7, rest.position.y, rest.position.z}, rest.rotation));
    run(200);
    CHECK(place.at(crate).change == State::Change::Slept && std::abs(place.at(crate).position.x - rest.position.x - 7) < 0.1f);
    find();
    CHECK(world.correct(tick - 10, {rest}, 0.01f) == Correction::Changed);
    const std::optional<State> told = find();
    CHECK(told && told->change == State::Change::Slept && std::abs(told->position.x - rest.position.x) < 0.001f);
    CHECK(world.correct(tick - 5, {rest}, 0.01f) == Correction::Right);

    // the same for restore()
    world.save(tick, 1000);
    const int before = tick;
    CHECK(world.place(crate, {rest.position.x + 7, rest.position.y, rest.position.z}, rest.rotation));
    for (int count = 0; count < 200; ++count) {
        world.step(1 / 66.f, 1);
        world.save(++tick, 1000);
    }
    find();
    CHECK(world.restore(before));
    const std::optional<State> back = find();
    CHECK(back && std::abs(back->position.x - rest.position.x) < 0.001f);
    CHECK(world.restore(before) && !find());
}

// Piles rest on the server, the client had them a bit different. One crate is told per tick, that must not keep the others awake.
void correct_pile() {
    int restless = 0, most_changed = 0, total = 0;
    float most = 0;
    for (int round = 0; round < 4; ++round) {
        std::mt19937 random(static_cast<unsigned>(round));
        const auto shift = [&] { return static_cast<float>(random() % 1000) / 1000 - 0.5f; };
        Place there, here;
        std::vector<Id> ids;
        Id wall = 0;
        for (Place *place : {&there, &here}) {
            place->floor();
            ids.clear();
            for (int i = 0; i < 40; ++i) ids.push_back(place->world->add(body(cube(12), {static_cast<float>(i % 4) * 26, static_cast<float>(i / 4 % 3) * 26, 13 + static_cast<float>(i / 12) * 26})));
            wall = place->world->add(body(cube(16), {-60, 26 + static_cast<float>(round) * 2, 17}, Kind::Kinematic));
        }
        for (int tick = 0; tick < 700; ++tick) {
            for (Place *place : {&there, &here}) {
                if (tick >= 60 && tick < 120) place->world->carry(wall, {-60 + static_cast<float>(tick - 60) * 1.5f, 26 + static_cast<float>(round) * 2, 17}, {}, 1 / 66.f);
                if (tick == 122) place->world->place(wall, {-300, 0, 17}, {});
                if (tick == 122 && place == &here) {
                    for (std::size_t i = 0; i < ids.size(); i += 2) {
                        const State state = here.at(ids[i]);
                        here.world->place(ids[i], {state.position.x + shift(), state.position.y + shift(), state.position.z}, state.rotation);
                    }
                }
                place->world->step(1 / 66.f, 1);
            }
            here.world->save(tick, 64);
        }
        std::vector<State> rest;
        for (const Id id : ids) rest.push_back(there.at(id));
        if (!std::all_of(rest.begin(), rest.end(), [](const State &state) { return state.change == State::Change::Slept; })) continue;
        ++total;

        int changed = 0, awake = 0;
        for (int tick = 700; tick < 1500; ++tick) {
            const std::size_t which = static_cast<std::size_t>(tick) % 64;
            if (which < ids.size()) changed += here.world->correct(tick - 4, {rest[which]}, 0.01f, rest) == Correction::Changed;
            here.world->step(1 / 66.f, 1);
            here.world->save(tick, 64);
        }
        float far = 0;
        for (std::size_t i = 0; i < ids.size(); ++i) {
            const State state = here.at(ids[i]);
            awake += state.change != State::Change::Slept;
            far = std::max({far, std::abs(state.position.x - rest[i].position.x), std::abs(state.position.y - rest[i].position.y), std::abs(state.position.z - rest[i].position.z)});
        }
        restless += awake > 0;
        most_changed = std::max(most_changed, changed);
        most = std::max(most, far);
    }
    std::printf("    %d piles: up to %d corrections, %d never rest, %.3f units apart\n", total, most_changed, restless, most);
    CHECK(total == 4 && restless == 0 && most < 0.02f);
}

struct Pair {
    explicit Pair(int ticks, int every) : delay(ticks), interval(every), client(here, {0, 0, 0}), server(there, {0, 0, 0}) {
        here.floor();
        there.floor();
    }
    void add(const ShapePtr &shape, Vector position, float mass = 0) {
        BodySettings settings = body(shape, position);
        settings.mass = mass;
        crates.emplace_back(here.world->add(settings), there.world->add(settings));
    }
    // `server_only` is what the client can not know
    template <typename Function>
    void tick(float wish, const Function &server_only) {
        // the client: news first, then its own step
        if (!news.empty() && news.front().arrives <= now) {
            const News &last = news.front();
            std::map<Id, Vector> before;
            for (const auto &[mine, other] : crates) before[mine] = here.at(mine).position;
            if (last.own >= 0) {
                ++count;
                if (here.world->correct(last.own, last.states, count % 16 == 0 ? 0.01f : 0.25f) == Correction::Changed) ++corrections;
                for (const auto &[mine, other] : crates) {
                    const Vector a = before[mine], b = here.at(mine).position;
                    worst = std::max(worst, std::hypot(a.x - b.x, a.y - b.y, a.z - b.z));
                }
            }
            news.pop_front();
        }
        client.step(wish);
        here.world->save(now, 64);
        steps.emplace_back(client.at, last_walk(wish));

        // the server: the step of the client from `delay` ticks ago
        const int own = now - delay;
        if (own >= 0) {
            const auto &[at, push] = steps[static_cast<std::size_t>(own)];
            there.world->follow(server.body, {at, push, server.force});
        }
        server_only(*there.world, now);
        there.world->step(kTick, 1);
        if (own >= 0 && now % interval == 0) {
            News next{now + delay, own, {}};
            for (const auto &[mine, other] : crates) {
                State state = there.at(other);
                state.body = mine;
                next.states.push_back(state);
            }
            news.push_back(std::move(next));
        }
        ++now;
    }
    std::optional<Vector> last_walk(float wish) const {
        const auto hit = here.world->sweep_box({-16, -16, 18}, {16, 16, 72}, client.at, {wish * kTick + 0.5f, 0, 0}, {~0u, {client.body}});
        return hit ? std::optional<Vector>({wish, 0, 0}) : std::nullopt;
    }
    // the largest distance to the server when both had the same steps
    float apart() {
        float most = 0;
        for (const auto &[mine, other] : crates) {
            const Vector a = here.at(mine).position, b = there.at(other).position;
            most = std::max(most, std::hypot(a.x - b.x, a.y - b.y, a.z - b.z));
        }
        return most;
    }
    struct News {
        int arrives, own;
        std::vector<State> states;
    };
    int delay, interval, now = 0, corrections = 0, count = 0;
    float worst = 0;  // how far a correction moved something
    Place here, there;
    Walker client, server;
    std::vector<std::pair<Id, Id>> crates;
    std::vector<std::pair<Vector, std::optional<Vector>>> steps;
    std::deque<News> news;
};

// The client guesses what it pushes: with a delay of 100 and 200 ms nothing is corrected as long as only the player touches it.
void guess() {
    for (const int delay : {4, 7}) {
        Pair pair(delay, 4);
        for (int i = 0; i < 4; ++i) pair.add(cube(20), {90, 0, 20 + static_cast<float>(i) * 40}, 30);
        pair.add(cube(20), {300, 5, 20}, 50);
        for (int i = 0; i < 260; ++i) pair.tick(i < 20 ? 0.0f : i < 160 ? 200.0f : 0.0f, [](World &, int) {});
        std::printf("    delay %d + %d ticks, pushing: %d corrections in %d news, the largest %.2f units, %.2f apart at the end\n", delay, delay, pair.corrections, pair.count, pair.worst, pair.apart());
        CHECK(pair.count > 50 && pair.corrections < 30 && pair.worst < 2 && pair.apart() < 0.5f);

        // somebody else kicks one on the server
        pair.worst = 0;
        for (int i = 0; i < 260; ++i) {
            pair.tick(0, [&](World &world, int) {
                if (i == 20) world.push(pair.crates[4].second, {0, 9000, 6000}, std::nullopt);
            });
        }
        std::printf("    delay %d + %d ticks, a kick of somebody else: the largest %.2f units, %.2f apart at the end\n", delay, delay, pair.worst, pair.apart());
        CHECK(pair.worst > 2 && pair.worst < 60 && pair.apart() < 0.5f);
    }
}

// Crates that are pushed slide, they do not fall over. That needs a body that starts at the feet: with 0.8 of friction on both sides
// everything above 1.25 times the middle of a crate tips it.
void tip() {
    for (const float side : {0.f, 5.f, 12.f}) {
        for (const float size : {11.f, 12.f, 16.f, 20.f, 24.f}) {
            for (const float mass : {15.f, 40.f}) {
                Place place;
                place.floor();
                Walker walker(place, {0, 0, 0});
                BodySettings settings = body(cube(size), {80, side, size});
                settings.mass = mass;
                const Id crate = place.world->add(settings);
                place.run(1);
                float most = 0;
                for (int i = 0; i < 66; ++i) {
                    walker.step(200);
                    most = std::max(most, std::abs(place.at(crate).rotation.y));
                }
                CHECK(most < 0.05f && place.at(crate).position.x > 80 + 100);
            }
        }
    }
}

// How much time and memory it takes to go back 8 ticks.
void rewind_cost() {
    for (const int count : {50, 200, 1000}) {
        Story story(0, count);
        double save = 0, back = 0, step = 0, again = 0;
        const auto spent = [](double &sum, const auto &what) {
            const auto start = Clock::now();
            what();
            sum += std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        };
        for (int tick = 0; tick < 300; ++tick) {
            spent(save, [&] { story.place.world->save(tick, 8); });
            spent(step, [&] { story.step(tick); });
        }
        const double bytes = static_cast<double>(story.place.world->saved()) / 8 / 1024;
        for (int i = 0; i < 50; ++i) spent(back, [&] { story.place.world->restore(293); });
        for (int tick = 293; tick < 300; ++tick) {
            story.place.world->save(tick, 8);
            story.step(tick);
        }
        for (int i = 0; i < 20; ++i) spent(again, [&] { CHECK(story.place.world->correct(293, {}) == Correction::Changed); });
        std::printf("  %4d bodies: save %.3f ms, restore %.3f ms, a step %.3f ms, %.0f KiB, 7 ticks again %.2f ms\n", count, save / 300, back / 50, step / 300, bytes, again / 20);
    }
}

// How long a step takes and when everything rests. Arguments: name of a tuning and its value, by turns.
void bench(int count, char **arguments) {
    for (const char *scene : {"pile", "towers", "spread"}) {
        const std::string name = scene;
        const int bodies = name == "pile" ? 2000 : 1000;
        Place place({}, 3);
        place.floor();
        for (int i = 2; i + 1 < count; i += 2) place.world->tune(*find_tuning(arguments[i]), std::atof(arguments[i + 1]));
        const ShapePtr crate = cube(16);
        for (int i = 0; i < bodies; ++i) {
            Vector at;
            if (name == "pile") at = {static_cast<float>(i % 10 * 36 + i / 100 % 2 * 9), static_cast<float>(i / 10 % 10 * 36), 40 + static_cast<float>(i / 100 * 36)};
            if (name == "towers") at = {static_cast<float>(i / 10 % 10 * 100), static_cast<float>(i / 100 * 100), 16 + static_cast<float>(i % 10 * 32)};
            if (name == "spread") at = {static_cast<float>(i % 32 * 60 - 900), static_cast<float>(i / 32 * 60 - 900), 100};
            place.world->add(body(crate, at));
        }
        double first = 0, most = 0, rest = -1;
        int tick = 0;
        for (; tick < 66 * 30 && rest < 0; ++tick) {
            const auto start = Clock::now();
            const Step step = place.world->step(kTick, 1);
            const double time = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            if (tick < 200) first += time / 200;
            most = std::max(most, time);
            place.awake = step.awake;
            if (step.awake == 0) rest = tick / 66.0;
        }
        std::printf("%-7s %d: %.2f ms for a step in the first 200, %.2f at most, ", scene, bodies, first, most);
        if (rest >= 0) std::printf("rests after %.1f s\n", rest);
        else std::printf("%u awake after 30 s\n", place.awake);
        std::fflush(stdout);
    }
}

// The memory of empty worlds.
void memory() {
    const auto used = [] {
        long pages = 0, resident = 0;
        if (std::FILE *file = std::fopen("/proc/self/statm", "r")) {
            if (std::fscanf(file, "%ld %ld", &pages, &resident) != 2) resident = 0;
            std::fclose(file);
        }
        return static_cast<double>(resident) * 4 / 1024;
    };
    Engine engine(0);
    for (const std::uint32_t bodies : {64u, 1024u, 8192u, 65536u}) {
        WorldSettings settings;
        settings.bodies = bodies;
        const double before = used();
        const auto start = Clock::now();
        const auto world = engine.open(settings);
        world->add(body(ball(1), {}));
        world->step(kTick, 1);
        std::printf("a world for %u bodies: %.1f MiB, %.1f ms\n", bodies, used() - before, std::chrono::duration<double, std::milli>(Clock::now() - start).count());
    }
}

const std::pair<const char *, void (*)()> kTests[] = {
    {"shapes", shapes}, {"fall", fall}, {"tower", tower}, {"velocity", velocity}, {"gravity", gravity}, {"weak_gravity", weak_gravity}, {"braking", braking}, {"lift", lift}, {"far_away", far_away}, {"ride", ride}, {"ride_drag", ride_drag}, {"ride_ends", ride_ends}, {"follow_free", follow_free}, {"follow_push", follow_push}, {"follow_struck", follow_struck}, {"follow_taken", follow_taken}, {"parked", parked}, {"pull", pull}, {"properties", properties},
    {"bounce", bounce}, {"fast", fast}, {"layers", layers}, {"rays", rays}, {"sweeps", sweeps}, {"limits", limits}, {"short_steps", short_steps}, {"same", same}, {"rewind_same", rewind_same}, {"rewind_changes", rewind_changes}, {"rewind_cost", rewind_cost}, {"correct_same", correct_same}, {"correct_asleep", correct_asleep}, {"correct_pile", correct_pile}, {"guess", guess}, {"tip", tip},
    {"portal_stack", portal_stack}, {"portal_fall", portal_fall}, {"portal_edge", portal_edge}, {"portal_push", portal_push}, {"portal_close", portal_close}, {"portal_fast", portal_fast}, {"portal_queries", portal_queries}, {"portal_rewind", portal_rewind}, {"portal_cost", portal_cost},
};

}  // namespace

int main(int count, char **arguments) {
    const std::string wanted = count > 1 ? arguments[1] : "";
    if (wanted == "--hash") {
        std::printf("%016llx\n", static_cast<unsigned long long>(hash(0)));
        return 0;
    }
    if (wanted == "--bench") {
        bench(count, arguments);
        memory();
        return 0;
    }
    for (const auto &[name, test] : kTests) {
        if (!wanted.empty() && wanted != name) continue;
        const int before = failures;
        const auto start = Clock::now();
        test();
        std::printf("%s %s (%.0f ms)\n", failures == before ? "ok    " : "FAILED", name, std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        std::fflush(stdout);
    }
    return failures == 0 ? 0 : 1;
}
