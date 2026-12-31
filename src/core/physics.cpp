// Jolt has no RTTI, so this file is built without it too.
#include "physics.hpp"

#include <Jolt/Jolt.h>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/UnorderedSet.h>
#include <Jolt/Geometry/ClipPoly.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Body/MassProperties.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/NarrowPhaseQuery.h>
#include <Jolt/Physics/Collision/GroupFilter.h>
#include <Jolt/Physics/Collision/PhysicsMaterial.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Constraints/TwoBodyConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/StateRecorder.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <iterator>
#include <map>
#include <mutex>
#include <tuple>
#include <utility>

namespace lucid::physics {

namespace {

constexpr float kMeter = 39.3700787f;    // units
constexpr float kFar = 4.0e6f;           // units, about 100 km: a body that gets there is lost
constexpr float kMostSpeed = 500;        // meters per second, more is not possible for Jolt
constexpr float kMostForce = 1e12f;
constexpr float kShortest = 1e-4f;       // seconds of a step: ways get divided by it
constexpr float kMostChange = 1e7f;      // of a speed or a spin in one second, more overflows
constexpr std::size_t kMostContacts = 65536;  // in one step that are told
constexpr std::int32_t kMostCorners = 1024;   // of one piece, inner ones too
constexpr float kLying = 0.02f;               // meters: so close to something it lies on it, the solver keeps contacts up to here
constexpr std::size_t kMostSurfaces = 32;     // of a mesh
constexpr float kEnter = 0.03f, kLeave = 0.06f;  // meters in front of a portal: a body has its second half from here on, and until there
constexpr float kEdge = 0.02f;                // meters: contacts so close to the opening belong to both sides, walls so close to it are the one with the hole
constexpr float kFrame = 2.5f, kFrameDepth = 1;  // meters: how far the wall goes around an opening for what is in it
constexpr JPH::uint kPortalSteps = 20;        // of the solver for everything that touches a body in a portal: with the usual 10 some stacks fall
constexpr JPH::uint kSpare = 1024;            // bodies that a world needs for itself

JPH::Vec3 meters(const Vector &v) { return JPH::Vec3(v.x, v.y, v.z) / kMeter; }
JPH::Vec3 plain(const Vector &v) { return {v.x, v.y, v.z}; }
Vector units(JPH::Vec3Arg v) { return {v.GetX() * kMeter, v.GetY() * kMeter, v.GetZ() * kMeter}; }
Vector plain(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
JPH::Quat quat(const Rotation &r) { return JPH::Quat(r.x, r.y, r.z, r.w).Normalized(); }
Rotation rotation_of(JPH::QuatArg q) { return {q.GetX(), q.GetY(), q.GetZ(), q.GetW()}; }

// Once for the process and before anything of Jolt exists. Never undone: another state can still use it.
bool prepare() {
    static const bool ready = [] {
        JPH::RegisterDefaultAllocator();
#if defined(JPH_ENABLE_ASSERTS)
        JPH::AssertFailed = [](const char *expression, const char *message, const char *file, JPH::uint line) {
            // two that doubt shapes that are nearly flat: make_piece() and set_mass() look at what came out. The last one is Step::overflow
            if (std::strstr(file, "ConvexHullBuilder") != nullptr || std::strstr(file, "EigenValueSymmetric") != nullptr || std::strstr(expression, "EPhysicsUpdateError") != nullptr) return false;
            std::fprintf(stderr, "%s:%u: ( %s ) %s\n", file, line, expression, message == nullptr ? "" : message);
            return true;  // stops here
        };
#endif
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
        return true;
    }();
    return ready;
}

class Surface final : public JPH::PhysicsMaterial {
public:
    explicit Surface(const Material &material) : values(material) {}
    const Material values;
};

// The upper half of the user data tells what belongs to the world itself: the number of the body if this is its second half.
constexpr std::uint32_t kFrameOwner = ~0u;
std::uint32_t owner_of(const JPH::Body &body) { return static_cast<std::uint32_t>(body.GetUserData() >> 32); }
Id id_of(const JPH::Body &body) {
    const std::uint32_t owner = owner_of(body);
    return owner == 0 || owner == kFrameOwner ? body.GetID().GetIndexAndSequenceNumber() + 1 : owner;
}

const Material &surface_of(const JPH::Body &body, const JPH::SubShapeID &part) {
    // every shape is made by build(), so there are no other materials
    return static_cast<const Surface *>(body.GetShape()->GetMaterial(part))->values;
}

float combine_friction(const JPH::Body &a, const JPH::SubShapeID &part_a, const JPH::Body &b, const JPH::SubShapeID &part_b) {
    return surface_of(a, part_a).friction * surface_of(b, part_b).friction * a.GetFriction() * b.GetFriction();
}

float combine_elasticity(const JPH::Body &a, const JPH::SubShapeID &part_a, const JPH::Body &b, const JPH::SubShapeID &part_b) {
    return std::min(surface_of(a, part_a).elasticity * surface_of(b, part_b).elasticity * a.GetRestitution() * b.GetRestitution(), 1.0f);
}

class Groups final : public JPH::GroupFilter {
public:
    bool CanCollide(const JPH::CollisionGroup &a, const JPH::CollisionGroup &b) const override { return a.GetGroupID() != b.GetGroupID(); }
};

// Every different combination of what a body is and collides with gets a number, which is its layer for Jolt.
class Layers final : public JPH::BroadPhaseLayerInterface, public JPH::ObjectVsBroadPhaseLayerFilter, public JPH::ObjectLayerPairFilter {
public:
    struct Entry {
        bool moves;
        std::uint32_t layers, mask;
        auto tie() const { return std::tie(moves, layers, mask); }
        bool operator<(const Entry &other) const { return tie() < other.tie(); }
    };

    std::optional<JPH::ObjectLayer> find(const Entry &entry) {
        const auto known = numbers_.find(entry);
        if (known != numbers_.end()) return known->second;
        if (entries_.size() >= 65535) return std::nullopt;
        const auto number = static_cast<JPH::ObjectLayer>(entries_.size());
        entries_.push_back(entry);
        numbers_.emplace(entry, number);
        return number;
    }
    const Entry &entry(JPH::ObjectLayer layer) const { return entries_[layer]; }

    JPH::uint GetNumBroadPhaseLayers() const override { return 2; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override { return JPH::BroadPhaseLayer(entries_[layer].moves ? 1 : 0); }
    bool ShouldCollide(JPH::ObjectLayer layer, JPH::BroadPhaseLayer other) const override {
        return entries_[layer].moves || other == JPH::BroadPhaseLayer(1);
    }
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
        const Entry &first = entries_[a], &second = entries_[b];
        return (first.moves || second.moves) && (first.layers & second.mask) != 0 && (second.layers & first.mask) != 0;
    }

private:
    std::vector<Entry> entries_;
    std::map<Entry, JPH::ObjectLayer> numbers_;
};

// The memory that a step needs and gives back. Grows to what the largest step so far needed.
class Scratch final : public JPH::TempAllocator {
public:
    Scratch() { resize(4u << 20); }
    ~Scratch() override { JPH::AlignedFree(base_); }

    void *Allocate(JPH::uint size) override {
        if (size == 0) return nullptr;
        const std::size_t whole = (static_cast<std::size_t>(size) + 15) & ~std::size_t{15};
        used_ += whole;
        peak_ = std::max(peak_, used_);
        if (whole <= size_ - top_) {
            void *address = base_ + top_;
            top_ += whole;
            return address;
        }
        return JPH::AlignedAllocate(whole, 16);
    }

    void Free(void *address, JPH::uint size) override {
        if (address == nullptr) return;
        const std::size_t whole = (static_cast<std::size_t>(size) + 15) & ~std::size_t{15};
        used_ -= whole;
        auto *bytes = static_cast<std::uint8_t *>(address);
        if (bytes >= base_ && bytes < base_ + size_) {
            top_ -= whole;  // the last one is always freed first
        } else {
            JPH::AlignedFree(address);
        }
    }

    // between two steps
    void settle() {
        if (peak_ > size_) resize(peak_ + peak_ / 4);
    }

private:
    void resize(std::size_t size) {
        if (base_ != nullptr) JPH::AlignedFree(base_);
        base_ = static_cast<std::uint8_t *>(JPH::AlignedAllocate(size, 16));
        size_ = base_ == nullptr ? 0 : size;
    }

    std::uint8_t *base_ = nullptr;
    std::size_t size_ = 0, top_ = 0, used_ = 0, peak_ = 0;
};

// Collects who came together. Called by all threads of a step.
class Listener final : public JPH::ContactListener {
public:
    void OnContactAdded(const JPH::Body &a, const JPH::Body &b, const JPH::ContactManifold &manifold, JPH::ContactSettings &) override {
        const JPH::RVec3 position = manifold.GetWorldSpaceContactPointOn1(0);
        const float approach = (a.GetPointVelocity(position) - b.GetPointVelocity(position)).Dot(manifold.mWorldSpaceNormal);
        if (!(approach > hit_speed)) return;
        Contact contact;
        // the edge of a portal is no body
        if (owner_of(a) == kFrameOwner || owner_of(b) == kFrameOwner) return;
        contact.first = id_of(a);
        contact.second = id_of(b);
        contact.position = units(JPH::Vec3(position));
        contact.normal = plain(-manifold.mWorldSpaceNormal);
        contact.speed = approach * kMeter;
        std::lock_guard<std::mutex> lock(mutex_);
        if (contacts.size() < kMostContacts) contacts.push_back(contact);
    }

    // The threads find them in any order: the hardest one of each pair, sorted.
    void settle() {
        const auto key = [](const Contact &c) { return std::make_tuple(c.first, c.second, -c.speed, c.position.x, c.position.y, c.position.z); };
        std::sort(contacts.begin(), contacts.end(), [&](const Contact &a, const Contact &b) { return key(a) < key(b); });
        contacts.erase(std::unique(contacts.begin(), contacts.end(), [](const Contact &a, const Contact &b) { return a.first == b.first && a.second == b.second; }), contacts.end());
    }

    std::vector<Contact> contacts;
    float hit_speed = 30 / kMeter;

private:
    std::mutex mutex_;
};

class Chosen final : public JPH::BodyFilter {
public:
    explicit Chosen(const Filter &filter) : filter_(filter) {}
    bool ShouldCollideLocked(const JPH::Body &body) const override {
        if ((static_cast<std::uint32_t>(body.GetUserData()) & filter_.mask) == 0) return false;
        return std::find(filter_.ignored.begin(), filter_.ignored.end(), id_of(body)) == filter_.ignored.end();
    }

private:
    const Filter &filter_;
};

// Dynamic bodies that are not in a sorted list and can collide with this one.
class Loose final : public JPH::BodyFilter {
public:
    Loose(const JPH::Body &base, const std::vector<JPH::BodyID> &known) : base_(base), known_(known) {}
    bool ShouldCollide(const JPH::BodyID &body) const override { return !std::binary_search(known_.begin(), known_.end(), body); }
    bool ShouldCollideLocked(const JPH::Body &body) const override { return body.IsDynamic() && owner_of(body) == 0 && base_.GetCollisionGroup().CanCollide(body.GetCollisionGroup()); }

private:
    const JPH::Body &base_;
    const std::vector<JPH::BodyID> &known_;
};

// How much smaller a shape is made for queries. Where two only touch, Jolt can not tell the side: with this they are 0.004 units
// apart, a box can be moved along the floor that it stands on.
float shrink_of(const JPH::Shape &shape) { return std::min(1e-4f / std::max(shape.GetInnerRadius(), 1e-5f), 0.02f); }

// What pushes a body in every step.
struct Drive {
    std::optional<JPH::Vec3> gravity{};
    float fall = 0;  // how fast it fell in the last step
    JPH::Vec3 force = JPH::Vec3::sZero(), torque = JPH::Vec3::sZero();  // for one step
    bool pushed = false;

    bool pulled = false;
    JPH::Vec3 goal = JPH::Vec3::sZero();
    std::optional<JPH::Quat> goal_rotation{};
    float max_speed = 0, max_spin = 0, max_force = 0;

    bool carried = false, arrived = false;
    float time = 0;

    bool follows = false, blocked = false;  // with `goal` and `max_force`
    JPH::Vec3 mark = JPH::Vec3::sZero();    // where the walker is in this part of a step, in the end at the goal
    JPH::Vec3 wish = JPH::Vec3::sZero(), way = JPH::Vec3::sZero(), sent = JPH::Vec3::sZero(), struck = JPH::Vec3::sZero();
    JPH::Vec3 taken = JPH::Vec3::sZero();  // for one step

    bool empty() const { return !gravity && !pushed && !pulled && !carried && !follows; }
};

// One way through a portal.
struct Turn {
    JPH::Quat rotation = JPH::Quat::sIdentity();
    JPH::Vec3 shift = JPH::Vec3::sZero();
    JPH::Vec3 operator()(JPH::Vec3Arg position) const { return rotation * position + shift; }
};

struct Portal {
    JPH::Vec3 at[2];
    JPH::Quat rotation[2];
    Turn turn[2];  // from this side to the other one
    float width = 0, height = 0;  // half of it
    JPH::BodyID frames[2];  // the wall around it, only for what is in it

    JPH::Vec3 front(int side) const { return rotation[side].RotateAxisX(); }
};

// A body seen from an opening: where the middle of its box is and how far that reaches.
struct Look {
    Look(const JPH::Body &body, const Portal &portal, int side) {
        const JPH::AABox box = body.GetShape()->GetLocalBounds();
        const JPH::Quat turn = portal.rotation[side].Conjugated();
        const JPH::Quat own = turn * body.GetRotation();
        middle = turn * (JPH::Vec3(body.GetCenterOfMassPosition()) - portal.at[side]) + own * box.GetCenter();
        const JPH::Vec3 half = box.GetExtent();
        reach = own.RotateAxisX().Abs() * half.GetX() + own.RotateAxisY().Abs() * half.GetY() + own.RotateAxisZ().Abs() * half.GetZ();
    }
    float front() const { return middle.GetX() + reach.GetX(); }  // how far it sticks out into the room

    JPH::Vec3 middle, reach;
};

// Both halves of a body in a portal have the same speed and place, as far as that is possible with the portal in between. They have the same mass, so
// the mean of both is exact and needs nothing from the last step.
class Tie final : public JPH::TwoBodyConstraint {
public:
    Tie(JPH::Body &body, JPH::Body &half, const Turn &turn) : TwoBodyConstraint(body, half, Settings()), turn_(turn), back_(turn.rotation.Conjugated()) {
        SetNumVelocityStepsOverride(kPortalSteps);
        SetConstraintPriority(body.GetID().GetIndex());  // the order may not depend on what was there before
    }

    JPH::EConstraintSubType GetSubType() const override { return JPH::EConstraintSubType::User1; }
    void NotifyShapeChanged(const JPH::BodyID &, JPH::Vec3Arg) override {}
    void ResetWarmStart() override {}
    void SetupVelocityConstraint(float) override {}
    void WarmStartVelocityConstraint(float) override {}
    bool SolveVelocityConstraint(float) override {
        const JPH::Vec3 speed = (turn_.rotation * mBody1->GetLinearVelocity() - mBody2->GetLinearVelocity()) * 0.5f;
        const JPH::Vec3 spin = (turn_.rotation * mBody1->GetAngularVelocity() - mBody2->GetAngularVelocity()) * 0.5f;
        mBody2->SetLinearVelocity(mBody2->GetLinearVelocity() + speed);
        mBody2->SetAngularVelocity(mBody2->GetAngularVelocity() + spin);
        mBody1->SetLinearVelocity(mBody1->GetLinearVelocity() - back_ * speed);
        mBody1->SetAngularVelocity(mBody1->GetAngularVelocity() - back_ * spin);
        return !speed.IsNearZero() || !spin.IsNearZero();
    }
    bool SolvePositionConstraint(float, float) override {
        const JPH::Vec3 way = (turn_(JPH::Vec3(mBody1->GetCenterOfMassPosition())) - JPH::Vec3(mBody2->GetCenterOfMassPosition())) * 0.5f;
        const JPH::Vec3 turn = (turn_.rotation * mBody1->GetRotation() * mBody2->GetRotation().Conjugated()).EnsureWPositive().GetXYZ();  // half of the angle
        mBody2->AddPositionStep(way);
        mBody2->AddRotationStep(turn);
        mBody1->SubPositionStep(back_ * way);
        mBody1->SubRotationStep(back_ * turn);
        return !way.IsNearZero() || !turn.IsNearZero();
    }
    JPH::Mat44 GetConstraintToBody1Matrix() const override { return JPH::Mat44::sIdentity(); }
    JPH::Mat44 GetConstraintToBody2Matrix() const override { return JPH::Mat44::sIdentity(); }
    JPH::Ref<JPH::ConstraintSettings> GetConstraintSettings() const override { return nullptr; }

private:
    struct Settings final : JPH::TwoBodyConstraintSettings {
        JPH::TwoBodyConstraint *Create(JPH::Body &, JPH::Body &) const override { return nullptr; }
    };

    Turn turn_;
    JPH::Quat back_;
};

// The second half of a body that was in a portal once. It is only in the world while the body is in one.
struct Twin {
    JPH::BodyID half{};
    Id portal = 0;  // 0: in none
    int side = 0;   // where the body is, its half is on the other one
    bool is_fresh = false;  // what it touched until now does not count any more
    JPH::Ref<Tie> tie{};
    // as it is outside of a step
    float inverse_mass = 0, gravity = 1;
    JPH::Vec3 inverse_inertia = JPH::Vec3::sZero();
    JPH::EMotionQuality quality = JPH::EMotionQuality::Discrete;
};

// What a body has to do with a portal, by its index.
struct Across {
    const Portal *portal = nullptr;
    int side = 0;
    bool is_frame = false;
};

// Lets only contacts through that are in front of an opening.
class Cut final : public JPH::CollideShapeCollector {
public:
    // `offset`: how far the base of the contacts is in front, `edge`: how far a contact has to be
    Cut(JPH::CollideShapeCollector &out, JPH::Vec3Arg normal, float offset, float edge) : JPH::CollideShapeCollector(out), out_(out), normal_(normal), level_(edge - offset) {}
    void AddHit(const JPH::CollideShapeResult &hit) override {
        JPH::CollideShapeResult cut = hit;
        if (hit.mShape2Face.size() >= 3) {
            cut.mShape2Face.clear();
            JPH::ClipPolyVsPlane(hit.mShape2Face, normal_ * level_, normal_, cut.mShape2Face);
            if (cut.mShape2Face.size() < 3) return;
        } else if (normal_.Dot(hit.mContactPointOn2) < level_) {
            return;
        }
        if (hit.mShape1Face.size() >= 3) {
            cut.mShape1Face.clear();
            JPH::ClipPolyVsPlane(hit.mShape1Face, normal_ * level_, normal_, cut.mShape1Face);
            if (cut.mShape1Face.size() < 3) return;
        }
        out_.AddHit(cut);
        UpdateEarlyOutFraction(out_.GetEarlyOutFraction());
    }

private:
    JPH::CollideShapeCollector &out_;
    JPH::Vec3 normal_;
    float level_;
};

// What the solver knows, in memory that is used again.
class Recorder final : public JPH::StateRecorder {
public:
    explicit Recorder(std::vector<std::uint8_t> &data, std::size_t at = 0) : data_(data), at_(at) {}
    void ReadBytes(void *out, std::size_t size) override {
        if (size > data_.size() - at_) {
            failed_ = true;
            std::memset(out, 0, size);
            return;
        }
        std::memcpy(out, data_.data() + at_, size);
        at_ += size;
    }
    void WriteBytes(const void *in, std::size_t size) override {
        const auto *bytes = static_cast<const std::uint8_t *>(in);
        data_.insert(data_.end(), bytes, bytes + size);
    }
    bool IsEOF() const override { return at_ >= data_.size(); }
    bool IsFailed() const override { return failed_; }

private:
    std::vector<std::uint8_t> &data_;
    std::size_t at_;
    bool failed_ = false;
};

// Something that was done to a world, to do it again.
struct Input {
    enum class Kind : std::uint8_t { Place, Carry, Velocity, Spin, Push, Force, Follow, Wake, Sleep, Step };
    Kind kind = Kind::Step;
    bool has_other = false;
    int parts = 1;
    float number = 0;  // seconds or a force
    Id body = 0;
    Vector vector{}, other{}, taken{};
    Rotation rotation{};
};

constexpr std::size_t kMostInputs = 65536;  // after one number

// One number of save().
struct Saved {
    struct Entry {
        JPH::BodyID body;
        std::uint32_t at = 0;  // where its state starts
        JPH::Vec3 center;      // of its mass, in the shape it had
        JPH::Vec3 position, velocity, spin;
        JPH::Quat rotation;
    };
    std::int64_t number = 0;
    std::uint32_t change = 0;  // the ones of the world up to here are in it
    std::vector<Entry> bodies{};
    std::size_t contacts = 0;  // where they start
    std::vector<std::uint8_t> data{};
    std::vector<std::pair<Id, Drive>> drives{};
    std::vector<JPH::BodyID> active{};
    struct Crossed {
        Id body = 0;
        JPH::BodyID half{};
        Id portal = 0;
        int side = 0;
        bool is_fresh = false;
    };
    std::vector<Crossed> crossed{};  // who was in a portal
    std::vector<Input> inputs{};  // since then, until the next number
    bool is_cut = false;          // that were too many

    std::size_t size() const { return data.size() + inputs.size() * sizeof(Input) + bodies.size() * sizeof(Entry) + drives.size() * sizeof(std::pair<Id, Drive>) + active.size() * sizeof(JPH::BodyID); }
};

// So fast that it can still stop there with this acceleration.
float approach_speed(float distance, float most, float acceleration, float time) {
    // a part of the force is left for corrections
    return std::min({distance / time, most, std::sqrt(1.6f * acceleration * distance)});
}

void limit(JPH::Vec3 &vector, float most) {
    // the square of its length has to fit too
    if (const float part = vector.Abs().ReduceMax(); part > 1e15f) vector *= 1e15f / part;
    const float length = vector.Length();
    if (length > most) vector *= most / length * 0.999999f;  // Jolt does not want it to be longer by rounding
}

// The speeds the body needs to get to its place. They only depend on speeds, not on how hard the solver pushes.
void pull_body(JPH::Body &body, const Drive &drive, JPH::Vec3Arg gravity, float time) {
    const float mass = 1 / body.GetMotionProperties()->GetInverseMass();
    const float acceleration = drive.max_force > 0 ? drive.max_force / mass : 1e9f;
    const float spare = std::max(acceleration - gravity.Length(), 1 / kMeter);

    const JPH::Quat rotation = body.GetRotation();
    const JPH::Vec3 way = drive.goal + drive.goal_rotation.value_or(rotation) * body.GetShape()->GetCenterOfMass() - JPH::Vec3(body.GetCenterOfMassPosition());
    const float distance = way.Length();
    const JPH::Vec3 velocity = body.GetLinearVelocity();
    JPH::Vec3 change = (distance > 0 ? way * (approach_speed(distance, drive.max_speed, spare, time) / distance) : JPH::Vec3::sZero()) - velocity;
    change -= gravity * time;  // the step adds it
    limit(change, acceleration * time);
    body.SetLinearVelocityClamped(velocity + change);

    float angle = 0;  // ATan2 of Jolt: the one of the system is not the same everywhere
    if (drive.goal_rotation) {
        JPH::Quat turn = *drive.goal_rotation * rotation.Conjugated();
        if (turn.GetW() < 0) turn = -turn;
        const JPH::Vec3 axis = turn.GetXYZ();
        const float sine = axis.Length();
        angle = 2 * JPH::ATan2(sine, turn.GetW());
        const float turn_acceleration = acceleration / std::max(body.GetShape()->GetLocalBounds().GetExtent().Length(), 1 / kMeter);
        const JPH::Vec3 spin = body.GetAngularVelocity();
        JPH::Vec3 turn_change = (sine > 1e-6f ? axis * (approach_speed(angle, drive.max_spin, turn_acceleration, time) / sine) : JPH::Vec3::sZero()) - spin;
        limit(turn_change, turn_acceleration * time);
        body.SetAngularVelocityClamped(spin + turn_change);
    }
    // at its place it may sleep, stuck behind something it may not
    if (distance > 0.5f / kMeter || angle > 0.01f) body.ResetSleepTimer();
}

// `way` is how fast the walker went by itself, `sent` how fast it would go if it did nothing.
void follow_walker(JPH::Body &body, Drive &drive, JPH::Vec3Arg gravity, float time) {
    const JPH::Vec3 velocity = body.GetLinearVelocity();
    JPH::Vec3 behind = drive.mark + body.GetShape()->GetCenterOfMass() - JPH::Vec3(body.GetCenterOfMassPosition());
    drive.mark += drive.way * time;
    JPH::Vec3 next = velocity;
    // with something in the way it keeps its speed: that is what hits the thing
    if (!drive.blocked) {
        const JPH::Vec3 change = drive.way - drive.sent;
        // what others changed already is not added again
        if (const float square = change.LengthSq(); square > 1e-10f) next += change * std::clamp((drive.way - velocity).Dot(change) / square, 0.0f, 1.0f);
    }
    // it holds whatever lies on it
    const float weight = gravity.Length();
    const JPH::Vec3 up = weight > 1e-6f ? gravity / -weight : JPH::Vec3::sZero();
    const float lifted = std::max((drive.way + behind / time - next).Dot(up), 0.0f);
    if (lifted > 0) {
        next += up * lifted;
        behind -= up * std::max(behind.Dot(up), 0.0f);
    }
    // the walker comes after the thing it pushes, so its body is ahead
    if (drive.blocked) {
        const float square = drive.wish.LengthSq(), ahead = behind.Dot(drive.wish);
        if (ahead < 0 && square > 1e-10f) behind -= drive.wish * (ahead / square);
    }
    const float acceleration = drive.max_force * body.GetMotionProperties()->GetInverseMass();
    const float distance = behind.Length();
    JPH::Vec3 missing = (drive.blocked ? drive.wish : drive.way) - next;
    if (distance > 1e-6f) missing += behind * (approach_speed(distance, kMostSpeed, acceleration, time) / distance);
    if (lifted > 0) missing -= up * std::min(missing.Dot(up), 0.0f);
    limit(missing, acceleration * time);
    body.SetLinearVelocityClamped(next + missing);
    body.SetAngularVelocity(JPH::Vec3::sZero());
    drive.sent = drive.way;
}

// The mass and how hard it is to turn. Jolt would divide by zero for a needle and take a ball of a meter for something small.
void set_mass(JPH::Body &body, float mass) {
    JPH::MassProperties properties = body.GetShape()->GetMassProperties();
    mass = std::clamp(mass > 0 ? mass : properties.mMass, 0.01f, 1e7f);
    properties.ScaleToMass(mass);
    const float size = std::max(body.GetShape()->GetLocalBounds().GetExtent().Length(), 0.001f);
    JPH::Mat44 turn = JPH::Mat44::sIdentity();
    JPH::Vec3 inertia = JPH::Vec3::sZero();
    // `false` also for NaN
    if (!properties.DecomposePrincipalMomentsOfInertia(turn, inertia) || !(inertia.ReduceMax() > 1e-6f * mass * size * size) || !(inertia.ReduceMax() < 1e30f)) {
        turn = JPH::Mat44::sIdentity();
        inertia = JPH::Vec3::sReplicate(0.4f * mass * size * size);
    }
    inertia = JPH::Vec3::sMax(inertia, JPH::Vec3::sReplicate(inertia.ReduceMax() * 1e-3f));
    body.GetMotionProperties()->SetInverseMass(1 / mass);
    body.GetMotionProperties()->SetInverseInertia(inertia.Reciprocal(), turn.GetQuaternion().Normalized());
}

bool in_range(float value, float most) { return value >= -most && value <= most; }  // false for NaN

}  // namespace

bool is_usable(const Vector &v) { return in_range(v.x, kFar) && in_range(v.y, kFar) && in_range(v.z, kFar); }

bool is_strength(const Vector &v) { return in_range(v.x, kMostForce) && in_range(v.y, kMostForce) && in_range(v.z, kMostForce); }

bool is_usable(const Rotation &r) {
    const float square = r.x * r.x + r.y * r.y + r.z * r.z + r.w * r.w;
    return square > 1e-6f && square < 1e6f;
}

// --- shapes

struct Shape::Data {
    JPH::ShapeRefC shape;
    std::size_t size = 0;
    bool mesh = false;
};

Shape::Shape(std::unique_ptr<Data> data) : data_(std::move(data)) {}
Shape::~Shape() = default;
std::size_t Shape::size() const { return data_->size; }
float Shape::volume() const { return data_->shape->GetVolume() * kMeter * kMeter * kMeter; }
float Shape::radius() const { return data_->shape->GetLocalBounds().GetExtent().Length() * kMeter; }
bool Shape::solid() const { return !data_->mesh; }

namespace {

struct ShapeFault {
    std::string text;
};

JPH::ShapeRefC take(const JPH::Shape::ShapeResult &result) {
    if (result.HasError()) throw ShapeFault{result.GetError().c_str()};
    return result.Get();
}

JPH::ShapeRefC moved_shape(JPH::Vec3Arg position, JPH::QuatArg rotation, const JPH::ShapeRefC &shape) {
    if (position == JPH::Vec3::sZero() && rotation == JPH::Quat::sIdentity()) return shape;
    return take(JPH::RotatedTranslatedShapeSettings(position, rotation, shape).Create());
}

// Not more than a quarter of the thinnest side is rounded.
JPH::Ref<JPH::BoxShape> make_box(JPH::Vec3Arg half, const JPH::PhysicsMaterial *surface) {
    if (!(half.ReduceMin() >= 0.0005f)) throw ShapeFault{"a box is too thin"};
    return new JPH::BoxShape(half, std::min(JPH::cDefaultConvexRadius, half.ReduceMin() * 0.25f), surface);
}

// A box that is not turned is much faster than a hull with 8 corners.
bool is_box(const JPH::Array<JPH::Vec3> &points, JPH::Vec3Arg low, JPH::Vec3Arg high) {
    if (points.size() != 8) return false;
    unsigned seen = 0;
    for (const JPH::Vec3 &point : points) {
        unsigned corner = 0;
        for (unsigned axis = 0; axis < 3; ++axis) {
            if (point[axis] == high[axis]) corner |= 1u << axis;
            else if (point[axis] != low[axis]) return false;
        }
        seen |= 1u << corner;
    }
    return seen == 255;
}

JPH::ShapeRefC make_piece(const JPH::Array<JPH::Vec3> &points, const JPH::RefConst<Surface> &surface, std::uint64_t number) {
    JPH::Vec3 low = points[0], high = points[0];
    for (const JPH::Vec3 &point : points) {
        low = JPH::Vec3::sMin(low, point);
        high = JPH::Vec3::sMax(high, point);
    }
    if (is_box(points, low, high)) {
        const JPH::Ref<JPH::BoxShape> box = make_box((high - low) * 0.5f, surface);
        box->SetDensity(surface->values.density);
        box->SetUserData(number);
        return moved_shape((low + high) * 0.5f, JPH::Quat::sIdentity(), box.GetPtr());
    }
    // it is made around the first corners, far ones lose precision
    JPH::ConvexHullShapeSettings settings(points, JPH::cDefaultConvexRadius, surface);
    settings.mUserData = number;
    settings.SetDensity(surface->values.density);
    const JPH::ShapeRefC hull = take(settings.Create());
    if (!(hull->GetVolume() > 1e-9f)) throw ShapeFault{"a piece is flat"};
    for (const JPH::Plane &plane : static_cast<const JPH::ConvexHullShape *>(hull.GetPtr())->GetPlanes()) {
        if (!plane.GetNormal().IsNormalized(1e-3f) || !std::isfinite(plane.GetConstant())) throw ShapeFault{"a piece is nearly flat"};
    }
    if (!(hull->GetInnerRadius() > 1e-5f)) throw ShapeFault{"a piece is nearly flat"};
    return hull;
}

JPH::ShapeRefC make(const ShapeJob &job) {
    if (job.materials.empty()) throw ShapeFault{"a shape needs a material"};
    std::vector<JPH::RefConst<Surface>> surfaces;
    for (const Material &material : job.materials) {
        if (!(material.friction >= 0 && material.friction <= 100 && material.elasticity >= 0 && material.elasticity <= 100 && material.density >= 0.01f && material.density <= 1e6f)) {
            throw ShapeFault{"a material has impossible values"};
        }
        surfaces.emplace_back(new Surface(material));
    }
    const auto surface = [&](std::size_t part) -> std::size_t {
        if (job.surfaces.empty()) return 0;
        const std::int32_t number = job.surfaces[part];
        if (number < 0 || static_cast<std::size_t>(number) >= surfaces.size()) throw ShapeFault{"unknown material"};
        return static_cast<std::size_t>(number);
    };

    if (job.kind == ShapeJob::Kind::Sphere || job.kind == ShapeJob::Kind::Capsule) {
        const float radius = job.radius / kMeter;
        if (!(radius >= 0.0005f && radius <= 10000)) throw ShapeFault{"the radius is not possible"};
        const float straight = job.kind == ShapeJob::Kind::Capsule ? job.height / kMeter / 2 - radius : 0;
        if (!(straight >= 0 && straight <= 10000)) throw ShapeFault{"the height has to be at least two times the radius"};
        if (straight < 0.0005f) {
            const JPH::Ref<JPH::SphereShape> sphere = new JPH::SphereShape(radius, surfaces[0]);
            sphere->SetDensity(job.materials[0].density);
            return sphere.GetPtr();
        }
        const JPH::Ref<JPH::CapsuleShape> capsule = new JPH::CapsuleShape(straight, radius, surfaces[0]);
        capsule->SetDensity(job.materials[0].density);
        return moved_shape(JPH::Vec3::sZero(), JPH::Quat::sRotation(JPH::Vec3::sAxisX(), JPH::JPH_PI / 2), capsule.GetPtr());
    }

    if (job.points.empty() || job.points.size() % 3 != 0) throw ShapeFault{"a corner needs three numbers"};
    for (const float value : job.points) {
        if (!in_range(value, kFar)) throw ShapeFault{"a corner is not usable"};
    }
    const std::size_t corners = job.points.size() / 3;
    const auto corner = [&](std::size_t i) { return JPH::Vec3(job.points[i * 3], job.points[i * 3 + 1], job.points[i * 3 + 2]) / kMeter; };

    if (job.kind == ShapeJob::Kind::Mesh) {
        if (job.triangles.empty() || job.triangles.size() % 3 != 0) throw ShapeFault{"a triangle needs three corners"};
        const std::size_t count = job.triangles.size() / 3;
        if (!job.surfaces.empty() && job.surfaces.size() != count) throw ShapeFault{"every triangle needs a material"};
        if (surfaces.size() > kMostSurfaces) throw ShapeFault{"a mesh can have 32 materials"};
        JPH::VertexList vertices;
        vertices.reserve(corners);
        for (std::size_t i = 0; i < corners; ++i) {
            JPH::Float3 vertex;
            corner(i).StoreFloat3(&vertex);
            vertices.push_back(vertex);
        }
        JPH::IndexedTriangleList triangles;
        triangles.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            std::array<std::uint32_t, 3> index{};
            for (std::size_t k = 0; k < 3; ++k) {
                const std::int32_t value = job.triangles[i * 3 + k];
                if (value < 0 || static_cast<std::size_t>(value) >= corners) throw ShapeFault{"a triangle has an unknown corner"};
                index[k] = static_cast<std::uint32_t>(value);
            }
            triangles.push_back(JPH::IndexedTriangle(index[0], index[1], index[2], static_cast<std::uint32_t>(surface(i)), static_cast<std::uint32_t>(i)));
        }
        JPH::PhysicsMaterialList list;
        for (const auto &entry : surfaces) list.push_back(entry.GetPtr());
        JPH::MeshShapeSettings settings(std::move(vertices), std::move(triangles), std::move(list));
        settings.mPerTriangleUserData = true;
        return take(settings.Create());
    }

    if (job.counts.empty()) throw ShapeFault{"a shape needs a piece"};
    if (!job.surfaces.empty() && job.surfaces.size() != job.counts.size()) throw ShapeFault{"every piece needs a material"};
    std::vector<JPH::ShapeRefC> pieces;
    std::size_t at = 0;
    JPH::Array<JPH::Vec3> points;
    for (std::size_t piece = 0; piece < job.counts.size(); ++piece) {
        const std::int32_t count = job.counts[piece];
        if (count < 4 || count > kMostCorners) throw ShapeFault{"a piece needs 4 to 1024 corners"};
        if (static_cast<std::size_t>(count) > corners - at) throw ShapeFault{"a piece has too few corners"};
        points.clear();
        for (std::int32_t i = 0; i < count; ++i) points.push_back(corner(at++));
        try {
            pieces.push_back(make_piece(points, surfaces[surface(piece)], piece));
        } catch (const ShapeFault &) {
            if (!job.lenient) throw;
        }
    }
    if (at != corners) throw ShapeFault{"corners without a piece"};
    if (pieces.empty()) throw ShapeFault{"all pieces are flat"};
    if (pieces.size() == 1) return pieces[0];
    JPH::StaticCompoundShapeSettings settings;
    for (const JPH::ShapeRefC &piece : pieces) settings.AddShape(JPH::Vec3::sZero(), JPH::Quat::sIdentity(), piece);
    return take(settings.Create());
}

}  // namespace

Built build(const ShapeJob &job) noexcept {
    try {
        prepare();
        auto data = std::make_unique<Shape::Data>();
        data->shape = make(job);
        data->mesh = job.kind == ShapeJob::Kind::Mesh;
        JPH::Shape::VisitedShapes visited;
        data->size = data->shape->GetStatsRecursive(visited).mSizeBytes;
        return {std::make_shared<const Shape>(std::move(data)), {}};
    } catch (const ShapeFault &fault) {
        return {nullptr, fault.text};
    } catch (const std::exception &fault) {
        return {nullptr, fault.what()};
    }
}

std::optional<Property> find_property(std::string_view name) {
    static constexpr std::pair<std::string_view, Property> kNames[] = {
        {"mass", Property::Mass},         {"friction", Property::Friction}, {"elasticity", Property::Elasticity}, {"damping", Property::Damping}, {"turn_damping", Property::TurnDamping},
        {"max_speed", Property::MaxSpeed}, {"max_spin", Property::MaxSpin},  {"contents", Property::Contents},     {"group", Property::Group},     {"fast", Property::Fast},
        {"frozen", Property::Frozen},     {"parked", Property::Parked},
    };
    for (const auto &[text, property] : kNames) {
        if (text == name) return property;
    }
    return std::nullopt;
}

std::optional<Tuning> find_tuning(std::string_view name) {
    static constexpr std::pair<std::string_view, Tuning> kNames[] = {
        {"gravity_x", Tuning::GravityX},     {"gravity_y", Tuning::GravityY}, {"gravity_z", Tuning::GravityZ},   {"sleep_speed", Tuning::SleepSpeed},
        {"sleep_time", Tuning::SleepTime},   {"hit_speed", Tuning::HitSpeed}, {"iterations", Tuning::Iterations},
    };
    for (const auto &[text, tuning] : kNames) {
        if (text == name) return tuning;
    }
    return std::nullopt;
}

// --- worlds

struct Engine::Shared {
    explicit Shared(int count) : threads(count) {}

    // Few bodies are done before other threads wake up.
    JPH::JobSystem &jobs(std::uint32_t awake) {
        if (threads <= 0 || awake < 64) {
            if (alone == nullptr) alone = std::make_unique<JPH::JobSystemSingleThreaded>(JPH::cMaxPhysicsJobs);
            return *alone;
        }
        if (pool == nullptr) pool = std::make_unique<JPH::JobSystemThreadPool>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, threads);
        return *pool;
    }

    int threads;
    bool ready = prepare();
    Scratch scratch;
    std::unique_ptr<JPH::JobSystemSingleThreaded> alone;
    std::unique_ptr<JPH::JobSystemThreadPool> pool;
};

struct World::Inner {
    Inner(Engine::Shared &engine, const WorldSettings &settings) : shared(engine) {
        const JPH::uint most = std::clamp<JPH::uint>(settings.bodies, 1, 65536);
        limit_bodies = most;
        system.Init(most + std::min(most, kSpare), 0, std::max<JPH::uint>(most * 8, 4096), std::max<JPH::uint>(most * 4, 4096), layers, layers, layers);
        system.SetGravity(meters(settings.gravity));
        system.SetCombineFriction(combine_friction);
        system.SetCombineRestitution(combine_elasticity);
        system.SetContactListener(&listener);
        JPH::PhysicsSettings tuned;
        tuned.mPointVelocitySleepThreshold = 2 / kMeter;  // with the 1.2 of Jolt some towers never rest
        tuned.mPenetrationSlop = 0.005f;  // how deep things rest in each other: with the 0.02 of Jolt 0.8 units, that can be seen
        system.SetPhysicsSettings(tuned);
    }

    ~Inner() {
        while (!twins.empty()) forget_twin(twins.begin()->first);
        JPH::BodyIDVector all;
        system.GetBodies(all);
        if (all.empty()) return;
        system.GetBodyInterfaceNoLock().RemoveBodies(all.data(), static_cast<int>(all.size()));
        system.GetBodyInterfaceNoLock().DestroyBodies(all.data(), static_cast<int>(all.size()));
    }

    JPH::BodyInterface &bodies() { return system.GetBodyInterfaceNoLock(); }

    JPH::Body *find(Id id) const {
        if (id == 0 || ((id - 1) & JPH::BodyID::cBroadPhaseBit) != 0) return nullptr;
        JPH::Body *body = system.GetBodyLockInterfaceNoLock().TryGetBody(JPH::BodyID(id - 1));
        return body != nullptr && owner_of(*body) == 0 ? body : nullptr;
    }
    JPH::Body *find_any(const JPH::BodyID &id) const { return id.IsInvalid() ? nullptr : system.GetBodyLockInterfaceNoLock().TryGetBody(id); }
    std::size_t own_bodies() const { return halves + portals.size() * 2; }
    JPH::Body *find_dynamic(Id id) const {
        JPH::Body *body = find(id);
        return body != nullptr && body->IsDynamic() ? body : nullptr;
    }
    // also a frozen one
    static bool is_frozen(const JPH::Body &body) { return body.IsStatic() && body.GetMotionPropertiesUnchecked() != nullptr; }

    // Only what can fall: an awake kinematic body wakes everything on it, a floor would do that for things far away.
    void wake_around(const JPH::AABox &box) {
        JPH::AABox near = box;
        near.ExpandBy(JPH::Vec3::sReplicate(0.05f));
        JPH::AllHitCollisionCollector<JPH::CollideShapeBodyCollector> found;
        system.GetBroadPhaseQuery().CollideAABox(near, found, JPH::SpecifiedBroadPhaseLayerFilter(JPH::BroadPhaseLayer(1)));
        for (const JPH::BodyID &id : found.mHits) {
            if (find_any(id)->IsDynamic()) bodies().ActivateBody(id);
        }
    }

    void forget_drive(Id id) {
        const auto found = drives.find(id);
        if (found != drives.end() && found->second.empty()) drives.erase(found);
    }

    void hold(const JPH::BodyID &id, ShapePtr shape) {
        if (shapes.size() <= id.GetIndex()) shapes.resize(id.GetIndex() + 1);
        shapes[id.GetIndex()] = std::move(shape);
        if (changes.size() <= id.GetIndex()) changes.resize(id.GetIndex() + 1);
        changes[id.GetIndex()].shape = ++change;
    }

    void log(const Input &input) {
        if (saved.empty()) return;
        Saved &last = saved.back();
        if (last.inputs.size() < kMostInputs) last.inputs.push_back(input);
        else last.is_cut = true;
    }

    void forget_after(std::int64_t number) {
        while (!saved.empty() && saved.back().number > number) drop(std::prev(saved.end()));
    }

    void drop(std::deque<Saved>::iterator entry) {
        if (spare.size() < 4) spare.push_back(std::move(*entry));
        saved.erase(entry);
    }

    void merge(std::vector<JPH::BodyID> &list, const std::vector<JPH::BodyID> &more) {
        if (more.empty()) return;
        merged.clear();
        std::set_union(list.begin(), list.end(), more.begin(), more.end(), std::back_inserter(merged));
        std::swap(list, merged);
    }

    // The next step or restore() starts a new list if somebody has the last one.
    void begin_moved() {
        if (!is_read) return;
        is_read = false;
        changed.clear();
        lost.clear();
    }

    std::vector<JPH::BodyID> awake() const {
        JPH::BodyIDVector active_now;
        system.GetActiveBodies(JPH::EBodyType::RigidBody, active_now);
        std::vector<JPH::BodyID> sorted;
        for (const JPH::BodyID &id : active_now) {
            if (halves == 0 || owner_of(*find_any(id)) == 0) sorted.push_back(id);
        }
        std::sort(sorted.begin(), sorted.end());
        return sorted;
    }

    void destroy(JPH::BodyID id) {  // a copy: the one of the body goes with it
        bodies().RemoveBody(id);
        bodies().DestroyBody(id);
        shapes[id.GetIndex()] = nullptr;
    }

    void remove(JPH::Body &body, bool quiet) {
        const JPH::BodyID id = body.GetID();
        const JPH::AABox box = body.GetWorldSpaceBounds();
        drives.erase(id.GetIndexAndSequenceNumber() + 1);
        forget_twin(id.GetIndexAndSequenceNumber() + 1);
        destroy(id);
        if (!quiet) wake_around(box);
    }

    // All bodies that lie on this one, and on those.
    std::vector<JPH::Body *> riders_of(const JPH::Body &base) const {
        JPH::CollideShapeSettings settings;
        settings.mMaxSeparationDistance = kLying;
        settings.mActiveEdgeMode = JPH::EActiveEdgeMode::CollideWithAll;
        const JPH::SpecifiedBroadPhaseLayerFilter moving(JPH::BroadPhaseLayer(1));
        std::vector<JPH::Body *> riders;
        std::vector<JPH::BodyID> known, found;
        const JPH::Body *below = &base;
        for (std::size_t next = 0;; below = riders[next++]) {
            JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> hits;
            const JPH::DefaultObjectLayerFilter layer(layers, below->GetObjectLayer());
            const JPH::RMat44 center = below->GetCenterOfMassTransform();
            system.GetNarrowPhaseQueryNoLock().CollideShape(below->GetShape(), JPH::Vec3::sReplicate(1), center, settings, center.GetTranslation(), hits, moving, layer, Loose(base, known));
            found.clear();
            for (const auto &hit : hits.mHits) {
                const JPH::Body *body = find(hit.mBodyID2.GetIndexAndSequenceNumber() + 1);
                const auto drive = drives.find(hit.mBodyID2.GetIndexAndSequenceNumber() + 1);
                if (drive != drives.end() && (drive->second.pulled || drive->second.follows)) continue;
                const JPH::Vec3 down = drive == drives.end() ? system.GetGravity() * body->GetMotionProperties()->GetGravityFactor() : gravity_of(*body, drive->second);
                const JPH::Vec3 side = hit.mPenetrationAxis;  // out of the lower one
                if (-side.Dot(down) > 0.5f * side.Length() * down.Length()) found.push_back(hit.mBodyID2);
            }
            std::sort(found.begin(), found.end());
            found.erase(std::unique(found.begin(), found.end()), found.end());
            for (const JPH::BodyID &id : found) riders.push_back(find(id.GetIndexAndSequenceNumber() + 1));
            known.insert(known.end(), found.begin(), found.end());
            std::sort(known.begin(), known.end());
            if (next >= riders.size()) return riders;
        }
    }

    // Solves start + angle x start = end.
    static JPH::Vec3 start_of(JPH::Vec3Arg end, JPH::Vec3Arg angle) {
        const float square = angle.LengthSq();
        return (end - angle.Cross(end) + angle * angle.Dot(end)) / (1 + square);
    }

    // Moves a kinematic body in the next step. Friction alone needs time until what lies on it is as fast, so it gets the change at once.
    // The air moves with it: else drag takes a bit of the speed in every step, and what rolls does not stand still when the base stops.
    void carry(JPH::Body &base, Drive &drive, float time) {
        const JPH::Vec3 old_speed = base.GetLinearVelocity(), old_spin = base.GetAngularVelocity();
        if (drive.arrived) {
            // else it would go on with this speed
            bodies().SetLinearAndAngularVelocity(base.GetID(), JPH::Vec3::sZero(), JPH::Vec3::sZero());
            drive.carried = false;
        } else if (const float left = std::max(drive.time, time); (drive.goal - JPH::Vec3(base.GetPosition())).Length() > kMostSpeed * left) {
            // nothing can be hit that hard: this is a jump, and what lies on it stays behind
            const JPH::AABox before = base.GetWorldSpaceBounds();
            bodies().SetPositionAndRotation(base.GetID(), drive.goal, *drive.goal_rotation, JPH::EActivation::Activate);
            bodies().SetLinearAndAngularVelocity(base.GetID(), JPH::Vec3::sZero(), JPH::Vec3::sZero());
            drive.carried = false;
            wake_around(before);
            wake_around(base.GetWorldSpaceBounds());
            return;
        } else {
            bodies().MoveKinematic(base.GetID(), drive.goal, *drive.goal_rotation, left);
            drive.time -= time;
            drive.arrived = drive.time < time * 0.001f;
        }
        const JPH::Vec3 speed = base.GetLinearVelocity(), spin = base.GetAngularVelocity();
        const float turns = spin.Length();
        if (turns < 1e-5f && old_spin.LengthSq() < 1e-10f && speed.LengthSq() < 1e-6f && old_speed.LengthSq() < 1e-6f) return;

        const JPH::Quat turn = turns > 1e-5f ? JPH::Quat::sRotation(spin / turns, turns * time) : JPH::Quat::sIdentity();
        for (JPH::Body *rider : riders_of(base)) {
            const JPH::Vec3 arm(rider->GetCenterOfMassPosition() - base.GetCenterOfMassPosition());
            // a step goes straight on: from this start it ends at the right place of the circle
            const JPH::Vec3 start = start_of(turn * arm, spin * time);
            const JPH::Vec3 before = old_speed + old_spin.Cross(start_of(arm, old_spin * time)), now = speed + spin.Cross(start);
            const JPH::Vec3 velocity = rider->GetLinearVelocity();
            // something holds it back, only the friction pulls
            if (velocity.Dot(before) < 0.5f * before.LengthSq()) continue;
            bodies().ActivateBody(rider->GetID());
            const JPH::MotionProperties &motion = *rider->GetMotionProperties();
            const float kept = std::max(1 - motion.GetLinearDamping() * time, 0.5f), kept_spin = std::max(1 - motion.GetAngularDamping() * time, 0.5f);
            rider->SetLinearVelocityClamped(velocity + now / kept - before);
            rider->SetAngularVelocityClamped(rider->GetAngularVelocity() + spin / kept_spin - old_spin);
            if (const float length = (start - arm).Length(); length > 1e-6f && length < 0.05f) {
                bodies().SetPosition(rider->GetID(), rider->GetPosition() + start - arm, JPH::EActivation::DontActivate);
            }
        }
    }

    JPH::Vec3 gravity_of(const JPH::Body &body, const Drive &drive) const {
        return drive.gravity.value_or(system.GetGravity() * body.GetMotionProperties()->GetGravityFactor());
    }

    // before a step
    void drive(float time) {
        for (auto entry = drives.begin(); entry != drives.end();) {
            Drive &drive = entry->second;
            JPH::Body *body = find(entry->first);
            if (body == nullptr) {
                entry = drives.erase(entry);
                continue;
            }
            if (drive.carried && body->IsKinematic()) {
                carry(*body, drive, time);
            } else if (body->IsDynamic() && body->IsActive() && drive.follows) {
                follow_walker(*body, drive, drive.gravity.value_or(system.GetGravity()), time);
                drive.struck -= body->GetLinearVelocity();
            } else if (body->IsDynamic() && body->IsActive()) {
                if (drive.pulled) pull_body(*body, drive, gravity_of(*body, drive), time);
                if (drive.gravity) {
                    body->AddForce(*drive.gravity / body->GetMotionProperties()->GetInverseMass());
                    // weak gravity needs longer than the sleep timer to make it fast, nothing holds it as long as it gets faster
                    const float strength = drive.gravity->Length();
                    const float fall = strength > 0 ? body->GetLinearVelocity().Dot(*drive.gravity) / strength : 0;
                    if (strength > 0 && fall - drive.fall > 0.5f * strength * time) body->ResetSleepTimer();
                    drive.fall = fall;
                }
                if (drive.pushed) push(*body, drive.force, drive.torque, time);
            }
            ++entry;
        }
    }

    // The speeds are changed here: with forces, a strong one for something small overflows in Jolt.
    static void push(JPH::Body &body, JPH::Vec3Arg force, JPH::Vec3Arg torque, float time) {
        JPH::Vec3 change = force * body.GetMotionProperties()->GetInverseMass();
        JPH::Vec3 turn = body.GetMotionProperties()->MultiplyWorldSpaceInverseInertiaByVector(body.GetRotation(), torque);
        limit(change, kMostChange);
        limit(turn, kMostChange);
        body.SetLinearVelocityClamped(body.GetLinearVelocity() + change * time);
        body.SetAngularVelocityClamped(body.GetAngularVelocity() + turn * time);
    }

    // --- portals

    void set_across(const JPH::BodyID &id, const Across &value) {
        if (across.size() <= id.GetIndex()) across.resize(id.GetIndex() + 1);
        across[id.GetIndex()] = value;
    }
    Across across_of(const JPH::Body &body) const { return body.GetID().GetIndex() < across.size() ? across[body.GetID().GetIndex()] : Across{}; }

    // Called by all threads of a step.
    void collide(const JPH::Body &a, const JPH::Body &b, JPH::Mat44Arg center_a, JPH::Mat44Arg center_b, JPH::CollideShapeSettings &settings, JPH::CollideShapeCollector &out, const JPH::ShapeFilter &filter) const {
        const Across first = across_of(a), second = across_of(b);
        if (first.portal == nullptr && second.portal == nullptr) return JPH::PhysicsSystem::sDefaultSimCollideBodyVsBody(a, b, center_a, center_b, settings, out, filter);
        // else a half that is completely in the wall would be pushed out of it. Two that meet in the same opening are not in a wall
        const bool are_both = first.portal == second.portal && !first.is_frame && !second.is_frame;
        for (const auto &[body, place] : {std::pair{&a, &first}, std::pair{&b, &second}}) {
            if (!are_both && place->portal != nullptr && !place->is_frame && Look(*body, *place->portal, place->side).front() < kEdge) return;
        }
        if (first.is_frame || second.is_frame) {
            // both edges are the same one, so the half with the middle is enough. The other one is deep in the wall if something flat lies on the edge
            if (first.portal != second.portal || first.side != second.side || owner_of(first.is_frame ? b : a) != 0) return;
            return JPH::PhysicsSystem::sDefaultSimCollideBodyVsBody(a, b, center_a, center_b, settings, out, filter);
        }
        if (id_of(a) == id_of(b)) return;
        // the wall itself is where the frame is, so everything of the level there does not count
        const float edge = a.IsStatic() || b.IsStatic() ? kEdge : -kEdge;
        // contacts are told from the center of the first one
        const JPH::Vec3 base(a.GetCenterOfMassPosition());
        std::optional<Cut> cut_first, cut_second;
        JPH::CollideShapeCollector *last = &out;
        const auto add = [&](std::optional<Cut> &cut, const Across &place) {
            if (place.portal == nullptr) return;
            const JPH::Vec3 normal = place.portal->front(place.side);
            last = &cut.emplace(*last, normal, normal.Dot(base - place.portal->at[place.side]), edge);
        };
        add(cut_first, first);
        add(cut_second, second);
        JPH::PhysicsSystem::sDefaultSimCollideBodyVsBody(a, b, center_a, center_b, settings, *last, filter);
    }

    bool start_twin(JPH::Body &body, Id portal_id, int side) {
        const Portal &portal = portals.at(portal_id);
        const Id id = id_of(body);
        Twin &twin = twins[id];
        if (twin.half.IsInvalid()) {
            JPH::BodyCreationSettings settings = body.GetBodyCreationSettings();
            settings.mUserData = std::uint64_t{id} << 32 | static_cast<std::uint32_t>(body.GetUserData());
            settings.mMotionQuality = JPH::EMotionQuality::Discrete;
            const JPH::Body *half = bodies().CreateBody(settings);
            if (half == nullptr) {
                twins.erase(id);
                return false;
            }
            twin.half = half->GetID();
            ++halves;
            hold(twin.half, nullptr);
            changes[twin.half.GetIndex()].added = change;
        }
        bodies().AddBody(twin.half, JPH::EActivation::DontActivate);
        twin.portal = portal_id;
        twin.side = side;
        twin.is_fresh = true;
        join(body, twin, portal);
        place_half(body, twin, portal);
        return true;
    }

    void join(JPH::Body &body, Twin &twin, const Portal &portal) {
        if (twin.tie != nullptr) system.RemoveConstraint(twin.tie);
        twin.tie = new Tie(body, *find_any(twin.half), portal.turn[twin.side]);
        system.AddConstraint(twin.tie);
        set_across(body.GetID(), {&portal, twin.side});
        set_across(twin.half, {&portal, 1 - twin.side});
    }

    // Jolt takes every change of a place as a reason to stay awake. The solver changes them anyway, and up to here the broad phase does not have to know.
    void put(JPH::Body &body, JPH::Vec3Arg position, JPH::QuatArg rotation) {
        constexpr float kSmall = 1e-3f;
        if (position.IsClose(JPH::Vec3(body.GetPosition()), kSmall * kSmall) && rotation.IsClose(body.GetRotation(), kSmall * kSmall)) {
            body.SetPositionAndRotationInternal(position, rotation, false);
        } else {
            bodies().SetPositionAndRotation(body.GetID(), position, rotation, JPH::EActivation::DontActivate);
        }
    }

    void place_half(const JPH::Body &body, const Twin &twin, const Portal &portal) {
        const Turn &turn = portal.turn[twin.side];
        JPH::Body &half = *find_any(twin.half);
        const JPH::Quat rotation = (turn.rotation * body.GetRotation()).Normalized();
        put(half, turn(JPH::Vec3(body.GetPosition())), rotation);
        half.SetLinearVelocityClamped(turn.rotation * body.GetLinearVelocity());
        half.SetAngularVelocityClamped(turn.rotation * body.GetAngularVelocity());
    }

    // The body goes to where its half is, and the other way around.
    void swap(JPH::Body &body, Twin &twin, const Portal &portal) {
        const Turn &turn = portal.turn[twin.side];
        crossings.push_back({id_of(body), twin.portal, twin.side});
        const bool is_awake = body.IsActive();
        bodies().SetPositionAndRotation(body.GetID(), turn(JPH::Vec3(body.GetPosition())), (turn.rotation * body.GetRotation()).Normalized(), JPH::EActivation::DontActivate);
        if (is_awake) {
            body.SetLinearVelocityClamped(turn.rotation * body.GetLinearVelocity());
            body.SetAngularVelocityClamped(turn.rotation * body.GetAngularVelocity());
        }
        twin.side = 1 - twin.side;
        join(body, twin, portal);
        place_half(body, twin, portal);
        twin.is_fresh = true;
    }

    void stop_twin(Twin &twin, bool is_restored = false) {
        if (twin.portal == 0) return;
        system.RemoveConstraint(twin.tie);
        twin.tie = nullptr;
        twin.portal = 0;
        if (across.size() > twin.half.GetIndex()) {
            const Id id = owner_of(*find_any(twin.half));
            set_across(JPH::BodyID(id - 1), {});
            set_across(twin.half, {});
            if (!is_restored && find_any(JPH::BodyID(id - 1)) != nullptr) bodies().InvalidateContactCache(JPH::BodyID(id - 1));
        }
        bodies().RemoveBody(twin.half);
    }

    void forget_twin(Id id) {
        const auto found = twins.find(id);
        if (found == twins.end()) return;
        stop_twin(found->second);
        bodies().DestroyBody(found->second.half);
        --halves;
        twins.erase(found);
    }

    bool can_cross(Id id, const JPH::Body *body) const {
        if (body == nullptr || !body->IsDynamic()) return false;
        const auto drive = drives.find(id);
        return drive == drives.end() || !drive->second.follows;
    }

    // Is it in the opening, or will it be there in this step?
    static bool enters(const JPH::Body &body, const Portal &portal, int side, float time) {
        const Look look(body, portal, side);
        const JPH::Vec3 speed = portal.rotation[side].Conjugated() * body.GetLinearVelocity();
        const float x = look.middle.GetX(), ahead = std::max(-speed.GetX() * time, 0.0f);
        if (!(x > -look.reach.GetX()) || !(x <= look.reach.GetX() + kEnter + ahead)) return false;
        // where its middle gets to the plane
        const float part = ahead > 0 ? std::clamp(x / ahead, 0.0f, 1.0f) * time : 0.0f;
        return std::abs(look.middle.GetY() + speed.GetY() * part) <= portal.width && std::abs(look.middle.GetZ() + speed.GetZ() * part) <= portal.height;
    }

    // Before the solver: who is in a portal, both halves with the same place and speed and half of the mass.
    void enter_portals(float time) {
        for (auto &[id, twin] : twins) {
            if (twin.portal == 0) continue;
            JPH::Body *body = find(id);
            const Portal &portal = portals.at(twin.portal);
            if (!can_cross(id, body)) {
                stop_twin(twin);
                continue;
            }
            const Look look(*body, portal, twin.side);
            const float ahead = std::max(-(portal.rotation[twin.side].Conjugated() * body->GetLinearVelocity()).GetX() * time, 0.0f);
            const bool is_out = std::abs(look.middle.GetX()) > look.reach.GetX() + kLeave + ahead || std::abs(look.middle.GetY()) > portal.width + look.reach.GetY() || std::abs(look.middle.GetZ()) > portal.height + look.reach.GetZ();
            if (is_out) stop_twin(twin);
        }
        if (!portals.empty()) {
            for (const JPH::BodyID &body_id : awake()) {
                const Id id = body_id.GetIndexAndSequenceNumber() + 1;
                JPH::Body *body = find(id);
                if (!can_cross(id, body)) continue;
                if (const auto known = twins.find(id); known != twins.end() && known->second.portal != 0) continue;
                for (const auto &[portal_id, portal] : portals) {
                    const int side = enters(*body, portal, 0, time) ? 0 : enters(*body, portal, 1, time) ? 1 : -1;
                    if (side < 0) continue;
                    if (start_twin(*body, portal_id, side)) bodies().ActivateBody(twins.at(id).half);
                    break;
                }
            }
        }
        for (auto &[id, twin] : twins) {
            if (twin.portal == 0) continue;
            JPH::Body &body = *find(id), &half = *find_any(twin.half);
            const Portal &portal = portals.at(twin.portal);
            if (twin.is_fresh) {
                bodies().InvalidateContactCache(body.GetID());
                bodies().InvalidateContactCache(twin.half);
                twin.is_fresh = false;
            }
            if (body.IsActive() != half.IsActive()) bodies().ActivateBody(body.IsActive() ? twin.half : body.GetID());
            if (body.IsActive()) place_half(body, twin, portal);
            JPH::MotionProperties &motion = *body.GetMotionProperties(), &half_motion = *half.GetMotionProperties();
            if (half.GetShape() != body.GetShape()) bodies().SetShape(twin.half, body.GetShape(), false, JPH::EActivation::DontActivate);
            if (half.GetObjectLayer() != body.GetObjectLayer()) bodies().SetObjectLayer(twin.half, body.GetObjectLayer());
            half.SetUserData(std::uint64_t{id} << 32 | static_cast<std::uint32_t>(body.GetUserData()));
            half.SetCollisionGroup(body.GetCollisionGroup());
            half.SetFriction(body.GetFriction());
            half.SetRestitution(body.GetRestitution());
            half_motion.SetLinearDamping(motion.GetLinearDamping());
            half_motion.SetAngularDamping(motion.GetAngularDamping());
            half_motion.SetMaxLinearVelocity(motion.GetMaxLinearVelocity());
            half_motion.SetMaxAngularVelocity(motion.GetMaxAngularVelocity());

            twin.inverse_mass = motion.GetInverseMass();
            twin.inverse_inertia = motion.GetInverseInertiaDiagonal();
            twin.gravity = motion.GetGravityFactor();
            twin.quality = motion.GetMotionQuality();
            const JPH::Quat inertia_rotation = motion.GetInertiaRotation();
            for (JPH::MotionProperties *one : {&motion, &half_motion}) {
                one->SetInverseMass(twin.inverse_mass * 2);
                one->SetInverseInertia(twin.inverse_inertia * 2, inertia_rotation);
            }
            // every part falls to where down is on its side
            const Look look(body, portal, twin.side);
            const float share = std::clamp(0.5f + look.middle.GetX() / (2 * std::max(look.reach.GetX(), 1e-4f)), 0.0f, 1.0f);
            motion.SetGravityFactor(twin.gravity * 2 * share);
            half_motion.SetGravityFactor(twin.gravity * 2 * (1 - share));
            // the way of a fast one would end at the wall
            if (twin.quality != JPH::EMotionQuality::Discrete) bodies().SetMotionQuality(body.GetID(), JPH::EMotionQuality::Discrete);
        }
    }

    // After the solver: one body again, on the side where its middle is.
    void leave_portals() {
        for (auto &[id, twin] : twins) {
            if (twin.portal == 0) continue;
            JPH::Body &body = *find(id), &half = *find_any(twin.half);
            const Portal &portal = portals.at(twin.portal);
            JPH::MotionProperties &motion = *body.GetMotionProperties();
            motion.SetInverseMass(twin.inverse_mass);
            motion.SetInverseInertia(twin.inverse_inertia, motion.GetInertiaRotation());
            motion.SetGravityFactor(twin.gravity);
            if (twin.quality != JPH::EMotionQuality::Discrete) bodies().SetMotionQuality(body.GetID(), twin.quality);
            if (!body.IsActive()) continue;
            // contacts are solved last, so both can differ a bit
            const Turn &back = portal.turn[1 - twin.side];
            const JPH::Vec3 position = (JPH::Vec3(body.GetPosition()) + back(JPH::Vec3(half.GetPosition()))) * 0.5f;
            JPH::Quat other = back.rotation * half.GetRotation();
            if (other.Dot(body.GetRotation()) < 0) other = -other;
            const JPH::Quat rotation = (body.GetRotation() + other).Normalized();
            if (!position.IsNaN() && !rotation.IsNaN()) put(body, position, rotation);
            body.SetLinearVelocityClamped((body.GetLinearVelocity() + back.rotation * half.GetLinearVelocity()) * 0.5f);
            body.SetAngularVelocityClamped((body.GetAngularVelocity() + back.rotation * half.GetAngularVelocity()) * 0.5f);
            // a bit later than in the middle: something at rest there does not change sides again and again
            if (Look(body, portal, twin.side).middle.GetX() < -1 / kMeter) swap(body, twin, portal);
        }
    }

    JPH::Vec3 local_box(const Vector &mins, const Vector &maxs, JPH::Vec3 &center) const {
        const JPH::Vec3 low = meters(mins), high = meters(maxs);
        center = (low + high) * 0.5f;
        return JPH::Vec3::sMax((high - low) * 0.5f, JPH::Vec3::sReplicate(0.0005f));
    }

    std::optional<Hit> sweep(const JPH::Shape &shape, JPH::RMat44Arg start, JPH::Vec3Arg way, const Filter &filter) const;
    std::vector<Id> touching(const JPH::Shape &shape, JPH::RMat44Arg place, const Filter &filter) const;

    void describe(Hit &hit, const JPH::BodyID &id, const JPH::SubShapeID &part) const {
        const JPH::Body *body = system.GetBodyLockInterfaceNoLock().TryGetBody(id);
        hit.body = id_of(*body);
        hit.material = surface_of(*body, part).id;
        const JPH::Shape *shape = body->GetShape();
        hit.part = static_cast<std::int32_t>(shape->GetSubType() == JPH::EShapeSubType::Mesh ? static_cast<const JPH::MeshShape *>(shape)->GetTriangleUserData(part)
                                                                                             : static_cast<std::uint32_t>(shape->GetSubShapeUserData(part)));
    }

    Engine::Shared &shared;
    Layers layers;
    Listener listener;
    JPH::Ref<Groups> groups = new Groups;
    JPH::PhysicsSystem system;
    std::map<Id, Drive> drives;         // sorted, so the order is always the same
    std::vector<JPH::BodyID> active;    // after the last step, sorted
    std::vector<JPH::BodyID> changed, merged;  // since somebody read it, sorted
    std::vector<State> lost;
    bool is_read = true;
    struct Change {
        std::uint32_t added = 0, shape = 0;
    };
    std::uint32_t change = 0;
    std::vector<Change> changes;        // by the index of the body: when it got its number and its shape
    std::deque<Saved> saved;            // sorted by number
    std::vector<Saved> spare;           // their memory is used again
    std::size_t most_saved = 1;
    bool is_repeating = false;          // correct() does everything again
    JPH::uint limit_bodies = 0;
    std::map<Id, Portal> portals;       // their address stays the same
    std::map<Id, Twin> twins;           // of the bodies that were in one, sorted
    std::vector<Across> across;         // by the index of the body
    std::vector<Crossing> crossings;    // in the last step
    std::size_t halves = 0;
    Id last_portal = 0;
    std::vector<ShapePtr> shapes;  // by the index of the body: who counts them has to know that they are still in use
};

Engine::Engine(int threads) : shared_(std::make_unique<Shared>(threads)) {}
Engine::~Engine() = default;

std::unique_ptr<World> Engine::open(const WorldSettings &settings) {
    return std::unique_ptr<World>(new World(std::make_unique<World::Inner>(*shared_, settings)));
}

World::World(std::unique_ptr<Inner> inner) : inner_(std::move(inner)) {}
World::~World() = default;

std::size_t World::bodies() const { return inner_->system.GetNumBodies() - inner_->own_bodies(); }

void World::tune(Tuning tuning, double number) {
    if (!std::isfinite(number)) return;
    const auto value = static_cast<float>(std::clamp(number, -1e6, 1e6));
    JPH::PhysicsSettings settings = inner_->system.GetPhysicsSettings();
    JPH::Vec3 gravity = inner_->system.GetGravity();
    switch (tuning) {
    case Tuning::GravityX: gravity.SetX(value / kMeter); break;
    case Tuning::GravityY: gravity.SetY(value / kMeter); break;
    case Tuning::GravityZ: gravity.SetZ(value / kMeter); break;
    case Tuning::SleepSpeed: settings.mPointVelocitySleepThreshold = std::clamp(value / kMeter, 1e-4f, 10.0f); break;
    case Tuning::SleepTime: settings.mTimeBeforeSleep = std::clamp(value, 0.05f, 60.0f); break;
    case Tuning::HitSpeed: inner_->listener.hit_speed = std::max(value / kMeter, 0.0f); break;
    case Tuning::Iterations: settings.mNumVelocitySteps = static_cast<JPH::uint>(std::clamp(value, 2.0f, 50.0f)); break;
    }
    inner_->system.SetPhysicsSettings(settings);
    if (gravity != inner_->system.GetGravity()) {
        inner_->system.SetGravity(gravity);
        JPH::BodyIDVector all;
        inner_->system.GetBodies(all);
        all.erase(std::remove_if(all.begin(), all.end(), [&](const JPH::BodyID &id) { return !inner_->find_any(id)->IsInBroadPhase(); }), all.end());
        inner_->bodies().ActivateBodies(all.data(), static_cast<int>(all.size()));
    }
}

Id World::add(const BodySettings &settings) {
    if (settings.shape == nullptr || (settings.kind == Kind::Dynamic && !settings.shape->solid())) return 0;
    if (bodies() >= inner_->limit_bodies) return 0;
    const bool moves = settings.kind != Kind::Static;
    const auto layer = inner_->layers.find({moves, settings.layers, settings.mask});
    if (!layer) return 0;
    const JPH::Shape *shape = settings.shape->data().shape;
    JPH::BodyCreationSettings body(shape, meters(settings.position), quat(settings.rotation),
                                   settings.kind == Kind::Static ? JPH::EMotionType::Static : settings.kind == Kind::Kinematic ? JPH::EMotionType::Kinematic : JPH::EMotionType::Dynamic, *layer);
    body.mUserData = settings.contents;
    body.mFriction = std::clamp(settings.friction, 0.0f, 100.0f);
    body.mRestitution = std::clamp(settings.elasticity, 0.0f, 100.0f);
    if (settings.group != 0) body.mCollisionGroup = JPH::CollisionGroup(inner_->groups, settings.group, 0);
    if (moves) {
        if (settings.kind == Kind::Dynamic && !settings.asleep) {
            body.mLinearVelocity = meters(settings.velocity);
            body.mAngularVelocity = plain(settings.spin);
        }
        body.mLinearDamping = std::clamp(settings.damping, 0.0f, 1000.0f);
        body.mAngularDamping = std::clamp(settings.turn_damping, 0.0f, 1000.0f);
        body.mMaxLinearVelocity = std::clamp(settings.max_speed / kMeter, 0.0f, kMostSpeed);
        body.mMaxAngularVelocity = std::clamp(settings.max_spin, 0.0f, 200.0f);
        limit(body.mLinearVelocity, body.mMaxLinearVelocity);
        limit(body.mAngularVelocity, body.mMaxAngularVelocity);
        const bool dynamic = settings.kind == Kind::Dynamic;
        // nothing stops a kinematic body, so there is nothing to look for on its way
        body.mMotionQuality = dynamic && settings.fast ? JPH::EMotionQuality::LinearCast : JPH::EMotionQuality::Discrete;
        // else crates trip over the borders between two pieces of a floor
        body.mEnhancedInternalEdgeRemoval = dynamic;
        // set_mass() follows
        body.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
        body.mMassPropertiesOverride.mMass = 1;
        body.mMassPropertiesOverride.mInertia = JPH::Mat44::sIdentity();
    }
    const bool asleep = !moves || settings.asleep;
    const JPH::BodyID id = inner_->bodies().CreateAndAddBody(body, asleep ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
    if (id.IsInvalid()) return 0;
    inner_->hold(id, settings.shape);
    inner_->changes[id.GetIndex()].added = inner_->change;
    if (JPH::Body *made = inner_->find(id.GetIndexAndSequenceNumber() + 1); made->IsDynamic()) set_mass(*made, settings.mass);
    return id.GetIndexAndSequenceNumber() + 1;
}

bool World::remove(Id id, bool quiet) {
    JPH::Body *body = inner_->find(id);
    if (body == nullptr) return false;
    inner_->remove(*body, quiet);
    return true;
}

bool World::set(Id id, Property property, double number) {
    JPH::Body *body = inner_->find(id);
    if (body == nullptr || !std::isfinite(number)) return false;
    const auto value = static_cast<float>(std::clamp(number, -1e9, 1e9));
    const bool can_move = !body->IsStatic();
    JPH::BodyInterface &bodies = inner_->bodies();
    const JPH::BodyID body_id = body->GetID();
    switch (property) {
    case Property::Friction: body->SetFriction(std::clamp(value, 0.0f, 100.0f)); break;
    case Property::Elasticity: body->SetRestitution(std::clamp(value, 0.0f, 100.0f)); break;
    case Property::Contents: body->SetUserData(static_cast<std::uint32_t>(static_cast<std::int64_t>(std::clamp(number, 0.0, 4294967295.0)))); return true;
    case Property::Group: {
        const auto group = static_cast<std::uint32_t>(static_cast<std::int64_t>(std::clamp(number, 0.0, 4294967294.0)));
        body->SetCollisionGroup(group == 0 ? JPH::CollisionGroup() : JPH::CollisionGroup(inner_->groups, group, 0));
        break;
    }
    case Property::Mass:
        if (!body->IsDynamic()) return false;
        body->GetMotionProperties()->ScaleToMass(std::clamp(value, 0.01f, 1e7f));
        break;
    case Property::Damping:
        if (!can_move) return false;
        body->GetMotionProperties()->SetLinearDamping(std::clamp(value, 0.0f, 1000.0f));
        break;
    case Property::TurnDamping:
        if (!can_move) return false;
        body->GetMotionProperties()->SetAngularDamping(std::clamp(value, 0.0f, 1000.0f));
        break;
    case Property::MaxSpeed:
        if (!can_move) return false;
        body->GetMotionProperties()->SetMaxLinearVelocity(std::clamp(value / kMeter, 0.0f, kMostSpeed));
        body->GetMotionProperties()->ClampLinearVelocity();
        break;
    case Property::MaxSpin:
        if (!can_move) return false;
        body->GetMotionProperties()->SetMaxAngularVelocity(std::clamp(value, 0.0f, 200.0f));
        body->GetMotionProperties()->ClampAngularVelocity();
        break;
    case Property::Fast:
        if (!body->IsDynamic()) return false;
        bodies.SetMotionQuality(body_id, value != 0 ? JPH::EMotionQuality::LinearCast : JPH::EMotionQuality::Discrete);
        break;
    case Property::Frozen:
    case Property::Parked: {
        const bool frozen = Inner::is_frozen(*body);
        if (!frozen && !body->IsDynamic()) return false;
        if (frozen == (value != 0)) return true;
        Layers::Entry entry = inner_->layers.entry(body->GetObjectLayer());
        entry.moves = frozen;
        const auto layer = inner_->layers.find(entry);
        if (!layer) return false;
        if (frozen) {
            bodies.SetMotionType(body_id, JPH::EMotionType::Dynamic, JPH::EActivation::DontActivate);
            bodies.SetObjectLayer(body_id, *layer);
            if (property == Property::Frozen) bodies.ActivateBody(body_id);
        } else {
            bodies.SetLinearAndAngularVelocity(body_id, JPH::Vec3::sZero(), JPH::Vec3::sZero());
            bodies.SetMotionType(body_id, JPH::EMotionType::Static, JPH::EActivation::DontActivate);
            bodies.SetObjectLayer(body_id, *layer);
        }
        if (property == Property::Frozen) inner_->wake_around(body->GetWorldSpaceBounds());
        return true;
    }
    }
    // the values of a contact are kept as long as nothing moves
    bodies.InvalidateContactCache(body_id);
    inner_->wake_around(body->GetWorldSpaceBounds());
    return true;
}

bool World::set_shape(Id id, ShapePtr shape) {
    JPH::Body *body = inner_->find(id);
    if (body == nullptr || shape == nullptr) return false;
    if (!shape->solid() && (body->IsDynamic() || Inner::is_frozen(*body))) return false;
    const JPH::AABox before = body->GetWorldSpaceBounds();
    const float mass = body->IsDynamic() ? 1 / body->GetMotionProperties()->GetInverseMass() : 0;
    inner_->bodies().SetShape(body->GetID(), shape->data().shape, false, JPH::EActivation::DontActivate);
    if (mass > 0) set_mass(*body, mass);
    inner_->hold(body->GetID(), std::move(shape));
    inner_->wake_around(before);
    inner_->wake_around(body->GetWorldSpaceBounds());
    return true;
}

bool World::place(Id id, const Vector &position, const Rotation &rotation) {
    JPH::Body *body = inner_->find(id);
    if (body == nullptr) return false;
    const JPH::AABox before = body->GetWorldSpaceBounds();
    const auto drive = inner_->drives.find(id);
    if (drive != inner_->drives.end() && drive->second.carried) drive->second.arrived = true;
    if (drive != inner_->drives.end() && drive->second.follows) drive->second.mark = drive->second.goal = meters(position);
    inner_->bodies().SetPositionAndRotation(body->GetID(), meters(position), quat(rotation), body->IsStatic() ? JPH::EActivation::DontActivate : JPH::EActivation::Activate);
    inner_->wake_around(before);
    inner_->wake_around(body->GetWorldSpaceBounds());
    inner_->log({.kind = Input::Kind::Place, .body = id, .vector = position, .rotation = rotation});
    return true;
}

bool World::carry(Id id, const Vector &position, const Rotation &rotation, float seconds) {
    JPH::Body *body = inner_->find(id);
    if (body == nullptr || !body->IsKinematic()) return false;
    Drive &drive = inner_->drives[id];
    drive.carried = true;
    drive.arrived = false;
    drive.goal = meters(position);
    drive.goal_rotation = quat(rotation);
    drive.time = seconds >= 0 && seconds < 86400 ? seconds : 0;
    inner_->log({.kind = Input::Kind::Carry, .number = drive.time, .body = id, .vector = position, .rotation = rotation});
    return true;
}

bool World::set_velocity(Id id, const Vector &velocity) {
    JPH::Body *body = inner_->find_dynamic(id);
    if (body == nullptr) return false;
    inner_->bodies().ActivateBody(body->GetID());
    body->SetLinearVelocityClamped(meters(velocity));
    inner_->log({.kind = Input::Kind::Velocity, .body = id, .vector = velocity});
    return true;
}

bool World::set_spin(Id id, const Vector &spin) {
    JPH::Body *body = inner_->find_dynamic(id);
    if (body == nullptr) return false;
    inner_->bodies().ActivateBody(body->GetID());
    body->SetAngularVelocityClamped(plain(spin));
    inner_->log({.kind = Input::Kind::Spin, .body = id, .vector = spin});
    return true;
}

bool World::push(Id id, const Vector &impulse, const std::optional<Vector> &position) {
    JPH::Body *body = inner_->find_dynamic(id);
    if (body == nullptr) return false;
    inner_->bodies().ActivateBody(body->GetID());
    const JPH::Vec3 whole = meters(impulse);
    Inner::push(*body, whole, position ? JPH::Vec3(meters(*position) - body->GetCenterOfMassPosition()).Cross(whole) : JPH::Vec3::sZero(), 1);
    inner_->log({.kind = Input::Kind::Push, .has_other = position.has_value(), .body = id, .vector = impulse, .other = position.value_or(Vector{})});
    return true;
}

bool World::force(Id id, const Vector &force, const std::optional<Vector> &position) {
    JPH::Body *body = inner_->find_dynamic(id);
    if (body == nullptr) return false;
    Drive &drive = inner_->drives[id];
    JPH::Vec3 whole = meters(force);
    limit(whole, kMostForce);
    drive.pushed = true;
    drive.force += whole;
    if (position) drive.torque += JPH::Vec3(meters(*position) - body->GetCenterOfMassPosition()).Cross(whole);
    limit(drive.force, kMostForce);
    limit(drive.torque, kMostForce);
    // this also starts the time until it sleeps again. A force that only slows it down must not: with one in every tick it never rests, nor does what it touches
    if (!body->IsActive() || body->GetLinearVelocity().Dot(meters(force)) >= 0) inner_->bodies().ActivateBody(body->GetID());
    inner_->log({.kind = Input::Kind::Force, .has_other = position.has_value(), .body = id, .vector = force, .other = position.value_or(Vector{})});
    return true;
}

bool World::set_gravity(Id id, const std::optional<Vector> &gravity) {
    JPH::Body *body = inner_->find_dynamic(id);
    if (body == nullptr) return false;
    Drive &drive = inner_->drives[id];
    drive.gravity = gravity ? std::optional<JPH::Vec3>(meters(*gravity)) : std::nullopt;
    body->GetMotionProperties()->SetGravityFactor(gravity || drive.follows ? 0.0f : 1.0f);
    inner_->forget_drive(id);
    inner_->bodies().ActivateBody(body->GetID());
    return true;
}

bool World::pull(Id id, const Target &target) {
    JPH::Body *body = inner_->find_dynamic(id);
    if (body == nullptr) return false;
    if (const auto found = inner_->drives.find(id); found != inner_->drives.end() && found->second.follows) release(id);
    Drive &drive = inner_->drives[id];
    drive.pulled = true;
    drive.goal = meters(target.position);
    drive.goal_rotation = target.rotation ? std::optional<JPH::Quat>(quat(*target.rotation)) : std::nullopt;
    drive.max_speed = std::clamp(target.max_speed / kMeter, 0.0f, kMostSpeed);
    drive.max_spin = std::clamp(target.max_spin, 0.0f, 200.0f);
    drive.max_force = std::clamp(target.max_force / kMeter, 0.0f, kMostForce);
    inner_->bodies().ActivateBody(body->GetID());
    return true;
}

bool World::follow(Id id, const Walk &walk) {
    JPH::Body *body = inner_->find_dynamic(id);
    if (body == nullptr) return false;
    // it was let go since then
    if (const auto known = inner_->drives.find(id); inner_->is_repeating && (known == inner_->drives.end() || !known->second.follows)) return false;
    Drive &drive = inner_->drives[id];
    if (!drive.follows) {
        drive.follows = true;
        drive.pulled = false;
        drive.sent = body->GetLinearVelocity();
        drive.mark = JPH::Vec3(body->GetPosition());
        body->GetMotionProperties()->SetGravityFactor(0);
        body->GetMotionProperties()->SetLinearDamping(0);
    }
    // another shape or mass sets it again
    body->GetMotionProperties()->SetInverseInertia(JPH::Vec3::sZero(), JPH::Quat::sIdentity());
    drive.goal = meters(walk.position);
    drive.blocked = walk.push.has_value();
    drive.wish = drive.blocked ? meters(*walk.push) : JPH::Vec3::sZero();
    limit(drive.wish, kMostSpeed);
    drive.max_force = std::clamp(walk.force / kMeter, 0.0f, kMostForce);
    drive.taken = meters(walk.taken);
    limit(drive.taken, kMostSpeed);
    inner_->bodies().ActivateBody(body->GetID());
    inner_->log({.kind = Input::Kind::Follow, .has_other = walk.push.has_value(), .number = walk.force, .body = id, .vector = walk.position, .other = walk.push.value_or(Vector{}), .taken = walk.taken});
    return true;
}

std::optional<Vector> World::struck(Id id) const {
    const auto found = inner_->drives.find(id);
    // it can be frozen or removed since the last step
    if (found == inner_->drives.end() || !found->second.follows || inner_->find_dynamic(id) == nullptr) return std::nullopt;
    return units(found->second.struck);
}

bool World::release(Id id) {
    const auto found = inner_->drives.find(id);
    if (found == inner_->drives.end() || !(found->second.pulled || found->second.follows)) return false;
    JPH::Body *body = inner_->find_dynamic(id);
    if (found->second.follows && body != nullptr) {
        body->GetMotionProperties()->SetGravityFactor(found->second.gravity ? 0.0f : 1.0f);
        set_mass(*body, 1 / body->GetMotionProperties()->GetInverseMass());
    }
    found->second.pulled = found->second.follows = false;
    inner_->forget_drive(id);
    // it can be at rest in the air
    if (body != nullptr) inner_->bodies().ActivateBody(body->GetID());
    return true;
}

bool World::wake(Id id) {
    JPH::Body *body = inner_->find(id);
    if (body == nullptr || body->IsStatic()) return false;
    inner_->bodies().ActivateBody(body->GetID());
    inner_->log({.kind = Input::Kind::Wake, .body = id});
    return true;
}

bool World::sleep(Id id) {
    JPH::Body *body = inner_->find_dynamic(id);
    if (body == nullptr) return false;
    inner_->bodies().DeactivateBody(body->GetID());
    inner_->log({.kind = Input::Kind::Sleep, .body = id});
    return true;
}

namespace {

State state_of(const JPH::Body &body) {
    State state;
    state.body = body.GetID().GetIndexAndSequenceNumber() + 1;
    state.change = body.IsActive() ? State::Change::Moved : State::Change::Slept;
    state.position = units(JPH::Vec3(body.GetPosition()));
    state.rotation = rotation_of(body.GetRotation());
    state.velocity = units(body.GetLinearVelocity());
    state.spin = plain(body.GetAngularVelocity());
    return state;
}

}  // namespace

std::optional<State> World::find(Id id) const {
    const JPH::Body *body = inner_->find(id);
    return body == nullptr ? std::nullopt : std::optional<State>(state_of(*body));
}

float World::mass(Id id) const {
    const JPH::Body *body = inner_->find_dynamic(id);
    return body == nullptr ? 0 : 1 / body->GetMotionProperties()->GetInverseMass();
}

void World::wake(const Vector &mins, const Vector &maxs) {
    const JPH::Vec3 a = meters(mins), b = meters(maxs);
    inner_->wake_around(JPH::AABox(JPH::Vec3::sMin(a, b), JPH::Vec3::sMax(a, b)));
}

Step World::step(float seconds, int parts) {
    Inner &inner = *inner_;
    inner.listener.contacts.clear();
    inner.crossings.clear();
    Step result;
    if (!(seconds >= kShortest)) return result;
    seconds = std::min(seconds, 1.0f);
    parts = std::clamp(parts, 1, static_cast<int>(seconds / kShortest));
    inner.log({.kind = Input::Kind::Step, .parts = parts, .number = seconds});
    const float time = seconds / static_cast<float>(parts);
    inner.begin_moved();
    inner.merge(inner.changed, inner.active);
    for (auto &[id, drive] : inner.drives) {
        if (!drive.follows) continue;
        drive.way = (drive.goal - drive.mark) / seconds;
        drive.struck = JPH::Vec3::sZero();
        drive.sent += drive.taken;
        drive.taken = JPH::Vec3::sZero();
    }
    for (int part = 0; part < parts; ++part) {
        inner.drive(time);
        const bool has_portals = !inner.portals.empty();
        if (has_portals) inner.enter_portals(time);
        const auto error = inner.system.Update(time, 1, &inner.shared.scratch, &inner.shared.jobs(inner.system.GetNumActiveBodies(JPH::EBodyType::RigidBody)));
        inner.shared.scratch.settle();
        if (has_portals) inner.leave_portals();
        if (error != JPH::EPhysicsUpdateError::None) result.overflow = true;
        for (auto &[id, drive] : inner.drives) {
            const JPH::Body *body = drive.follows ? inner.find_dynamic(id) : nullptr;
            if (body != nullptr && body->IsActive()) drive.struck += body->GetLinearVelocity();
            else drive.struck = JPH::Vec3::sZero();
        }
    }
    inner.listener.settle();
    for (auto entry = inner.drives.begin(); entry != inner.drives.end();) {
        Drive &drive = entry->second;
        drive.pushed = false;
        drive.force = drive.torque = JPH::Vec3::sZero();
        entry = drive.empty() ? inner.drives.erase(entry) : std::next(entry);
    }

    inner.active.clear();
    const std::size_t known = inner.lost.size();
    for (const JPH::BodyID &id : inner.awake()) {
        JPH::Body *body = inner.system.GetBodyLockInterfaceNoLock().TryGetBody(id);
        const JPH::Vec3 position(body->GetPosition());
        const float most = kFar / kMeter;
        if (in_range(position.GetX(), most) && in_range(position.GetY(), most) && in_range(position.GetZ(), most) && !body->GetRotation().IsNaN()) {
            inner.active.push_back(id);
            continue;
        }
        State state;
        state.body = id.GetIndexAndSequenceNumber() + 1;
        state.change = State::Change::Lost;
        inner.lost.push_back(state);
    }
    for (std::size_t i = known; i < inner.lost.size(); ++i) {
        const State &state = inner.lost[i];
        JPH::Body *body = inner.find(state.body);
        // the box of such a body can not be trusted
        inner.drives.erase(state.body);
        inner.forget_twin(state.body);
        inner.destroy(body->GetID());
    }
    inner.merge(inner.changed, inner.active);
    result.awake = static_cast<std::uint32_t>(inner.active.size());
    return result;
}

void World::moved(std::vector<State> &out) {
    inner_->is_read = true;
    out.clear();
    for (const JPH::BodyID &id : inner_->changed) {
        // Lua can have removed it since the step
        if (const JPH::Body *body = inner_->system.GetBodyLockInterfaceNoLock().TryGetBody(id)) out.push_back(state_of(*body));
    }
    out.insert(out.end(), inner_->lost.begin(), inner_->lost.end());
    std::sort(out.begin(), out.end(), [](const State &a, const State &b) { return a.body < b.body; });
}

const std::vector<Contact> &World::contacts() const { return inner_->listener.contacts; }

Id World::open_portal(const PortalSettings &settings) {
    Inner &inner = *inner_;
    const float width = settings.width / (2 * kMeter), height = settings.height / (2 * kMeter);
    // `not` also catches NaN
    if (!(width >= 0.01f && width <= 1000 && height >= 0.01f && height <= 1000)) return 0;
    Portal portal;
    portal.width = width;
    portal.height = height;
    for (int side = 0; side < 2; ++side) {
        if (!is_usable(settings.position[side]) || !is_usable(settings.rotation[side])) return 0;
        portal.at[side] = meters(settings.position[side]);
        portal.rotation[side] = quat(settings.rotation[side]);
    }
    const JPH::Quat half_turn(0, 0, 1, 0);
    for (int side = 0; side < 2; ++side) {
        Turn &turn = portal.turn[side];
        turn.rotation = (portal.rotation[1 - side] * half_turn * portal.rotation[side].Conjugated()).Normalized();
        turn.shift = portal.at[1 - side] - turn.rotation * portal.at[side];
    }

    // four boxes behind the plane
    static const JPH::RefConst<Surface> surface = new Surface(Material{});
    JPH::StaticCompoundShapeSettings frame;
    const auto add = [&](float y, float z, float half_y, float half_z) {
        frame.AddShape(JPH::Vec3(-kFrameDepth / 2, y, z), JPH::Quat::sIdentity(), new JPH::BoxShape(JPH::Vec3(kFrameDepth / 2, half_y, half_z), 0.0f, surface));
    };
    const float side = kFrame / 2;
    add(width + side, 0, side, height + kFrame);
    add(-width - side, 0, side, height + kFrame);
    add(0, height + side, width, side);
    add(0, -height - side, width, side);
    const auto shape = frame.Create();
    const auto layer = inner.layers.find({false, ~0u, ~0u});
    if (shape.HasError() || !layer) return 0;
    for (int i = 0; i < 2; ++i) {
        JPH::BodyCreationSettings body(shape.Get(), portal.at[i], portal.rotation[i], JPH::EMotionType::Static, *layer);
        body.mUserData = std::uint64_t{kFrameOwner} << 32;
        portal.frames[i] = inner.bodies().CreateAndAddBody(body, JPH::EActivation::DontActivate);
        if (!portal.frames[i].IsInvalid()) {
            inner.hold(portal.frames[i], nullptr);
            continue;
        }
        if (i == 1) inner.destroy(portal.frames[0]);
        return 0;
    }

    if (inner.portals.empty()) {
        inner.system.SetSimCollideBodyVsBody([&inner](const JPH::Body &a, const JPH::Body &b, JPH::Mat44Arg center_a, JPH::Mat44Arg center_b, JPH::CollideShapeSettings &rules, JPH::CollideShapeCollector &out, const JPH::ShapeFilter &filter) {
            inner.collide(a, b, center_a, center_b, rules, out, filter);
        });
    }
    const Id id = ++inner.last_portal;
    const Portal &kept = inner.portals.emplace(id, portal).first->second;
    for (int i = 0; i < 2; ++i) {
        inner.set_across(kept.frames[i], {&kept, i, true});
        // what lies against the wall there does not rest any more
        inner.wake_around(JPH::AABox::sFromTwoPoints(JPH::Vec3(-kLeave, -width, -height), JPH::Vec3(kLeave, width, height)).Transformed(JPH::Mat44::sRotationTranslation(kept.rotation[i], kept.at[i])));
    }
    return id;
}

bool World::close_portal(Id id) {
    Inner &inner = *inner_;
    const auto found = inner.portals.find(id);
    if (found == inner.portals.end()) return false;
    const Portal &portal = found->second;
    for (auto &[body_id, twin] : inner.twins) {
        if (twin.portal != id) continue;
        JPH::Body &body = *inner.find(body_id);
        const JPH::AABox here = body.GetWorldSpaceBounds(), there = inner.find_any(twin.half)->GetWorldSpaceBounds();
        if (Look(body, portal, twin.side).middle.GetX() < 0) inner.swap(body, twin, portal);
        inner.stop_twin(twin);
        if (body.IsDynamic()) inner.bodies().ActivateBody(body.GetID());
        inner.wake_around(here);
        inner.wake_around(there);
    }
    for (const JPH::BodyID &frame : portal.frames) {
        inner.set_across(frame, {});
        inner.destroy(frame);
    }
    inner.portals.erase(found);
    if (inner.portals.empty()) inner.system.SetSimCollideBodyVsBody(&JPH::PhysicsSystem::sDefaultSimCollideBodyVsBody);
    return true;
}

const std::vector<Crossing> &World::crossings() const { return inner_->crossings; }

void World::save(std::int64_t number, std::size_t most) {
    Inner &inner = *inner_;
    inner.most_saved = std::max<std::size_t>(most, 1);
    while (!inner.saved.empty() && inner.saved.back().number >= number) inner.drop(std::prev(inner.saved.end()));
    while (inner.saved.size() >= inner.most_saved) inner.drop(inner.saved.begin());
    Saved saved;
    if (!inner.spare.empty()) {
        saved = std::move(inner.spare.back());
        inner.spare.pop_back();
        saved.data.clear();
        saved.bodies.clear();
        saved.inputs.clear();
        saved.is_cut = false;
    }
    saved.number = number;
    saved.change = inner.change;
    Recorder recorder(saved.data);
    JPH::BodyIDVector all;
    inner.system.GetBodies(all);
    for (const JPH::BodyID &id : all) {
        const JPH::Body *body = inner.system.GetBodyLockInterfaceNoLock().TryGetBody(id);
        if (body->IsStatic() || !body->IsInBroadPhase()) continue;
        saved.bodies.push_back({id, static_cast<std::uint32_t>(saved.data.size()), body->GetShape()->GetCenterOfMass(), JPH::Vec3(body->GetPosition()), body->GetLinearVelocity(), body->GetAngularVelocity(), body->GetRotation()});
        inner.system.SaveBodyState(*body, recorder);
    }
    saved.contacts = saved.data.size();
    inner.system.SaveState(recorder, JPH::EStateRecorderState::Global | JPH::EStateRecorderState::Contacts);
    saved.drives.assign(inner.drives.begin(), inner.drives.end());
    saved.active = inner.active;
    saved.crossed.clear();
    for (const auto &[id, twin] : inner.twins) {
        if (twin.portal != 0) saved.crossed.push_back({id, twin.half, twin.portal, twin.side, twin.is_fresh});
    }
    inner.saved.push_back(std::move(saved));
}

bool World::restore(std::int64_t number) {
    Inner &inner = *inner_;
    const auto found = std::find_if(inner.saved.begin(), inner.saved.end(), [number](const Saved &entry) { return entry.number == number; });
    if (found == inner.saved.end()) return false;
    inner.forget_after(number);
    Saved &saved = inner.saved.back();
    saved.inputs.clear();
    saved.is_cut = false;
    const auto same_body = [&](const JPH::BodyID &id) {
        const JPH::Body *body = inner.system.GetBodyLockInterfaceNoLock().TryGetBody(id);
        return body != nullptr && inner.changes[id.GetIndex()].added <= saved.change;
    };

    inner.begin_moved();
    inner.merge(inner.changed, inner.active);
    inner.merge(inner.changed, inner.awake());

    // who has two halves, before their places come back
    for (auto &[id, twin] : inner.twins) inner.stop_twin(twin, true);
    for (const Saved::Crossed &entry : saved.crossed) {
        JPH::Body *body = inner.find(entry.body);
        const auto twin = inner.twins.find(entry.body);
        if (inner.can_cross(entry.body, body) && twin != inner.twins.end() && twin->second.half == entry.half && inner.portals.contains(entry.portal) && inner.start_twin(*body, entry.portal, entry.side)) twin->second.is_fresh = entry.is_fresh;
    }
    inner.crossings.clear();

    // one that sleeps now and slept there, no list of awake ones has it
    std::vector<JPH::BodyID> elsewhere;
    for (const Saved::Entry &entry : saved.bodies) {
        if (!same_body(entry.body)) continue;
        JPH::Body *body = inner.system.GetBodyLockInterfaceNoLock().TryGetBody(entry.body);
        if (body->IsStatic() || !body->IsInBroadPhase()) continue;  // frozen since then, or in no portal any more
        if (owner_of(*body) != 0) {
            Recorder recorder(saved.data, entry.at);
            inner.system.RestoreBodyState(*body, recorder);
            continue;
        }
        if (body->GetPosition() != entry.position || body->GetRotation() != entry.rotation) elsewhere.push_back(entry.body);
        Recorder recorder(saved.data, entry.at);
        inner.system.RestoreBodyState(*body, recorder);
        body->GetMotionProperties()->ClampLinearVelocity();
        body->GetMotionProperties()->ClampAngularVelocity();
        // it keeps the center of its mass
        if (const JPH::Vec3 center = body->GetShape()->GetCenterOfMass(); center != entry.center) {
            inner.bodies().SetPosition(entry.body, body->GetCenterOfMassPosition() - body->GetRotation() * entry.center, JPH::EActivation::DontActivate);
        }
    }

    std::sort(elsewhere.begin(), elsewhere.end());
    inner.merge(inner.changed, elsewhere);

    // the parts of a new shape have other numbers
    class Known final : public JPH::StateRecorderFilter {
    public:
        Known(const Inner &in, std::uint32_t change) : inner_(in), change_(change) {}
        bool ShouldRestoreContact(const JPH::BodyID &first, const JPH::BodyID &second) const override { return knows(first) && knows(second); }

    private:
        bool knows(const JPH::BodyID &id) const {
            return inner_.system.GetBodyLockInterfaceNoLock().TryGetBody(id) != nullptr && inner_.changes[id.GetIndex()].shape <= change_;
        }
        const Inner &inner_;
        std::uint32_t change_;
    };
    const JPH::Vec3 gravity = inner.system.GetGravity();
    Recorder recorder(saved.data, saved.contacts);
    const Known known(inner, saved.change);
    inner.system.RestoreState(recorder, &known);
    inner.system.SetGravity(gravity);

    // what is done for one step or on the way is as it was, what code wants from a body is as it is
    for (auto &[id, drive] : inner.drives) {
        const JPH::Body *body = inner.find(id);
        if (body == nullptr || !same_body(body->GetID())) continue;
        drive.pushed = false;
        drive.force = drive.torque = JPH::Vec3::sZero();
        drive.carried = drive.arrived = false;
    }
    for (const auto &[id, old] : saved.drives) {
        const JPH::Body *body = inner.find(id);
        if (body == nullptr || !same_body(body->GetID())) continue;
        Drive &drive = inner.drives[id];
        drive.fall = old.fall;
        drive.pushed = old.pushed;
        drive.force = old.force;
        drive.torque = old.torque;
        if (body->IsKinematic()) {
            drive.carried = old.carried;
            drive.arrived = old.arrived;
            drive.time = old.time;
            drive.goal = old.goal;
            drive.goal_rotation = old.goal_rotation;
        }
        if (drive.follows && old.follows) {
            drive.blocked = old.blocked;
            drive.goal = old.goal;
            drive.mark = old.mark;
            drive.wish = old.wish;
            drive.way = old.way;
            drive.sent = old.sent;
            drive.struck = old.struck;
            drive.taken = old.taken;
        }
        inner.forget_drive(id);
    }

    // everything that is awake now, also bodies that came later
    inner.active = inner.awake();
    inner.merge(inner.changed, inner.active);
    inner.listener.contacts.clear();
    return true;
}

Correction World::correct(std::int64_t number, const std::vector<State> &states, float tolerance, const std::vector<State> &heard) {
    Inner &inner = *inner_;
    const auto start = std::find_if(inner.saved.begin(), inner.saved.end(), [number](const Saved &entry) { return entry.number == number; });
    if (start == inner.saved.end()) return Correction::Unknown;
    const float far = tolerance / kMeter, fast = far * 20, turned = tolerance * 0.05f, turning = turned * 20;
    const auto is_right = [&](const State &state) {
        const auto entry = std::find_if(start->bodies.begin(), start->bodies.end(), [&](const Saved::Entry &known) { return known.body.GetIndexAndSequenceNumber() + 1 == state.body; });
        if (entry == start->bodies.end()) return true;  // it is newer, nothing can be compared
        const bool is_asleep = state.change == State::Change::Slept;
        const JPH::Vec3 velocity = is_asleep ? JPH::Vec3::sZero() : meters(state.velocity), spin = is_asleep ? JPH::Vec3::sZero() : plain(state.spin);
        const JPH::Quat turn = quat(state.rotation) * entry->rotation.Conjugated();
        return meters(state.position).IsClose(entry->position, far * far) && 2 * turn.GetXYZ().Length() <= turned && velocity.IsClose(entry->velocity, fast * fast) && spin.IsClose(entry->spin, turning * turning);
    };
    if (tolerance > 0 && std::all_of(states.begin(), states.end(), is_right)) return Correction::Right;
    std::vector<std::pair<std::int64_t, std::vector<Input>>> story;
    for (Saved &entry : inner.saved) {
        if (entry.number < number) continue;
        if (entry.is_cut) return Correction::Unknown;
        story.emplace_back(entry.number, entry.inputs);
    }
    const std::size_t most = inner.most_saved;

    std::vector<State> wanted = states;
    for (const State &state : heard) {
        const auto same = [&](const State &other) { return other.body == state.body; };
        const auto entry = std::find_if(start->bodies.begin(), start->bodies.end(), [&](const Saved::Entry &known) { return known.body.GetIndexAndSequenceNumber() + 1 == state.body; });
        if (entry == start->bodies.end() || std::any_of(states.begin(), states.end(), same)) continue;
        constexpr float kNear = 2 / kMeter, kSlow = 20 / kMeter;
        if (!meters(state.position).IsClose(entry->position, kNear * kNear) || !entry->velocity.IsNearZero(kSlow * kSlow)) continue;
        wanted.push_back(state);
        wanted.back().change = State::Change::Slept;
    }

    // what came later has no past
    std::vector<std::uint8_t> data;
    std::vector<std::pair<JPH::BodyID, std::size_t>> later;  // where its state starts
    JPH::BodyIDVector all;
    inner.system.GetBodies(all);
    const std::uint32_t change = start->change;
    Recorder recorder(data);
    for (const JPH::BodyID &id : all) {
        const JPH::Body *body = inner.system.GetBodyLockInterfaceNoLock().TryGetBody(id);
        if (body->IsStatic() || owner_of(*body) != 0 || inner.changes[id.GetIndex()].added <= change) continue;
        later.emplace_back(id, data.size());
        inner.system.SaveBodyState(*body, recorder);
    }

    restore(number);
    const auto find_known = [&](Id id) -> JPH::Body * {
        JPH::Body *body = inner.find_dynamic(id);
        const auto drive = inner.drives.find(id);
        return body == nullptr || (drive != inner.drives.end() && drive->second.follows) || inner.changes[body->GetID().GetIndex()].added > change ? nullptr : body;
    };
    // what is right already keeps its bits. A state sent as units is not exactly the same
    constexpr float kSame = 1e-10f, kStays = 1 / kMeter;
    std::vector<JPH::BodyID> elsewhere;
    for (const State &state : wanted) {
        JPH::Body *body = find_known(state.body);
        if (body == nullptr) continue;
        const JPH::Vec3 position = meters(state.position);
        const JPH::Quat rotation = quat(state.rotation);
        if (position.IsClose(JPH::Vec3(body->GetPosition()), kSame) && rotation.IsClose(body->GetRotation(), kSame)) continue;
        elsewhere.push_back(body->GetID());
        const JPH::AABox before = body->GetWorldSpaceBounds();
        inner.bodies().SetPositionAndRotation(body->GetID(), position, rotation, JPH::EActivation::DontActivate);
        // what lies on it still does. Woken by every small repair a pile would never sleep
        if (state.change == State::Change::Slept && before.GetCenter().IsClose(body->GetWorldSpaceBounds().GetCenter(), kStays * kStays)) continue;
        inner.wake_around(before);
        inner.wake_around(body->GetWorldSpaceBounds());
    }
    std::sort(elsewhere.begin(), elsewhere.end());
    elsewhere.erase(std::unique(elsewhere.begin(), elsewhere.end()), elsewhere.end());
    inner.merge(inner.changed, elsewhere);

    // after all places: they wake each other
    for (const State &state : wanted) {
        JPH::Body *body = find_known(state.body);
        if (body == nullptr) continue;
        if (state.change == State::Change::Slept) {
            if (body->IsActive()) inner.bodies().DeactivateBody(body->GetID());
            continue;
        }
        if (!body->IsActive()) inner.bodies().ActivateBody(body->GetID());
        if (const JPH::Vec3 velocity = meters(state.velocity); !velocity.IsClose(body->GetLinearVelocity(), kSame)) body->SetLinearVelocityClamped(velocity);
        if (const JPH::Vec3 spin = plain(state.spin); !spin.IsClose(body->GetAngularVelocity(), kSame)) body->SetAngularVelocityClamped(spin);
    }

    inner.is_repeating = true;
    for (const auto &[then, inputs] : story) {
        save(then, most);
        for (const Input &input : inputs) {
            const std::optional<Vector> other = input.has_other ? std::optional<Vector>(input.other) : std::nullopt;
            switch (input.kind) {
            case Input::Kind::Place: place(input.body, input.vector, input.rotation); break;
            case Input::Kind::Carry: carry(input.body, input.vector, input.rotation, input.number); break;
            case Input::Kind::Velocity: set_velocity(input.body, input.vector); break;
            case Input::Kind::Spin: set_spin(input.body, input.vector); break;
            case Input::Kind::Push: push(input.body, input.vector, other); break;
            case Input::Kind::Force: force(input.body, input.vector, other); break;
            case Input::Kind::Follow: follow(input.body, {input.vector, other, input.number, input.taken}); break;
            case Input::Kind::Wake: wake(input.body); break;
            case Input::Kind::Sleep: sleep(input.body); break;
            case Input::Kind::Step: step(input.number, input.parts); break;
            }
        }
    }
    inner.is_repeating = false;

    for (const auto &[id, at] : later) {
        JPH::Body *body = inner.system.GetBodyLockInterfaceNoLock().TryGetBody(id);
        if (body == nullptr || body->IsStatic()) continue;
        Recorder reader(data, at);
        inner.system.RestoreBodyState(*body, reader);
    }
    inner.active = inner.awake();
    inner.merge(inner.changed, inner.active);
    inner.listener.contacts.clear();
    return Correction::Changed;
}

std::size_t World::saved() const {
    std::size_t size = 0;
    for (const Saved &entry : inner_->saved) size += entry.size();
    return size;
}

// --- queries

std::optional<Hit> World::ray(const Vector &from, const Vector &way, const Filter &filter) const {
    const JPH::RRayCast ray(JPH::RVec3(meters(from)), meters(way));
    JPH::ClosestHitCollisionCollector<JPH::CastRayCollector> found;
    inner_->system.GetNarrowPhaseQueryNoLock().CastRay(ray, JPH::RayCastSettings(), found, {}, {}, Chosen(filter));
    if (!found.HadHit()) return std::nullopt;
    Hit hit;
    hit.fraction = found.mHit.mFraction;
    const JPH::RVec3 position = ray.GetPointOnRay(hit.fraction);
    hit.position = units(JPH::Vec3(position));
    const JPH::Body *body = inner_->system.GetBodyLockInterfaceNoLock().TryGetBody(found.mHit.mBodyID);
    hit.normal = plain(body->GetWorldSpaceSurfaceNormal(found.mHit.mSubShapeID2, position));
    inner_->describe(hit, found.mHit.mBodyID, found.mHit.mSubShapeID2);
    return hit;
}

std::optional<Hit> World::Inner::sweep(const JPH::Shape &shape, JPH::RMat44Arg start, JPH::Vec3Arg way, const Filter &filter) const {
    JPH::ShapeCastSettings settings;
    settings.mReturnDeepestPoint = true;
    settings.mBackFaceModeConvex = JPH::EBackFaceMode::CollideWithBackFaces;  // tells also that it is inside if the way leads out
    settings.mActiveEdgeMode = JPH::EActiveEdgeMode::CollideWithAll;
    const float shrink = shrink_of(shape);
    const JPH::RMat44 center = start.PreTranslated(shape.GetCenterOfMass());
    const JPH::RShapeCast cast(&shape, JPH::Vec3::sReplicate(1 - shrink), center, way);
    const JPH::RVec3 base = center.GetTranslation();
    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> found;
    system.GetNarrowPhaseQueryNoLock().CastShape(cast, settings, base, found, {}, {}, Chosen(filter));
    if (!found.HadHit()) return std::nullopt;
    Hit hit;
    const JPH::Vec3 normal = -found.mHit.mPenetrationAxis.NormalizedOr(JPH::Vec3::sZero());
    // the shape reaches farther than the smaller one there
    const float reach = std::max((way * found.mHit.mFraction - found.mHit.mContactPointOn1).Dot(normal), 0.0f) * shrink / (1 - shrink);
    const float speed = -way.Dot(normal);
    hit.fraction = found.mHit.mFraction;
    if (hit.fraction <= 0) hit.depth = std::max((found.mHit.mPenetrationDepth + reach) * kMeter, 0.0f);
    else if (speed * hit.fraction > reach) hit.fraction -= reach / speed;
    else hit.fraction = 0;
    hit.position = units(JPH::Vec3(base + found.mHit.mContactPointOn2));
    hit.normal = plain(normal);
    describe(hit, found.mHit.mBodyID2, found.mHit.mSubShapeID2);
    return hit;
}

std::optional<Hit> World::sweep(const Shape &shape, const Vector &from, const Rotation &rotation, const Vector &way, const Filter &filter) const {
    if (!shape.solid()) return std::nullopt;
    return inner_->sweep(*shape.data().shape, JPH::RMat44::sRotationTranslation(quat(rotation), JPH::RVec3(meters(from))), meters(way), filter);
}

std::optional<Hit> World::sweep_box(const Vector &mins, const Vector &maxs, const Vector &from, const Vector &way, const Filter &filter) const {
    JPH::Vec3 center;
    JPH::BoxShape box(inner_->local_box(mins, maxs, center), 0.0f);
    box.SetEmbedded();
    return inner_->sweep(box, JPH::RMat44::sTranslation(JPH::RVec3(meters(from) + center)), meters(way), filter);
}

std::vector<Id> World::Inner::touching(const JPH::Shape &shape, JPH::RMat44Arg place, const Filter &filter) const {
    JPH::CollideShapeSettings settings;
    settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
    settings.mActiveEdgeMode = JPH::EActiveEdgeMode::CollideWithAll;
    JPH::ClosestHitPerBodyCollisionCollector<JPH::CollideShapeCollector> found;
    system.GetNarrowPhaseQueryNoLock().CollideShape(&shape, JPH::Vec3::sReplicate(1 - shrink_of(shape)), place.PreTranslated(shape.GetCenterOfMass()), settings, place.GetTranslation(), found, {}, {}, Chosen(filter));
    std::vector<Id> out;
    for (const auto &hit : found.mHits) out.push_back(id_of(*find_any(hit.mBodyID2)));
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::vector<Id> World::touching(const Shape &shape, const Vector &position, const Rotation &rotation, const Filter &filter) const {
    if (!shape.solid()) return {};
    return inner_->touching(*shape.data().shape, JPH::RMat44::sRotationTranslation(quat(rotation), JPH::RVec3(meters(position))), filter);
}

std::vector<Id> World::touching_box(const Vector &mins, const Vector &maxs, const Filter &filter) const {
    JPH::Vec3 center;
    JPH::BoxShape box(inner_->local_box(mins, maxs, center), 0.0f);
    box.SetEmbedded();
    return inner_->touching(box, JPH::RMat44::sTranslation(JPH::RVec3(center)), filter);
}

}  // namespace lucid::physics
