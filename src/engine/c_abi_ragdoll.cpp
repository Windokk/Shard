#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <shard/shard_ragdoll.h>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>

#include "engine/core/collision/collision_profile.hpp"
#include "engine/physics/physics_manager.hpp"
#include "engine/plugins/abi/c_handles.hpp"
#include "engine/plugins/abi/c_internal.hpp"
#include "engine/world/actor.hpp"
#include "engine/world/engine.hpp"

namespace Shard::Engine::Plugins::CAbi {

    namespace {
        constexpr uint64_t kRagdollBit = 1ull << 63;

        struct Ragdoll {
            ShardActor owner = 0;
            uint64_t userData = 0;
            uint32_t mode = SHARD_RAGDOLL_DYNAMIC;
            std::vector<JPH::BodyID> bodies;
            std::vector<int32_t> parents;
            std::vector<JPH::Ref<JPH::SwingTwistConstraint>> joints;
        };

        OwnedTable<Ragdoll> gRagdolls;
        std::mutex gMutex;
        std::unordered_map<uint32_t, RagdollPartInfo> gParts;
        std::unordered_map<PluginOwner, bool> gHooked;

        Physics::PhysicsManager* Manager()
        {
            Core::IEngineContext* engine = Core::gSharedEnginePtr;
            Physics::PhysicsManager* physics = engine ? engine->GetPhysicsManager() : nullptr;
            return physics && physics->IsInitialized() ? physics : nullptr;
        }

        bool Finite(const float* v, int n) { for (int i = 0; i < n; ++i) if (!std::isfinite(v[i])) return false; return true; }
        bool FiniteD(const double* v) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }
        bool ValidQuat(const float q[4]) { return Finite(q, 4) && q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3] > 1e-12f; }
        bool ValidPose(const ShardRagdollPose& p) { return FiniteD(p.position) && ValidQuat(p.rotation); }

        JPH::RVec3 Position(const double p[3]) { return JPH::RVec3(p[0], p[1], p[2]); }
        JPH::Vec3 Vector(const float v[3]) { return JPH::Vec3(v[0], v[1], v[2]); }
        JPH::Quat Rotation(const float q[4])
        {
            const glm::quat n = glm::normalize(glm::quat(q[3], q[0], q[1], q[2]));
            return JPH::Quat(n.x, n.y, n.z, n.w);
        }
        void Out(JPH::Vec3Arg v, float out[3]) { out[0] = v.GetX(); out[1] = v.GetY(); out[2] = v.GetZ(); }

        void Remove(Physics::PhysicsManager* physics, Ragdoll& ragdoll)
        {
            {
                std::lock_guard<std::mutex> lock(gMutex);
                for (JPH::BodyID id : ragdoll.bodies) gParts.erase(id.GetIndexAndSequenceNumber());
            }
            if (physics) {
                for (const auto& joint : ragdoll.joints)
                    if (joint) physics->GetPhysicsSystem().RemoveConstraint(joint);
                for (JPH::BodyID id : ragdoll.bodies) physics->RemoveBody(id);
            }
            ragdoll.joints.clear();
            ragdoll.bodies.clear();
        }

        void HookRelease(PluginContext& ctx, PluginOwner owner)
        {
            {
                std::lock_guard<std::mutex> lock(gMutex);
                if (gHooked[owner]) return;
                gHooked[owner] = true;
            }
            ctx.OnRelease("physics-ragdolls", [owner] {
                Physics::PhysicsManager* physics = Manager();
                for (const auto& ragdoll : gRagdolls.RemoveOwner(owner)) Remove(physics, *ragdoll);
                std::lock_guard<std::mutex> lock(gMutex);
                gHooked.erase(owner);
            });
        }

        JPH::RefConst<JPH::Shape> BuildShape(const ShardRagdollPart& part)
        {
            const float* s = part.size;
            if (part.shape == SHARD_RAGDOLL_CAPSULE && s[0] > 0.0f && s[1] > 0.0f)
                return new JPH::CapsuleShape(s[0], s[1]);
            if (part.shape == SHARD_RAGDOLL_SPHERE && s[0] > 0.0f)
                return new JPH::SphereShape(s[0]);
            if (part.shape == SHARD_RAGDOLL_BOX && s[0] > 0.0f && s[1] > 0.0f && s[2] > 0.0f) {
                const JPH::Vec3 half(std::max(s[0], 0.001f), std::max(s[1], 0.001f), std::max(s[2], 0.001f));
                return new JPH::BoxShape(half, std::min(0.05f, std::min(half.GetX(), std::min(half.GetY(), half.GetZ()))));
            }
            return nullptr;
        }

        const char* CheckPart(const ShardRagdollPart& p, uint32_t index)
        {
            if (index == 0 ? p.parent != -1 : (p.parent < 0 || uint32_t(p.parent) >= index)) return "the parent must be an earlier part, and only the first one has none";
            if (!Finite(p.size, 3) || !std::isfinite(p.mass) || p.mass < 0.0f) return "a size or a mass is not valid";
            if (!FiniteD(p.position) || !ValidQuat(p.rotation)) return "the pose is not valid";
            if (index == 0) return nullptr;
            const float limits[] = { p.swingNormal, p.swingPlane, p.twistMin, p.twistMax, p.frictionTorque };
            if (!FiniteD(p.joint) || !Finite(p.twistAxis, 3) || !Finite(p.planeAxis, 3) || !Finite(limits, 5)) return "the joint is not finite";
            const JPH::Vec3 twist = Vector(p.twistAxis), plane = Vector(p.planeAxis);
            if (twist.LengthSq() < 1e-12f || plane.LengthSq() < 1e-12f || twist.Normalized().Cross(plane.Normalized()).LengthSq() < 1e-6f)
                return "twistAxis and planeAxis must be two different directions";
            return nullptr;
        }

        ShardResult Find(ShardPluginCtx handle, ShardRagdoll ragdoll, Physics::PhysicsManager*& physics, std::shared_ptr<Ragdoll>& out)
        {
            if (!OnScriptThread()) return SHARD_E_WRONG_THREAD;
            physics = Manager();
            if (!physics) return SHARD_E_UNSUPPORTED;
            if (!(ragdoll & kRagdollBit)) return SHARD_E_STALE_HANDLE;
            out = gRagdolls.Get(PluginOwner(handle), ragdoll & ~kRagdollBit);
            return out ? SHARD_OK : SHARD_E_STALE_HANDLE;
        }

        template <typename Fn>
        ShardResult With(ShardPluginCtx handle, ShardRagdoll ragdoll, Fn&& fn)
        {
            try {
                Physics::PhysicsManager* physics = nullptr;
                std::shared_ptr<Ragdoll> found;
                if (const ShardResult r = Find(handle, ragdoll, physics, found); r != SHARD_OK) return r;
                return fn(*physics, *found);
            } catch (...) { return SHARD_E_INTERNAL; }
        }

        bool ValidPoses(const Ragdoll& ragdoll, const ShardRagdollPose* poses, uint32_t count)
        {
            if (!poses || count != ragdoll.bodies.size()) return false;
            return std::all_of(poses, poses + count, ValidPose);
        }

        ShardResult SHARD_CALL Create(ShardPluginCtx handle, const ShardRagdollDesc* desc, ShardRagdoll* out)
        {
            try {
                if (!out) return SHARD_E_INVALID_ARG;
                *out = 0;
                if (!OnScriptThread()) return SHARD_E_WRONG_THREAD;
                PluginContext* ctx = FindContext(handle);
                if (!ctx) return SHARD_E_STALE_HANDLE;
                Physics::PhysicsManager* physics = Manager();
                if (!physics) return SHARD_E_UNSUPPORTED;
                if (!desc || desc->structSize < sizeof(ShardRagdollDesc) || !desc->parts || desc->partCount == 0 || desc->partCount > SHARD_RAGDOLL_MAX_PARTS)
                    return SHARD_E_INVALID_ARG;
                const float surface[] = { desc->friction, desc->restitution, desc->linearDamping, desc->angularDamping };
                if (!Finite(surface, 4)) return SHARD_E_INVALID_ARG;
                if (desc->owner && !ActorOf(desc->owner)) return SHARD_E_NOT_FOUND;
                const std::string profile = ToString(desc->profile);
                if (!profile.empty() && !Collision::ProfileRegistry::Get().Exists(profile)) return SHARD_E_NOT_FOUND;

                const uint32_t stride = desc->parts->structSize;
                if (stride < sizeof(ShardRagdollPart)) return SHARD_E_INVALID_ARG;
                std::vector<ShardRagdollPart> parts(desc->partCount);
                std::vector<JPH::RefConst<JPH::Shape>> shapes(desc->partCount);
                for (uint32_t i = 0; i < desc->partCount; ++i) {
                    std::memcpy(&parts[i], reinterpret_cast<const uint8_t*>(desc->parts) + size_t(i) * stride, sizeof(ShardRagdollPart));
                    const char* why = CheckPart(parts[i], i);
                    if (!why) {
                        shapes[i] = BuildShape(parts[i]);
                        if (!shapes[i]) why = "unknown shape, or a size that is not positive";
                    }
                    if (why) {
                        ctx->Error("ragdoll part " + std::to_string(i) + " : " + why);
                        return SHARD_E_INVALID_ARG;
                    }
                }

                auto ragdoll = std::make_shared<Ragdoll>();
                ragdoll->owner = desc->owner;
                ragdoll->userData = desc->userData;
                ragdoll->mode = (desc->flags & SHARD_RAGDOLL_START_KINEMATIC) ? SHARD_RAGDOLL_KINEMATIC : SHARD_RAGDOLL_DYNAMIC;
                const JPH::EMotionType motion = ragdoll->mode == SHARD_RAGDOLL_KINEMATIC ? JPH::EMotionType::Kinematic : JPH::EMotionType::Dynamic;

                for (uint32_t i = 0; i < desc->partCount; ++i) {
                    const ShardRagdollPart& p = parts[i];
                    JPH::BodyCreationSettings settings(shapes[i], Position(p.position), Rotation(p.rotation), motion, JPH::ObjectLayer(0));
                    settings.mFriction = std::max(desc->friction, 0.0f);
                    settings.mRestitution = std::clamp(desc->restitution, 0.0f, 1.0f);
                    settings.mLinearDamping = std::max(desc->linearDamping, 0.0f);
                    settings.mAngularDamping = std::max(desc->angularDamping, 0.0f);
                    settings.mMotionQuality = JPH::EMotionQuality::LinearCast;
                    if (p.mass > 0.0f) {
                        settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
                        settings.mMassPropertiesOverride.mMass = p.mass;
                    }
                    Physics::ColliderState state;
                    if (!physics->Collision().MakeState(profile, true, nullptr, state)) {
                        Remove(physics, *ragdoll);
                        return SHARD_E_OUT_OF_MEMORY;
                    }
                    physics->Collision().Configure(state, settings, motion);
                    const JPH::BodyID id = physics->CreateBody(settings, nullptr, std::move(state), JPH::EActivation::Activate);
                    if (id.IsInvalid()) {
                        Remove(physics, *ragdoll);
                        return SHARD_E_OUT_OF_MEMORY;
                    }
                    ragdoll->bodies.push_back(id);
                    ragdoll->parents.push_back(p.parent);
                }

                for (uint32_t i = 1; i < desc->partCount; ++i) {
                    const ShardRagdollPart& p = parts[i];
                    const JPH::Vec3 twist = Vector(p.twistAxis).Normalized();
                    const JPH::Vec3 plane = (Vector(p.planeAxis) - twist * twist.Dot(Vector(p.planeAxis))).Normalized();
                    JPH::SwingTwistConstraintSettings settings;
                    settings.mPosition1 = settings.mPosition2 = Position(p.joint);
                    settings.mTwistAxis1 = settings.mTwistAxis2 = twist;
                    settings.mPlaneAxis1 = settings.mPlaneAxis2 = plane;
                    settings.mNormalHalfConeAngle = std::clamp(p.swingNormal, 0.0f, JPH::JPH_PI);
                    settings.mPlaneHalfConeAngle = std::clamp(p.swingPlane, 0.0f, JPH::JPH_PI);
                    settings.mTwistMinAngle = std::clamp(p.twistMin, -JPH::JPH_PI, 0.0f);
                    settings.mTwistMaxAngle = std::clamp(p.twistMax, 0.0f, JPH::JPH_PI);
                    settings.mMaxFrictionTorque = std::max(p.frictionTorque, 0.0f);
                    auto* joint = static_cast<JPH::SwingTwistConstraint*>(
                        physics->GetBodyInterface().CreateConstraint(&settings, ragdoll->bodies[size_t(p.parent)], ragdoll->bodies[i]));
                    if (!joint) {
                        Remove(physics, *ragdoll);
                        return SHARD_E_INTERNAL;
                    }
                    physics->GetPhysicsSystem().AddConstraint(joint);
                    ragdoll->joints.emplace_back(joint);
                }

                for (uint32_t i = 1; i < desc->partCount; ++i) {
                    if (desc->flags & SHARD_RAGDOLL_NO_SELF_COLLISION) {
                        for (uint32_t k = 0; k < i; ++k)
                            physics->Collision().IgnoreCollision(ragdoll->bodies[k], ragdoll->bodies[i], true);
                    } else {
                        physics->Collision().IgnoreCollision(ragdoll->bodies[size_t(parts[i].parent)], ragdoll->bodies[i], true);
                    }
                }

                const ShardRagdoll result = gRagdolls.Add(PluginOwner(handle), ragdoll) | kRagdollBit;
                HookRelease(*ctx, PluginOwner(handle));
                {
                    std::lock_guard<std::mutex> lock(gMutex);
                    for (uint32_t i = 0; i < desc->partCount; ++i)
                        gParts[ragdoll->bodies[i].GetIndexAndSequenceNumber()] = RagdollPartInfo{ result, i, ragdoll->userData, ragdoll->owner };
                }
                *out = result;
                return SHARD_OK;
            } catch (...) { return SHARD_E_INTERNAL; }
        }

        ShardResult SHARD_CALL Destroy(ShardPluginCtx handle, ShardRagdoll ragdoll)
        {
            try {
                if (!OnScriptThread()) return SHARD_E_WRONG_THREAD;
                std::shared_ptr<Ragdoll> removed;
                if (!(ragdoll & kRagdollBit) || !gRagdolls.Remove(PluginOwner(handle), ragdoll & ~kRagdollBit, &removed)) return SHARD_E_STALE_HANDLE;
                Remove(Manager(), *removed);
                return SHARD_OK;
            } catch (...) { return SHARD_E_INTERNAL; }
        }

        ShardResult SHARD_CALL SetMode(ShardPluginCtx handle, ShardRagdoll ragdoll, uint32_t mode)
        {
            if (mode > SHARD_RAGDOLL_KINEMATIC) return SHARD_E_INVALID_ARG;
            return With(handle, ragdoll, [&](Physics::PhysicsManager& physics, Ragdoll& r) {
                r.mode = mode;
                const JPH::EMotionType motion = mode == SHARD_RAGDOLL_KINEMATIC ? JPH::EMotionType::Kinematic : JPH::EMotionType::Dynamic;
                for (JPH::BodyID id : r.bodies)
                    physics.GetBodyInterface().SetMotionType(id, motion, JPH::EActivation::Activate);
                return SHARD_OK;
            });
        }

        ShardResult SHARD_CALL GetPose(ShardPluginCtx handle, ShardRagdoll ragdoll, ShardRagdollPose* out, uint32_t capacity, uint32_t* count)
        {
            if (!count || (capacity && !out)) return SHARD_E_INVALID_ARG;
            *count = 0;
            return With(handle, ragdoll, [&](Physics::PhysicsManager& physics, Ragdoll& r) {
                *count = uint32_t(r.bodies.size());
                for (uint32_t i = 0; i < capacity && i < r.bodies.size(); ++i) {
                    JPH::RVec3 position;
                    JPH::Quat rotation;
                    physics.GetBodyInterface().GetPositionAndRotation(r.bodies[i], position, rotation);
                    out[i].position[0] = double(position.GetX()); out[i].position[1] = double(position.GetY()); out[i].position[2] = double(position.GetZ());
                    out[i].rotation[0] = rotation.GetX(); out[i].rotation[1] = rotation.GetY(); out[i].rotation[2] = rotation.GetZ(); out[i].rotation[3] = rotation.GetW();
                }
                return SHARD_OK;
            });
        }

        ShardResult SHARD_CALL SetPose(ShardPluginCtx handle, ShardRagdoll ragdoll, const ShardRagdollPose* poses, uint32_t count)
        {
            return With(handle, ragdoll, [&](Physics::PhysicsManager& physics, Ragdoll& r) -> ShardResult {
                if (!ValidPoses(r, poses, count)) return SHARD_E_INVALID_ARG;
                JPH::BodyInterface& bodies = physics.GetBodyInterface();
                for (uint32_t i = 0; i < count; ++i) {
                    bodies.SetPositionAndRotation(r.bodies[i], Position(poses[i].position), Rotation(poses[i].rotation), JPH::EActivation::Activate);
                    bodies.SetLinearAndAngularVelocity(r.bodies[i], JPH::Vec3::sZero(), JPH::Vec3::sZero());
                    physics.Collision().NotifyTeleport(r.bodies[i]);
                }
                for (const auto& joint : r.joints) joint->ResetWarmStart();
                return SHARD_OK;
            });
        }

        ShardResult SHARD_CALL DriveKinematic(ShardPluginCtx handle, ShardRagdoll ragdoll, const ShardRagdollPose* poses, uint32_t count, float seconds)
        {
            if (!(seconds > 0.0f) || !std::isfinite(seconds)) return SHARD_E_INVALID_ARG;
            return With(handle, ragdoll, [&](Physics::PhysicsManager& physics, Ragdoll& r) -> ShardResult {
                if (r.mode != SHARD_RAGDOLL_KINEMATIC || !ValidPoses(r, poses, count)) return SHARD_E_INVALID_ARG;
                for (uint32_t i = 0; i < count; ++i)
                    physics.GetBodyInterface().MoveKinematic(r.bodies[i], Position(poses[i].position), Rotation(poses[i].rotation), seconds);
                return SHARD_OK;
            });
        }

        ShardResult SHARD_CALL DriveMotors(ShardPluginCtx handle, ShardRagdoll ragdoll, const ShardRagdollMotor* motor, const ShardRagdollPose* poses, uint32_t count)
        {
            const bool off = !poses && count == 0;
            if (!off) {
                if (!motor || motor->structSize < sizeof(ShardRagdollMotor)) return SHARD_E_INVALID_ARG;
                if (!(motor->frequency > 0.0f) || !std::isfinite(motor->frequency) || !(motor->damping >= 0.0f) || !std::isfinite(motor->damping) ||
                    !(motor->maxTorque >= 0.0f) || !std::isfinite(motor->maxTorque)) return SHARD_E_INVALID_ARG;
            }
            return With(handle, ragdoll, [&](Physics::PhysicsManager& physics, Ragdoll& r) -> ShardResult {
                if (!off && !ValidPoses(r, poses, count)) return SHARD_E_INVALID_ARG;
                for (uint32_t i = 1; i < r.bodies.size(); ++i) {
                    JPH::SwingTwistConstraint& joint = *r.joints[i - 1];
                    if (off) {
                        joint.SetSwingMotorState(JPH::EMotorState::Off);
                        joint.SetTwistMotorState(JPH::EMotorState::Off);
                        continue;
                    }
                    for (JPH::MotorSettings* settings : { &joint.GetSwingMotorSettings(), &joint.GetTwistMotorSettings() }) {
                        settings->mSpringSettings = JPH::SpringSettings(JPH::ESpringMode::FrequencyAndDamping, motor->frequency, motor->damping);
                        settings->SetTorqueLimit(motor->maxTorque);
                    }
                    const JPH::Quat parent = Rotation(poses[size_t(r.parents[i])].rotation);
                    joint.SetTargetOrientationBS((parent.Conjugated() * Rotation(poses[i].rotation)).Normalized());
                    joint.SetSwingMotorState(JPH::EMotorState::Position);
                    joint.SetTwistMotorState(JPH::EMotorState::Position);
                }
                physics.GetBodyInterface().ActivateBodies(r.bodies.data(), int(r.bodies.size()));
                return SHARD_OK;
            });
        }

        ShardResult SHARD_CALL GetVelocity(ShardPluginCtx handle, ShardRagdoll ragdoll, uint32_t part, float linear[3], float angular[3])
        {
            return With(handle, ragdoll, [&](Physics::PhysicsManager& physics, Ragdoll& r) -> ShardResult {
                if (part >= r.bodies.size()) return SHARD_E_INVALID_ARG;
                if (linear) Out(physics.GetBodyInterface().GetLinearVelocity(r.bodies[part]), linear);
                if (angular) Out(physics.GetBodyInterface().GetAngularVelocity(r.bodies[part]), angular);
                return SHARD_OK;
            });
        }

        ShardResult SHARD_CALL SetVelocity(ShardPluginCtx handle, ShardRagdoll ragdoll, const float linear[3], const float angular[3])
        {
            if ((linear && !Finite(linear, 3)) || (angular && !Finite(angular, 3))) return SHARD_E_INVALID_ARG;
            return With(handle, ragdoll, [&](Physics::PhysicsManager& physics, Ragdoll& r) {
                JPH::BodyInterface& bodies = physics.GetBodyInterface();
                for (JPH::BodyID id : r.bodies) {
                    if (linear) bodies.SetLinearVelocity(id, Vector(linear));
                    if (angular) bodies.SetAngularVelocity(id, Vector(angular));
                }
                bodies.ActivateBodies(r.bodies.data(), int(r.bodies.size()));
                return SHARD_OK;
            });
        }

        ShardResult SHARD_CALL AddImpulse(ShardPluginCtx handle, ShardRagdoll ragdoll, uint32_t part, const float impulse[3], const float point[3])
        {
            if (!impulse || !Finite(impulse, 3) || (point && !Finite(point, 3))) return SHARD_E_INVALID_ARG;
            return With(handle, ragdoll, [&](Physics::PhysicsManager& physics, Ragdoll& r) -> ShardResult {
                if (part >= r.bodies.size()) return SHARD_E_INVALID_ARG;
                if (point) physics.GetBodyInterface().AddImpulse(r.bodies[part], Vector(impulse), JPH::RVec3(point[0], point[1], point[2]));
                else physics.GetBodyInterface().AddImpulse(r.bodies[part], Vector(impulse));
                physics.GetBodyInterface().ActivateBody(r.bodies[part]);
                return SHARD_OK;
            });
        }

        ShardResult SHARD_CALL IsActive(ShardPluginCtx handle, ShardRagdoll ragdoll, int32_t* out)
        {
            if (!out) return SHARD_E_INVALID_ARG;
            *out = SHARD_FALSE;
            return With(handle, ragdoll, [&](Physics::PhysicsManager& physics, Ragdoll& r) {
                for (JPH::BodyID id : r.bodies)
                    if (physics.GetBodyInterface().IsActive(id)) { *out = SHARD_TRUE; break; }
                return SHARD_OK;
            });
        }

        ShardResult SHARD_CALL Activate(ShardPluginCtx handle, ShardRagdoll ragdoll)
        {
            return With(handle, ragdoll, [&](Physics::PhysicsManager& physics, Ragdoll& r) {
                physics.GetBodyInterface().ActivateBodies(r.bodies.data(), int(r.bodies.size()));
                return SHARD_OK;
            });
        }
    }

    bool FindRagdollPart(uint32_t body, RagdollPartInfo& out)
    {
        std::lock_guard<std::mutex> lock(gMutex);
        auto it = gParts.find(body);
        if (it == gParts.end()) return false;
        out = it->second;
        return true;
    }

    void RagdollBeginFrame()
    {
        std::vector<std::pair<PluginOwner, uint64_t>> orphans;
        std::vector<std::pair<PluginOwner, std::pair<uint64_t, ShardActor>>> owned;
        gRagdolls.ForEachAll([&](uint64_t handle, const Ragdoll& r, PluginOwner owner) {
            if (r.owner) owned.push_back({ owner, { handle, r.owner } });
        });
        for (const auto& [owner, entry] : owned)
            if (!ActorOf(entry.second)) orphans.push_back({ owner, entry.first });
        for (const auto& [owner, handle] : orphans) {
            std::shared_ptr<Ragdoll> removed;
            if (gRagdolls.Remove(owner, handle, &removed)) Remove(Manager(), *removed);
        }
    }

    const void* RagdollApi()
    {
        static const ShardRagdollApi api = {
            sizeof(ShardRagdollApi),
            &Create, &Destroy, &SetMode, &GetPose, &SetPose, &DriveKinematic, &DriveMotors,
            &GetVelocity, &SetVelocity, &AddImpulse, &IsActive, &Activate };
        return &api;
    }
}
