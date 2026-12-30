// An experiment behind LUCID_BENCH: boxes in a world of Jolt, to compare it with the physics of the engine.
#pragma once

#include <Jolt/Jolt.h>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <cmath>
#include <memory>
#include <stdexcept>
#include <vector>

namespace lucid {

// Units are inches like in the engine, Jolt gets meters.
class BenchWorld {
public:
    static constexpr float kScale = 0.0254f;

    explicit BenchWorld(int threads) {
        pairs_.EnableCollision(0, 1);
        pairs_.EnableCollision(1, 1);
        layers_.MapObjectToBroadPhaseLayer(0, JPH::BroadPhaseLayer(0));
        layers_.MapObjectToBroadPhaseLayer(1, JPH::BroadPhaseLayer(1));
        filter_ = std::make_unique<JPH::ObjectVsBroadPhaseLayerFilterTable>(layers_, 2, pairs_, 2);
        system_.Init(16384, 0, 65536, 32768, layers_, *filter_, pairs_);
        system_.SetGravity(JPH::Vec3(0, 0, -600 * kScale));
        if (threads > 0) {
            jobs_ = std::make_unique<JPH::JobSystemThreadPool>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, threads);
        } else {
            jobs_ = std::make_unique<JPH::JobSystemSingleThreaded>(JPH::cMaxPhysicsJobs);
        }
    }

    ~BenchWorld() {
        auto &bodies = system_.GetBodyInterface();
        for (const auto &id : all_) {
            bodies.RemoveBody(id);
            bodies.DestroyBody(id);
        }
    }

    void box(float x, float y, float z, float hx, float hy, float hz, float mass) {
        const JPH::ShapeRefC shape = new JPH::BoxShape(JPH::Vec3(hx, hy, hz) * kScale);
        JPH::BodyCreationSettings settings(shape, JPH::RVec3(x, y, z) * kScale, JPH::Quat::sIdentity(),
                                           mass > 0 ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static, mass > 0 ? 1 : 0);
        settings.mFriction = 0.8f;
        if (mass > 0) {
            settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
            settings.mMassPropertiesOverride.mMass = mass;
        }
        add(settings, mass > 0);
    }

    // a square of hills around the origin
    void hills(int cells, float size, float height) {
        JPH::TriangleList triangles;
        const auto corner = [&](int x, int y) {
            const float px = (static_cast<float>(x) - static_cast<float>(cells) / 2) * size;
            const float py = (static_cast<float>(y) - static_cast<float>(cells) / 2) * size;
            return JPH::Float3(px * kScale, py * kScale, std::sin(px * 0.01f) * std::cos(py * 0.013f) * height * kScale);
        };
        for (int x = 0; x < cells; ++x) {
            for (int y = 0; y < cells; ++y) {
                triangles.push_back({corner(x, y), corner(x + 1, y), corner(x + 1, y + 1)});
                triangles.push_back({corner(x, y), corner(x + 1, y + 1), corner(x, y + 1)});
            }
        }
        const auto result = JPH::MeshShapeSettings(triangles).Create();
        if (result.HasError()) throw std::runtime_error(result.GetError().c_str());
        JPH::BodyCreationSettings settings(result.Get(), JPH::RVec3::sZero(), JPH::Quat::sIdentity(), JPH::EMotionType::Static, 0);
        settings.mFriction = 0.8f;
        add(settings, false);
    }

    void optimize() { system_.OptimizeBroadPhase(); }

    // 0, or bits for the limit that was too low
    int step(float seconds) { return static_cast<int>(system_.Update(seconds, 1, &temporary_, jobs_.get())); }

    int awake() const { return static_cast<int>(system_.GetNumActiveBodies(JPH::EBodyType::RigidBody)); }
    std::size_t size() const { return moving_.size(); }

    // position and rotation, 7 numbers
    void read(std::size_t index, float *out) const {
        JPH::RVec3 position;
        JPH::Quat rotation;
        system_.GetBodyInterfaceNoLock().GetPositionAndRotation(moving_[index], position, rotation);
        out[0] = position.GetX() / kScale;
        out[1] = position.GetY() / kScale;
        out[2] = position.GetZ() / kScale;
        out[3] = rotation.GetX();
        out[4] = rotation.GetY();
        out[5] = rotation.GetZ();
        out[6] = rotation.GetW();
    }

private:
    // before every other member: they already allocate with it
    static bool prepare() {
        static const bool ready = [] {
            JPH::RegisterDefaultAllocator();
            JPH::Factory::sInstance = new JPH::Factory();
            JPH::RegisterTypes();
            return true;
        }();
        return ready;
    }

    void add(const JPH::BodyCreationSettings &settings, bool moves) {
        const auto id = system_.GetBodyInterface().CreateAndAddBody(settings, moves ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        if (id.IsInvalid()) throw std::runtime_error("too many bodies");
        all_.push_back(id);
        if (moves) moving_.push_back(id);
    }

    bool ready_ = prepare();
    JPH::ObjectLayerPairFilterTable pairs_{2};
    JPH::BroadPhaseLayerInterfaceTable layers_{2, 2};
    std::unique_ptr<JPH::ObjectVsBroadPhaseLayerFilterTable> filter_;
    JPH::TempAllocatorImplWithMallocFallback temporary_{32 * 1024 * 1024};
    std::unique_ptr<JPH::JobSystem> jobs_;
    JPH::PhysicsSystem system_;
    std::vector<JPH::BodyID> all_, moving_;
};

}  // namespace lucid
