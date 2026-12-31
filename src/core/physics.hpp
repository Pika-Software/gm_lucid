#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Rigid bodies: Jolt Physics behind an interface without its headers. Everything of a world is called by one thread, only
// build() may run in others. The same calls give the same result on every computer.
namespace lucid::physics {

using Id = std::uint32_t;  // of a body, never 0

// Axes and units are the ones of the game: z is up, 39.37 units are a meter as in its own physics. Angles are radians, masses kilograms.
struct Vector {
    float x = 0, y = 0, z = 0;
};
struct Rotation {
    float x = 0, y = 0, z = 0, w = 1;
};

// What a surface is made of. Friction and elasticity of two that touch are multiplied.
struct Material {
    std::uint32_t id = 0;  // tells queries what was hit, nothing else uses it
    float friction = 0.8f;
    float elasticity = 0.25f;
    float density = 2000;  // kilograms per cubic meter
};

struct ShapeJob {
    enum class Kind : std::uint8_t { Sphere, Capsule, Hulls, Mesh };
    Kind kind = Kind::Hulls;
    float radius = 0;                      // Sphere, Capsule
    float height = 0;                      // Capsule: along z, with both ends
    std::vector<float> points{};           // Hulls and Mesh: three for each corner
    std::vector<std::int32_t> counts{};    // Hulls: how many corners every piece has
    std::vector<std::int32_t> triangles{}; // Mesh: three indices from 0, counter clockwise seen from outside. Only for static and kinematic bodies
    std::vector<Material> materials{};     // at least one, at most 32 for a mesh
    std::vector<std::int32_t> surfaces{};  // the material of every piece or triangle, empty: the first one
    bool lenient = false;                  // Hulls: leaves out pieces that are flat, for maps. An error if none is left
};

// Bodies of all worlds can share it.
class Shape {
public:
    struct Data;
    explicit Shape(std::unique_ptr<Data> data);
    ~Shape();

    std::size_t size() const;  // bytes
    float volume() const;      // cubic units
    float radius() const;      // of its box, around its center
    bool solid() const;        // not a mesh: can fall and be swept
    const Data &data() const { return *data_; }

private:
    std::unique_ptr<Data> data_;
};
using ShapePtr = std::shared_ptr<const Shape>;

struct Built {
    ShapePtr shape{};
    std::string error{};  // not empty if it failed
};
Built build(const ShapeJob &job) noexcept;

struct WorldSettings {
    std::uint32_t bodies = 8192;  // the most at once
    Vector gravity{0, 0, -600};
};

enum class Kind : std::uint8_t {
    Static,
    Kinematic,  // moves only by carry(), nothing stops it. What lies on it keeps its place on it, also stacks and when it starts or stops at once
    Dynamic,
};

struct BodySettings {
    ShapePtr shape{};
    Kind kind = Kind::Dynamic;
    Vector position{};
    Rotation rotation{};
    Vector velocity{}, spin{};  // Dynamic and not asleep
    float mass = 0;  // 0: by the volume and the density
    float friction = 1, elasticity = 1;  // factors for the ones of the material
    float damping = 0.05f, turn_damping = 0.05f;
    float max_speed = 4000, max_spin = 62.8f;
    std::uint32_t contents = 1;   // what the mask of a query looks for
    std::uint32_t layers = 1;     // two bodies collide if the mask of each one has a layer of the other one
    std::uint32_t mask = ~0u;
    std::uint32_t group = 0;      // bodies with the same one never collide, except 0
    bool fast = true;             // does not jump through thin things
    bool asleep = false;
};

enum class Property : std::uint8_t { Mass, Friction, Elasticity, Damping, TurnDamping, MaxSpeed, MaxSpin, Contents, Group, Fast, Frozen, Parked };
std::optional<Property> find_property(std::string_view name);
enum class Tuning : std::uint8_t { GravityX, GravityY, GravityZ, SleepSpeed, SleepTime, HitSpeed, Iterations };
std::optional<Tuning> find_tuning(std::string_view name);

// Where pull() brings a body, with the limits of its strength.
struct Target {
    Vector position{};
    std::optional<Rotation> rotation{};
    float max_speed = 1000;       // units per second
    float max_spin = 12.6f;       // radians per second
    float max_force = 0;          // kilograms * units per second², 0: no limit
};

// The next step of somebody who walks, see follow().
struct Walk {
    Vector position{};            // where the walker is now
    std::optional<Vector> push{}; // the speed it would like to have if something is in its way
    float force = 0;              // how strong its legs are, kilograms * units per second²
    Vector taken{};               // how much of struck() became speed of the walker since the last step
};

struct State {
    enum class Change : std::uint8_t {
        Moved,
        Slept,  // came to rest
        Lost,   // left the world and was removed
    };
    Id body = 0;
    Change change = Change::Moved;
    Vector position{};
    Rotation rotation{};
    Vector velocity{}, spin{};
};

// Two bodies that came together, once for each pair and step.
struct Contact {
    Id first = 0, second = 0;
    Vector position{};
    Vector normal{};  // from the second to the first one
    float speed = 0;  // units per second
};

struct Step {
    std::uint32_t awake = 0;
    bool overflow = false;  // too many contacts at once, things fall through each other
};

enum class Correction : std::uint8_t {
    Unknown,  // no such number, or too much happened since then
    Right,    // nothing to do
    Changed,
};

struct Filter {
    std::uint32_t mask = ~0u;
    std::vector<Id> ignored{};
};

// Two openings in walls that lead to each other. The x axis of each one leads into its room, y goes along the width and z along the height:
// who enters one leaves the front of the other one.
struct PortalSettings {
    Vector position[2]{};  // the middle of the openings
    Rotation rotation[2]{};
    float width = 0, height = 0;
};

// A body that went through in the last step(). Its place and speeds are the ones on the other side.
struct Crossing {
    Id body = 0;
    Id portal = 0;
    int side = 0;  // where it entered, 0 or 1
};

struct Hit {
    float fraction = 1;
    Id body = 0;
    Vector position{};
    Vector normal{};             // away from what was hit
    float depth = 0;             // how far it is inside at the start
    std::uint32_t material = 0;  // Material::id
    std::int32_t part = 0;       // which piece or triangle, from 0
};

class Engine;

class World {
public:
    ~World();
    World(const World &) = delete;
    World &operator=(const World &) = delete;

    std::size_t bodies() const;
    void tune(Tuning tuning, double value);

    // 0 if the world is full or the shape does not fit to the kind.
    Id add(const BodySettings &settings);
    // Everything below is `false` if there is no such body or it is of the wrong kind. What lies on a body wakes up if it goes away or changes.
    // A quiet removal wakes nobody: something else is already in its place.
    bool remove(Id body, bool quiet = false);
    // A frozen body does not move and carries others like a wall. Parked is the same, but the change wakes nobody, not even the body itself.
    bool set(Id body, Property property, double value);
    bool set_shape(Id body, ShapePtr shape);
    // Puts it there, without a way.
    bool place(Id body, const Vector &position, const Rotation &rotation);
    // Kinematic: is there after this time, 0 is the next step. Faster than 500 m/s it jumps, without a way.
    bool carry(Id body, const Vector &position, const Rotation &rotation, float seconds);
    // Dynamic
    bool set_velocity(Id body, const Vector &velocity);
    bool set_spin(Id body, const Vector &spin);
    bool push(Id body, const Vector &impulse, const std::optional<Vector> &position);
    bool force(Id body, const Vector &force, const std::optional<Vector> &position);  // for the next step
    bool set_gravity(Id body, const std::optional<Vector> &gravity);
    bool pull(Id body, const Target &target);
    // The body of a walker that other code moves: call it for every step. It never turns or falls. How the walker gets faster by itself
    // costs nothing. With something in its way the masses and speeds of both decide, and only `force` brings it back to its way.
    // It holds what lies on it, whatever that weighs. release() ends it.
    bool follow(Id body, const Walk &walk);
    // How much others changed the speed of a body that follows in the last step(), units per second.
    std::optional<Vector> struck(Id body) const;
    bool release(Id body);
    bool wake(Id body);
    bool sleep(Id body);
    std::optional<State> find(Id body) const;  // Slept if it rests
    float mass(Id body) const;
    // Wakes everything that touches the box.
    void wake(const Vector &mins, const Vector &maxs);

    // `parts` steps with an equal part of the time. Less than 0.1 ms does nothing.
    Step step(float seconds, int parts);
    // Everything that moved since the last call, sorted by body. The same again without a step in between.
    void moved(std::vector<State> &out);
    // Of the last step.
    const std::vector<Contact> &contacts() const;

    // Dynamic bodies go through as if both rooms were one, on both sides at the same time if they are large: also in stacks and with things that
    // lie on them. The wall behind an opening does not have to have a hole. Not for the ones of walkers: they and all other things only see the
    // wall. 0 if the size is not usable or the world is full.
    // restore() and correct() do not bring back portals that were closed since then.
    Id open_portal(const PortalSettings &settings);
    // What is halfway goes to the side of its middle and is pushed out of the wall.
    bool close_portal(Id portal);
    const std::vector<Crossing> &crossings() const;

    // Keeps how everything moves right now under this number, to repeat the steps since then with better knowledge. Later numbers are
    // forgotten, and the oldest ones above `most`.
    void save(std::int64_t number, std::size_t most);
    // Brings back places, speeds, rest and what the solver knows: the same steps give the same bits again. What code changed since then
    // stays: properties, shapes, gravity, targets of pull(), new and removed bodies. New ones stay where they are. `false` without this number.
    bool restore(std::int64_t number);
    // Goes back to the number, takes over better known places, speeds and rest ( like find() tells them ), and repeats everything since then:
    // step(), place(), carry(), follow(), wake(), sleep(), speeds, pushes and forces. All later numbers are saved again. New bodies stay as
    // they are now, contacts() has nothing from the past. Nothing happens if all places were right up to the tolerance in units, speeds up to
    // 20 times as much per second. `heard` is where others rested when they were last heard of: if something was wrong they go back there in
    // the same go, if they were slow and near. A pile that is repaired one by one pushes itself apart again and again.
    Correction correct(std::int64_t number, const std::vector<State> &states, float tolerance = 0, const std::vector<State> &heard = {});
    std::size_t saved() const;  // bytes of all numbers

    // The nearest hit on the way from `from` to `from + way`.
    std::optional<Hit> ray(const Vector &from, const Vector &way, const Filter &filter) const;
    // Moves the shape along the way. Meshes can only be hit.
    std::optional<Hit> sweep(const Shape &shape, const Vector &from, const Rotation &rotation, const Vector &way, const Filter &filter) const;
    std::optional<Hit> sweep_box(const Vector &mins, const Vector &maxs, const Vector &from, const Vector &way, const Filter &filter) const;
    // The bodies that reach into the shape, sorted. Those that only lie against it do not.
    std::vector<Id> touching(const Shape &shape, const Vector &position, const Rotation &rotation, const Filter &filter) const;
    std::vector<Id> touching_box(const Vector &mins, const Vector &maxs, const Filter &filter) const;

private:
    friend class Engine;
    struct Inner;
    explicit World(std::unique_ptr<Inner> inner);
    std::unique_ptr<Inner> inner_;
};

// What all worlds of one thread share: the threads that help and memory for a step.
class Engine {
public:
    explicit Engine(int threads);
    ~Engine();
    Engine(const Engine &) = delete;
    Engine &operator=(const Engine &) = delete;

    std::unique_ptr<World> open(const WorldSettings &settings);

    struct Shared;

private:
    std::unique_ptr<Shared> shared_;
};

// Finite and not far outside of what a world can have. All functions above need such numbers, impulses and forces can be larger.
bool is_usable(const Vector &vector);
bool is_usable(const Rotation &rotation);
bool is_strength(const Vector &vector);

}  // namespace lucid::physics
