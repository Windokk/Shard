#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include <shard/shard_physics.h>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/PhysicsMaterialSimple.h>
#include <Jolt/Physics/Collision/Shape/CompoundShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>

#include "engine/core/tags/tag.hpp"
#include "engine/physics/physics_body.hpp"
#include "engine/physics/physics_events.hpp"
#include "engine/physics/physics_manager.hpp"
#include "engine/plugins/abi/c_handles.hpp"
#include "engine/plugins/abi/c_internal.hpp"
#include "engine/world/actor.hpp"
#include "engine/world/engine.hpp"

namespace Shard::Engine::Plugins::CAbi {

    namespace {
        using Objects::Components::PhysicsBody;

        glm::vec3 Vec(const float v[3]) { return glm::vec3(v[0], v[1], v[2]); }
        void Out(const glm::vec3& v, float out[3]) { out[0] = v.x; out[1] = v.y; out[2] = v.z; }
        template <typename Scalar>
        bool Finite(const Scalar* v) { return v && std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }
        bool FiniteQ(const float q[4]) { return std::isfinite(q[0]) && std::isfinite(q[1]) && std::isfinite(q[2]) && std::isfinite(q[3]) && (q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]) > 1e-12f; }

        Physics::PhysicsManager* Manager()
        {
            Core::IEngineContext* engine = Core::gSharedEnginePtr;
            return engine ? engine->GetPhysicsManager() : nullptr;
        }

        ShardResult BodyOf(ShardActor handle, std::shared_ptr<PhysicsBody>& out)
        {
            if (!OnScriptThread()) return SHARD_E_WRONG_THREAD;
            std::shared_ptr<Objects::Actor> actor = ActorOf(handle);
            if (!actor) return SHARD_E_STALE_HANDLE;
            Core::IEngineContext* engine = Core::gSharedEnginePtr;
            if (!engine) return SHARD_E_UNSUPPORTED;
            for (const auto& body : actor->GetComponents<PhysicsBody>()) {
                if (body->GetBodyID().IsInvalid()) continue;
                out = body;
                return SHARD_OK;
            }
            return SHARD_E_NOT_FOUND;
        }

        template <typename Fn>
        ShardResult WithBody(ShardActor actor, const float* vector, Fn&& fn)
        {
            try {
                if (vector && !Finite(vector)) return SHARD_E_INVALID_ARG;
                std::shared_ptr<PhysicsBody> body;
                const ShardResult r = BodyOf(actor, body);
                if (r != SHARD_OK) return r;
                fn(*body);
                return SHARD_OK;
            } catch (...) { return SHARD_E_INTERNAL; }
        }

        ShardResult SHARD_CALL GetVelocity(ShardActor actor, float out[3])
        {
            if (!out) return SHARD_E_INVALID_ARG;
            return WithBody(actor, nullptr, [&](PhysicsBody& b) { Out(b.GetLinearVelocity(), out); });
        }
        ShardResult SHARD_CALL SetVelocity(ShardActor actor, const float v[3])
        {
            if (!v) return SHARD_E_INVALID_ARG;
            return WithBody(actor, v, [&](PhysicsBody& b) { b.SetLinearVelocity(Vec(v)); });
        }
        ShardResult SHARD_CALL GetAngularVelocity(ShardActor actor, float out[3])
        {
            if (!out) return SHARD_E_INVALID_ARG;
            return WithBody(actor, nullptr, [&](PhysicsBody& b) { Out(b.GetAngularVelocity(), out); });
        }
        ShardResult SHARD_CALL SetAngularVelocity(ShardActor actor, const float v[3])
        {
            if (!v) return SHARD_E_INVALID_ARG;
            return WithBody(actor, v, [&](PhysicsBody& b) { b.SetAngularVelocity(Vec(v)); });
        }
        ShardResult SHARD_CALL AddForce(ShardActor actor, const float f[3])
        {
            if (!f) return SHARD_E_INVALID_ARG;
            return WithBody(actor, f, [&](PhysicsBody& b) { b.AddForce(Vec(f)); });
        }
        ShardResult SHARD_CALL AddForceAtPoint(ShardActor actor, const float f[3], const float p[3])
        {
            if (!f || !p || !Finite(p)) return SHARD_E_INVALID_ARG;
            return WithBody(actor, f, [&](PhysicsBody& b) { b.AddForceAtPoint(Vec(f), Vec(p)); });
        }
        ShardResult SHARD_CALL AddTorque(ShardActor actor, const float t[3])
        {
            if (!t) return SHARD_E_INVALID_ARG;
            return WithBody(actor, t, [&](PhysicsBody& b) { b.AddTorque(Vec(t)); });
        }
        ShardResult SHARD_CALL AddImpulse(ShardActor actor, const float i[3])
        {
            if (!i) return SHARD_E_INVALID_ARG;
            return WithBody(actor, i, [&](PhysicsBody& b) { b.AddImpulse(Vec(i)); });
        }
        ShardResult SHARD_CALL AddImpulseAtPoint(ShardActor actor, const float i[3], const float p[3])
        {
            if (!i || !p || !Finite(p)) return SHARD_E_INVALID_ARG;
            return WithBody(actor, i, [&](PhysicsBody& b) { b.AddImpulseAtPoint(Vec(i), Vec(p)); });
        }
        ShardResult SHARD_CALL AddAngularImpulse(ShardActor actor, const float i[3])
        {
            if (!i) return SHARD_E_INVALID_ARG;
            return WithBody(actor, i, [&](PhysicsBody& b) { b.AddAngularImpulse(Vec(i)); });
        }
        ShardResult SHARD_CALL GetGravity(ShardActor actor, float out[3])
        {
            if (!out) return SHARD_E_INVALID_ARG;
            return WithBody(actor, nullptr, [&](PhysicsBody& b) { Out(b.GetGravity(), out); });
        }
        ShardResult SHARD_CALL SetCustomGravity(ShardActor actor, const float g[3])
        {
            if (!g) return SHARD_E_INVALID_ARG;
            return WithBody(actor, g, [&](PhysicsBody& b) { b.SetCustomGravity(Vec(g)); });
        }

        struct Collider {
            PluginOwner plugin = 0;
            uint64_t handle = 0;
            uint32_t kind = 0;
            JPH::RefConst<JPH::Shape> shape;
            JPH::BodyID body;
            uint32_t sampleCount = 0;   // HEIGHTFIELD : samples per side as the plugin gave them (Jolt rounds its own up to a block), to turn a hit's cell into an index
            ShardActor owner = 0;
            uint64_t userData = 0;
            std::string profile;
            float friction = 0.5f, restitution = 0.0f;
            JPH::RVec3 position = JPH::RVec3::sZero();
            JPH::Quat rotation = JPH::Quat::sIdentity();
            bool poseDirty = false;
            bool shapeDirty = false;
            bool destroyed = false;
        };

        Plugins::CAbi::OwnedTable<Collider> gColliders;
        std::mutex gColliderMutex;
        std::vector<std::shared_ptr<Collider>> gToApply;
        std::mutex gReleaseMutex;
        std::unordered_map<PluginOwner, bool> gReleaseHooked;

        // The most samples along a side Jolt's hierarchical grid can address (14 bits)
        constexpr uint32_t kMaxHeightfieldSamples = 16383;

        // Jolt cuts a height field into blocks of blockSize * blockSize cells and needs at least two blocks along a side. 4 is the compromise the
        // Jolt documentation suggests for terrain : half the memory of 2 for a ray cast cost that is hardly measurable.
        constexpr uint32_t kHeightfieldBlockSize = 4;

        JPH::RefConst<JPH::Shape> BuildMesh(const ShardColliderDesc& desc, std::string& why)
        {
            if (!desc.vertices || !desc.indices || desc.vertexCount == 0 || desc.indexCount == 0 || desc.indexCount % 3 != 0) { why = "a mesh collider needs vertices and a multiple of 3 indices"; return nullptr; }
            for (uint32_t i = 0; i < desc.indexCount; ++i)
                if (desc.indices[i] >= desc.vertexCount) { why = "an index of the mesh collider is out of range"; return nullptr; }
            for (uint32_t i = 0; i < desc.vertexCount * 3; ++i)
                if (!std::isfinite(desc.vertices[i])) { why = "a vertex of the mesh collider is not finite"; return nullptr; }
            JPH::VertexList vertices;
            vertices.reserve(desc.vertexCount);
            for (uint32_t i = 0; i < desc.vertexCount; ++i) vertices.push_back(JPH::Float3(desc.vertices[i * 3], desc.vertices[i * 3 + 1], desc.vertices[i * 3 + 2]));
            JPH::IndexedTriangleList triangles;
            triangles.reserve(desc.indexCount / 3);
            for (uint32_t t = 0; t < desc.indexCount / 3; ++t)
                triangles.push_back(JPH::IndexedTriangle(desc.indices[t * 3], desc.indices[t * 3 + 1], desc.indices[t * 3 + 2], 0, t));
            JPH::MeshShapeSettings settings(std::move(vertices), std::move(triangles));
            settings.mPerTriangleUserData = true;
            const JPH::ShapeSettings::ShapeResult result = settings.Create();
            if (result.HasError()) { why = std::string("Jolt refused the mesh : ") + result.GetError().c_str(); return nullptr; }
            return result.Get();
        }

        JPH::RefConst<JPH::Shape> BuildBoxes(const ShardColliderDesc& desc, std::string& why)
        {
            if (!desc.boxes || desc.boxCount == 0) { why = "a box collider needs boxes"; return nullptr; }
            JPH::StaticCompoundShapeSettings settings;
            for (uint32_t i = 0; i < desc.boxCount; ++i) {
                const float* b = desc.boxes + i * 6;
                for (int k = 0; k < 6; ++k) if (!std::isfinite(b[k])) { why = "a box of the collider is not finite"; return nullptr; }
                const JPH::Vec3 half(std::max(std::abs(b[3]), 0.001f), std::max(std::abs(b[4]), 0.001f), std::max(std::abs(b[5]), 0.001f));
                const float radius = std::min(0.05f, std::min(half.GetX(), std::min(half.GetY(), half.GetZ())));
                settings.AddShape(JPH::Vec3(b[0], b[1], b[2]), JPH::Quat::sIdentity(), new JPH::BoxShape(half, radius));
            }
            const JPH::ShapeSettings::ShapeResult result = settings.Create();
            if (result.HasError()) { why = std::string("Jolt refused the boxes : ") + result.GetError().c_str(); return nullptr; }
            return result.Get();
        }

        // A terrain tile : sampleCount * sampleCount heights on a regular grid centred on the collider's origin. Jolt quantises them per block (8 bits relative to
        // the block's own min / max : flat ground is exact, a steep block is off by at most 1/255 of its own relief), and a ray or a contact walks
        // the blocks' bounds instead of testing triangles : about 2 bytes a sample against ~30 for the same ground as a mesh.
        JPH::RefConst<JPH::Shape> BuildHeightfield(const ShardColliderDesc& desc, std::string& why)
        {
            if (desc.structSize < offsetof(ShardColliderDesc, sampleSpacing) + sizeof(float)) { why = "a height field needs a descriptor that has the 1.2 fields"; return nullptr; }
            const uint32_t n = desc.sampleCount;
            if (n < 2 * kHeightfieldBlockSize || n > kMaxHeightfieldSamples) { why = "a height field has " + std::to_string(2 * kHeightfieldBlockSize) + " to " + std::to_string(kMaxHeightfieldSamples) + " samples a side, not " + std::to_string(n); return nullptr; }
            if (!desc.heights) { why = "a height field needs heights"; return nullptr; }
            if (!(desc.sampleSpacing > 0.0f) || !std::isfinite(desc.sampleSpacing)) { why = "a height field needs a positive sample spacing"; return nullptr; }

            const size_t samples = size_t(n) * n;
            JPH::HeightFieldShapeSettings settings;
            settings.mSampleCount = n;
            settings.mBlockSize = kHeightfieldBlockSize;
            settings.mBitsPerSample = 8;
            settings.mScale = JPH::Vec3(desc.sampleSpacing, 1.0f, desc.sampleSpacing);
            const float half = -0.5f * desc.sampleSpacing * float(n - 1);
            settings.mOffset = JPH::Vec3(half, 0.0f, half);
            settings.mHeightSamples.resize(samples);
            for (size_t i = 0; i < samples; ++i)
                settings.mHeightSamples[i] = std::isfinite(desc.heights[i]) ? desc.heights[i] : JPH::HeightFieldShapeConstants::cNoCollisionValue;

            if (desc.cellMaterials) {
                const size_t cells = size_t(n - 1) * (n - 1);
                settings.mMaterialIndices.assign(desc.cellMaterials, desc.cellMaterials + cells);
                const uint8_t highest = *std::max_element(desc.cellMaterials, desc.cellMaterials + cells);
                // The shape only stores the index of each cell, but Jolt wants a material object behind every index it may meet.
                for (uint32_t m = 0; m <= highest; ++m) settings.mMaterials.push_back(new JPH::PhysicsMaterialSimple());
            }
            const JPH::ShapeSettings::ShapeResult result = settings.Create();
            if (result.HasError()) { why = std::string("Jolt refused the height field : ") + result.GetError().c_str(); return nullptr; }
            return result.Get();
        }

        JPH::RefConst<JPH::Shape> BuildShape(const ShardColliderDesc& desc, std::string& why)
        {
            switch (desc.kind) {
                case SHARD_COLLIDER_MESH:        return BuildMesh(desc, why);
                case SHARD_COLLIDER_BOXES:       return BuildBoxes(desc, why);
                case SHARD_COLLIDER_HEIGHTFIELD: return BuildHeightfield(desc, why);
                default: why = "unknown collider kind " + std::to_string(desc.kind); return nullptr;
            }
        }

        ShardResult ColliderDescriptor(PluginContext& ctx, const ShardColliderDesc* desc, JPH::RefConst<JPH::Shape>& shape)
        {
            if (!desc || desc->structSize < offsetof(ShardColliderDesc, rotation) + sizeof(float) * 4) return SHARD_E_INVALID_ARG;
            if (!Finite(desc->position) || !FiniteQ(desc->rotation)) return SHARD_E_INVALID_ARG;
            std::string why;
            shape = BuildShape(*desc, why);
            if (!shape) { ctx.Error("collider : " + why); return SHARD_E_INVALID_ARG; }
            return SHARD_OK;
        }

        void HookRelease(PluginContext& ctx, PluginOwner owner)
        {
            {
                std::lock_guard<std::mutex> lock(gReleaseMutex);
                if (gReleaseHooked[owner]) return;
                gReleaseHooked[owner] = true;
            }
            ctx.OnRelease("physics-colliders", [owner] {
                for (auto& c : gColliders.RemoveOwner(owner)) {
                    std::lock_guard<std::mutex> lock(gColliderMutex);
                    c->destroyed = true;
                    gToApply.push_back(c);
                }
                {
                    std::lock_guard<std::mutex> lock(gReleaseMutex);
                    gReleaseHooked.erase(owner);
                }
                PhysicsBeginFrame();       // the bodies leave now, not next frame: the plugin may be about to go
            });
        }

        ShardResult SHARD_CALL ColliderCreate(ShardPluginCtx handle, const ShardColliderDesc* desc, ShardCollider* out)
        {
            try {
                if (!out) return SHARD_E_INVALID_ARG;
                *out = 0;
                PluginContext* ctx = FindContext(handle);
                if (!ctx) return SHARD_E_STALE_HANDLE;
                if (!Manager()) return SHARD_E_UNSUPPORTED;
                JPH::RefConst<JPH::Shape> shape;
                const ShardResult r = ColliderDescriptor(*ctx, desc, shape);
                if (r != SHARD_OK) return r;

                auto collider = std::make_shared<Collider>();
                collider->plugin = PluginOwner(handle);
                collider->kind = desc->kind;
                collider->shape = shape;
                collider->sampleCount = desc->kind == SHARD_COLLIDER_HEIGHTFIELD ? desc->sampleCount : 0;
                collider->owner = desc->owner;
                collider->userData = desc->userData;
                collider->friction = std::isfinite(desc->friction) ? std::max(desc->friction, 0.0f) : 0.5f;
                collider->restitution = std::isfinite(desc->restitution) ? std::clamp(desc->restitution, 0.0f, 1.0f) : 0.0f;
                collider->position = JPH::RVec3(desc->position[0], desc->position[1], desc->position[2]);
                const glm::quat q = glm::normalize(glm::quat(desc->rotation[3], desc->rotation[0], desc->rotation[1], desc->rotation[2]));
                collider->rotation = JPH::Quat(q.x, q.y, q.z, q.w);
                collider->handle = gColliders.Add(PluginOwner(handle), collider);
                HookRelease(*ctx, PluginOwner(handle));
                {
                    std::lock_guard<std::mutex> lock(gColliderMutex);
                    gToApply.push_back(collider);
                }
                *out = collider->handle;
                return SHARD_OK;
            } catch (...) { return SHARD_E_INTERNAL; }
        }

        ShardResult SHARD_CALL ColliderSetPose(ShardPluginCtx handle, ShardCollider collider, const double position[3], const float rotation[4])
        {
            try {
                if (!position || !rotation || !Finite(position) || !FiniteQ(rotation)) return SHARD_E_INVALID_ARG;
                if (!OnScriptThread()) return SHARD_E_WRONG_THREAD;
                std::shared_ptr<Collider> c = gColliders.Get(PluginOwner(handle), collider);
                if (!c) return SHARD_E_STALE_HANDLE;
                const glm::quat q = glm::normalize(glm::quat(rotation[3], rotation[0], rotation[1], rotation[2]));
                std::lock_guard<std::mutex> lock(gColliderMutex);
                c->position = JPH::RVec3(position[0], position[1], position[2]);
                c->rotation = JPH::Quat(q.x, q.y, q.z, q.w);
                if (!c->poseDirty) { c->poseDirty = true; gToApply.push_back(c); }
                return SHARD_OK;
            } catch (...) { return SHARD_E_INTERNAL; }
        }

        ShardResult SHARD_CALL ColliderUpdate(ShardPluginCtx handle, ShardCollider collider, const ShardColliderDesc* desc)
        {
            try {
                PluginContext* ctx = FindContext(handle);
                if (!ctx) return SHARD_E_STALE_HANDLE;
                std::shared_ptr<Collider> c = gColliders.Get(PluginOwner(handle), collider);
                if (!c) return SHARD_E_STALE_HANDLE;
                JPH::RefConst<JPH::Shape> shape;
                const ShardResult r = ColliderDescriptor(*ctx, desc, shape);
                if (r != SHARD_OK) return r;
                std::lock_guard<std::mutex> lock(gColliderMutex);
                c->shape = shape;
                c->kind = desc->kind;
                c->sampleCount = desc->kind == SHARD_COLLIDER_HEIGHTFIELD ? desc->sampleCount : 0;
                if (!c->shapeDirty) { c->shapeDirty = true; gToApply.push_back(c); }
                return SHARD_OK;
            } catch (...) { return SHARD_E_INTERNAL; }
        }

        ShardResult SHARD_CALL ColliderDestroy(ShardPluginCtx handle, ShardCollider collider)
        {
            try {
                std::shared_ptr<Collider> c;
                if (!gColliders.Remove(PluginOwner(handle), collider, &c)) return SHARD_E_STALE_HANDLE;
                std::lock_guard<std::mutex> lock(gColliderMutex);
                c->destroyed = true;
                gToApply.push_back(c);
                return SHARD_OK;
            } catch (...) { return SHARD_E_INTERNAL; }
        }

        struct QueryFilter {
            uint32_t layers = SHARD_LAYER_ALL;
            uint32_t flags = 0;
            JPH::BodyID ignored;
            ShardActor ignoredActor = 0;
            bool hasTag = false;
            Core::Tag tag;
            bool useRow = false;
            bool asActor = false;
            ShardStr asProfile{};
            ShardActor asActorHandle = 0;
            Collision::Response minimum = Collision::Response::Block;
        };

        bool ReadFilter(const ShardQueryFilter* filter, QueryFilter& out)
        {
            if (!filter) return true;
            if (filter->structSize < offsetof(ShardQueryFilter, tag)) return false;
            out.layers = filter->layers ? filter->layers : SHARD_LAYER_ALL;
            out.flags = filter->flags;
            if (filter->ignore) {
                std::shared_ptr<Objects::Actor> actor = ActorOf(filter->ignore);
                if (!actor) return false;
                out.ignoredActor = filter->ignore;
                for (const auto& body : actor->GetComponents<PhysicsBody>())
                    if (!body->GetBodyID().IsInvalid()) { out.ignored = body->GetBodyID(); break; }
            }
            if (filter->structSize >= offsetof(ShardQueryFilter, tag) + sizeof(ShardStr) && filter->tag.size) {
                out.tag = Core::Tag::Request(ToString(filter->tag));
                out.hasTag = true;
            }
            if (filter->structSize >= offsetof(ShardQueryFilter, hit) + sizeof(uint32_t)) {
                if (filter->hit > SHARD_HIT_OVERLAP) return false;
                out.minimum = filter->hit == SHARD_HIT_OVERLAP ? Collision::Response::Overlap : Collision::Response::Block;
                out.asProfile = filter->as_profile;
                out.asActorHandle = filter->as_actor;
                out.useRow = filter->as_actor != 0 || filter->as_profile.size != 0;
            }
            return true;
        }

        class PluginBodyFilter final : public JPH::BodyFilter {
        public:
            PluginBodyFilter(const QueryFilter& f, Physics::PhysicsManager& m) : mFilter(f), mManager(m) {}
            bool ShouldCollide(const JPH::BodyID& id) const override
            {
                if (id == mFilter.ignored && !id.IsInvalid()) return false;
                PhysicsBody* component = mManager.ComponentOf(id);
                if (!component) {
                    RagdollPartInfo part;
                    if (!FindRagdollPart(id.GetIndexAndSequenceNumber(), part)) return !(mFilter.flags & SHARD_QUERY_NO_COLLIDERS) && !mFilter.hasTag;
                    if ((mFilter.flags & SHARD_QUERY_COLLIDERS_ONLY) || (part.owner && part.owner == mFilter.ignoredActor)) return false;
                    if (!mFilter.hasTag) return true;
                    const std::shared_ptr<Objects::Actor> owner = part.owner ? ActorOf(part.owner) : nullptr;
                    return mFilter.tag.IsValid() && owner && owner->GetTags().HasTag(mFilter.tag);
                }
                if (mFilter.flags & SHARD_QUERY_COLLIDERS_ONLY) return false;
                if (mFilter.hasTag) return mFilter.tag.IsValid() && component->parent && component->parent->GetTags().HasTag(mFilter.tag);
                return true;
            }
        private:
            const QueryFilter& mFilter;
            Physics::PhysicsManager& mManager;
        };

        void LayerMasks(uint32_t layers, Physics::ObjectLayerMask& objectMask, Physics::BroadPhaseLayerMask& broadMask)
        {
            objectMask = 0;
            broadMask = 0;
            if (layers & SHARD_LAYER_STATIC) { objectMask |= Physics::ObjectLayer_NonMoving; broadMask |= Physics::BroadPhase_NonMoving; }
            if (layers & SHARD_LAYER_MOVING) { objectMask |= Physics::ObjectLayer_Moving; broadMask |= Physics::BroadPhase_Moving; }
        }

        ShardRayHit Describe(Physics::PhysicsManager& manager, JPH::BodyID id, JPH::SubShapeID subShape)
        {
            ShardRayHit hit{};
            hit.structSize = sizeof(ShardRayHit);
            if (PhysicsBody* component = manager.ComponentOf(id)) {
                if (component->parent) hit.actor = ActorHandle(component->parent);
                return hit;
            }
            RagdollPartInfo part;
            if (FindRagdollPart(id.GetIndexAndSequenceNumber(), part)) {
                hit.collider = part.ragdoll;
                hit.userData = part.userData;
                hit.box = part.part;
                hit.actor = part.owner && ActorOf(part.owner) ? part.owner : 0;
                return hit;
            }
            JPH::BodyLockRead lock(manager.GetPhysicsSystem().GetBodyLockInterface(), id);
            if (!lock.Succeeded()) return hit;
            const JPH::Body& body = lock.GetBody();
            hit.collider = body.GetUserData();
            std::shared_ptr<Collider> c = gColliders.GetAny(hit.collider);
            if (!c) { hit.collider = 0; return hit; }
            hit.userData = c->userData;
            hit.actor = c->owner && ActorOf(c->owner) ? c->owner : 0;
            const JPH::Shape* shape = body.GetShape();
            if (shape->GetSubType() == JPH::EShapeSubType::Mesh) {
                JPH::SubShapeID remainder;
                hit.triangle = static_cast<const JPH::MeshShape*>(shape)->GetTriangleUserData(subShape);
            } else if (shape->GetSubType() == JPH::EShapeSubType::HeightField && c->sampleCount > 1) {
                // The cell the hit is in, and the material index the plugin gave it
                uint x = 0, y = 0, triangle = 0;
                const auto* field = static_cast<const JPH::HeightFieldShape*>(shape);
                field->GetSubShapeCoordinates(subShape, x, y, triangle);
                hit.triangle = y * (c->sampleCount - 1) + x;
                uint8_t material = 0;
                if (!field->GetMaterialList().empty()) field->GetMaterials(x, y, 1, 1, &material, 1);
                hit.box = material;
            } else if (shape->GetType() == JPH::EShapeType::Compound) {
                JPH::SubShapeID remainder;
                hit.box = static_cast<const JPH::CompoundShape*>(shape)->GetSubShapeIndexFromID(subShape, remainder);
            }
            return hit;
        }

        struct Prepared {
            Prepared() = default;
            Prepared(const Prepared&) = delete;
            Prepared& operator=(const Prepared&) = delete;
            ~Prepared()
            {
                if (manager && ownsClass) manager->Collision().Classes().Release(asClass);
            }

            Physics::PhysicsManager* manager = nullptr;
            QueryFilter filter;
            Physics::ObjectLayerMask objectMask = 0;
            Physics::BroadPhaseLayerMask broadMask = 0;
            Collision::ClassId asClass = Collision::kInvalidClass;
            bool ownsClass = false;
        };

        class QueryObjectFilter final : public JPH::ObjectLayerFilter {
        public:
            explicit QueryObjectFilter(const Prepared& p)
                : mMask(p.manager->Collision().Classes(), p.objectMask),
                  mRow(p.manager->Collision().Classes(), p.asClass == Collision::kInvalidClass ? 0 : p.asClass, p.filter.minimum),
                  mUseRow(p.filter.useRow) {}
            bool ShouldCollide(JPH::ObjectLayer layer) const override
            {
                return mMask.ShouldCollide(layer) && (!mUseRow || mRow.ShouldCollide(layer));
            }
        private:
            Physics::CollisionSystem::MaskFilter mMask;
            Physics::CollisionSystem::RowFilter mRow;
            bool mUseRow;
        };

        ShardResult ResolveAs(Prepared& p)
        {
            if (!p.filter.useRow) return SHARD_OK;
            Physics::CollisionSystem& collision = p.manager->Collision();
            if (p.filter.asActorHandle) {
                std::shared_ptr<Objects::Actor> actor = ActorOf(p.filter.asActorHandle);
                if (!actor) return SHARD_E_STALE_HANDLE;
                for (const auto& body : actor->GetComponents<PhysicsBody>()) {
                    if (body->GetBodyID().IsInvalid()) continue;
                    p.asClass = collision.ClassOf(body->GetBodyID());
                    break;
                }
                if (p.asClass == Collision::kInvalidClass) return SHARD_E_NOT_FOUND;
                return SHARD_OK;
            }
            Collision::ResolvedProfile resolved;
            if (!Collision::ProfileRegistry::Get().Resolve(ToString(p.filter.asProfile), resolved)) return SHARD_E_NOT_FOUND;
            p.asClass = collision.Classes().Acquire(resolved, true);
            if (p.asClass == Collision::kInvalidClass) return SHARD_E_OUT_OF_MEMORY;
            p.ownsClass = true;
            return SHARD_OK;
        }

        ShardResult Prepare(const ShardQueryFilter* filter, Prepared& p)
        {
            if (!OnScriptThread()) return SHARD_E_WRONG_THREAD;
            p.manager = Manager();
            if (!p.manager) return SHARD_E_UNSUPPORTED;
            if (!ReadFilter(filter, p.filter)) return SHARD_E_INVALID_ARG;
            LayerMasks(p.filter.layers, p.objectMask, p.broadMask);
            return ResolveAs(p);
        }

        // ---- Results : every query finds Hits in double precision and writes them as the caller asked ----

        struct Hit {
            ShardRayHit info{};                     // everything but the point
            JPH::RVec3 point = JPH::RVec3::sZero();
        };

        // The smallest structSize a result can have : the fields of the version that introduced it
        template <typename Out> constexpr size_t kSmallestHit = 0;
        template <> constexpr size_t kSmallestHit<ShardRayHit> = offsetof(ShardRayHit, distance) + sizeof(float);
        template <> constexpr size_t kSmallestHit<ShardWorldHit> = offsetof(ShardWorldHit, box) + sizeof(uint32_t);

        // Fills what fits in out->structSize
        template <typename Out>
        void Copy(const Out& value, Out* out)
        {
            const uint32_t asked = out->structSize;
            std::memcpy(out, &value, std::min<size_t>(asked, sizeof(Out)));
            out->structSize = asked;
        }

        void Write(const Hit& hit, ShardRayHit* out)
        {
            ShardRayHit value = hit.info;
            value.point[0] = float(hit.point.GetX()); value.point[1] = float(hit.point.GetY()); value.point[2] = float(hit.point.GetZ());
            Copy(value, out);
        }

        void Write(const Hit& hit, ShardWorldHit* out)
        {
            ShardWorldHit value{};
            value.structSize = sizeof(ShardWorldHit);
            value.actor = hit.info.actor;
            value.point[0] = double(hit.point.GetX()); value.point[1] = double(hit.point.GetY()); value.point[2] = double(hit.point.GetZ());
            std::copy_n(hit.info.normal, 3, value.normal);
            value.distance = hit.info.distance;
            value.collider = hit.info.collider;
            value.userData = hit.info.userData;
            value.triangle = hit.info.triangle;
            value.box = hit.info.box;
            Copy(value, out);
        }

        // Bytes between two elements of a caller's array. ShardRayHit has always been laid out with the host's size ; ShardWorldHit is as large as the caller says.
        size_t StrideOf(const ShardRayHit*) { return sizeof(ShardRayHit); }
        size_t StrideOf(const ShardWorldHit* first) { return first->structSize; }

        template <typename Out>
        Out* Element(Out* array, uint32_t index, size_t stride)
        {
            return reinterpret_cast<Out*>(reinterpret_cast<std::byte*>(array) + size_t(index) * stride);
        }

        template <typename Out>
        bool ValidOne(const Out* out) { return out && out->structSize >= kSmallestHit<Out>; }

        template <typename Out>
        bool ValidArray(Out* out, uint32_t capacity, const uint32_t* count)
        {
            if (!count || (capacity && !out)) return false;
            if (!capacity) return true;
            const size_t stride = StrideOf(out);
            if (stride < kSmallestHit<Out> || stride % alignof(Out) != 0) return false;
            for (uint32_t i = 0; i < capacity; ++i) if (!ValidOne(Element(out, i, stride))) return false;
            return true;
        }

        template <typename Out>
        void WriteAll(const std::vector<Hit>& hits, Out* out, uint32_t capacity, uint32_t* count)
        {
            *count = uint32_t(hits.size());
            if (!capacity || hits.empty()) return;
            const size_t stride = StrideOf(out);
            for (uint32_t i = 0; i < capacity && i < hits.size(); ++i) Write(hits[i], Element(out, i, stride));
        }

        // ---- Inputs ----

        template <typename Scalar>
        JPH::RVec3 PositionOf(const Scalar v[3]) { return JPH::RVec3(double(v[0]), double(v[1]), double(v[2])); }

        // The unit direction of a ray or a sweep and how far it goes. False : not finite, a null direction or no length.
        bool MoveOf(const float direction[3], float maxDistance, JPH::Vec3& unit)
        {
            if (!Finite(direction) || !(maxDistance > 0.0f) || !std::isfinite(maxDistance)) return false;
            const glm::vec3 d = Vec(direction);
            if (glm::dot(d, d) < 1e-12f) return false;
            const glm::vec3 n = glm::normalize(d);
            unit = JPH::Vec3(n.x, n.y, n.z);
            return true;
        }

        // ---- Ray casts ----

        Hit RayHitOf(Physics::PhysicsManager& manager, const JPH::RRayCast& ray, const JPH::RayCastResult& r, float maxDistance)
        {
            Hit hit;
            hit.info = Describe(manager, r.mBodyID, r.mSubShapeID2);
            hit.point = ray.GetPointOnRay(r.mFraction);
            hit.info.distance = r.mFraction * maxDistance;
            JPH::BodyLockRead lock(manager.GetPhysicsSystem().GetBodyLockInterface(), r.mBodyID);
            if (lock.Succeeded()) {
                const JPH::Vec3 normal = lock.GetBody().GetWorldSpaceSurfaceNormal(r.mSubShapeID2, hit.point);
                hit.info.normal[0] = normal.GetX(); hit.info.normal[1] = normal.GetY(); hit.info.normal[2] = normal.GetZ();
            }
            return hit;
        }

        bool Named(const Hit& hit) { return hit.info.actor || hit.info.collider; }   // a body nobody can be told about is not a hit

        template <typename Scalar, typename Out>
        ShardResult SHARD_CALL RaycastClosest(const Scalar origin[3], const float direction[3], float maxDistance, const ShardQueryFilter* filter, Out* out)
        {
            try {
                JPH::Vec3 unit;
                if (!Finite(origin) || !MoveOf(direction, maxDistance, unit) || !ValidOne(out)) return SHARD_E_INVALID_ARG;
                Prepared p;
                const ShardResult prepared = Prepare(filter, p);
                if (prepared != SHARD_OK) return prepared;
                if (!p.objectMask) return SHARD_E_NOT_FOUND;

                const JPH::RRayCast ray(PositionOf(origin), unit * maxDistance);
                Physics::RaycastBroadPhaseFilter broad(p.broadMask);
                QueryObjectFilter object(p);
                PluginBodyFilter bodies(p.filter, *p.manager);
                JPH::RayCastResult result;
                if (!p.manager->GetPhysicsSystem().GetNarrowPhaseQuery().CastRay(ray, result, broad, object, bodies)) return SHARD_E_NOT_FOUND;

                const Hit hit = RayHitOf(*p.manager, ray, result, maxDistance);
                if (!Named(hit)) return SHARD_E_NOT_FOUND;
                Write(hit, out);
                return SHARD_OK;
            } catch (...) { return SHARD_E_INTERNAL; }
        }

        // The 1.0 ray cast : layers and an actor to ignore in place of a filter
        ShardResult SHARD_CALL Raycast(const float origin[3], const float direction[3], float maxDistance, uint32_t layers, ShardActor ignore, ShardRayHit* out)
        {
            ShardQueryFilter filter{};
            filter.structSize = sizeof(ShardQueryFilter);
            filter.layers = layers;
            filter.ignore = ignore;
            return RaycastClosest<float, ShardRayHit>(origin, direction, maxDistance, &filter, out);
        }

        template <typename Scalar, typename Out>
        ShardResult SHARD_CALL RaycastAll(const Scalar origin[3], const float direction[3], float maxDistance, const ShardQueryFilter* filter,
                                          Out* out, uint32_t capacity, uint32_t* count)
        {
            try {
                JPH::Vec3 unit;
                if (!Finite(origin) || !MoveOf(direction, maxDistance, unit) || !ValidArray(out, capacity, count)) return SHARD_E_INVALID_ARG;
                *count = 0;
                Prepared p;
                const ShardResult prepared = Prepare(filter, p);
                if (prepared != SHARD_OK) return prepared;
                if (!p.objectMask) return SHARD_OK;

                const JPH::RRayCast ray(PositionOf(origin), unit * maxDistance);
                Physics::RaycastBroadPhaseFilter broad(p.broadMask);
                QueryObjectFilter object(p);
                PluginBodyFilter bodies(p.filter, *p.manager);
                JPH::AllHitCollisionCollector<JPH::CastRayCollector> collector;
                p.manager->GetPhysicsSystem().GetNarrowPhaseQuery().CastRay(ray, JPH::RayCastSettings(), collector, broad, object, bodies);
                collector.Sort();

                std::vector<Hit> hits;
                for (const JPH::RayCastResult& result : collector.mHits) {
                    const Hit hit = RayHitOf(*p.manager, ray, result, maxDistance);
                    if (Named(hit)) hits.push_back(hit);
                }
                WriteAll(hits, out, capacity, count);
                return SHARD_OK;
            } catch (...) { return SHARD_E_INTERNAL; }
        }

        // ---- Overlaps ----

        template <typename Out>
        ShardResult OverlapShape(const JPH::Shape* shape, JPH::RMat44Arg transform, const ShardQueryFilter* filter, Out* out, uint32_t capacity, uint32_t* count)
        {
            if (!ValidArray(out, capacity, count)) return SHARD_E_INVALID_ARG;
            *count = 0;
            Prepared p;
            const ShardResult prepared = Prepare(filter, p);
            if (prepared != SHARD_OK) return prepared;
            if (!p.objectMask) return SHARD_OK;

            Physics::RaycastBroadPhaseFilter broad(p.broadMask);
            QueryObjectFilter object(p);
            PluginBodyFilter bodies(p.filter, *p.manager);
            JPH::CollideShapeSettings settings;
            const JPH::RVec3 base = transform.GetTranslation();   // contacts come back relative to the shape : float precision where it is needed
            JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
            p.manager->GetPhysicsSystem().GetNarrowPhaseQuery().CollideShape(shape, JPH::Vec3::sReplicate(1.0f), transform, settings, base, collector, broad, object, bodies);

            // One entry per body with its deepest contact, ordered by body so the same world gives the same list
            std::unordered_map<uint32_t, JPH::CollideShapeResult> deepest;
            for (const JPH::CollideShapeResult& r : collector.mHits) {
                auto it = deepest.find(r.mBodyID2.GetIndexAndSequenceNumber());
                if (it == deepest.end() || r.mPenetrationDepth > it->second.mPenetrationDepth) deepest[r.mBodyID2.GetIndexAndSequenceNumber()] = r;
            }
            std::vector<JPH::CollideShapeResult> ordered;
            for (auto& [key, r] : deepest) ordered.push_back(r);
            std::sort(ordered.begin(), ordered.end(), [](const JPH::CollideShapeResult& a, const JPH::CollideShapeResult& b) {
                return a.mBodyID2.GetIndexAndSequenceNumber() < b.mBodyID2.GetIndexAndSequenceNumber();
            });

            std::vector<Hit> hits;
            for (const JPH::CollideShapeResult& r : ordered) {
                Hit hit;
                hit.info = Describe(*p.manager, r.mBodyID2, r.mSubShapeID2);
                if (!Named(hit)) continue;
                hit.point = base + r.mContactPointOn2;
                const JPH::Vec3 axis = -r.mPenetrationAxis.NormalizedOr(JPH::Vec3::sAxisY());
                hit.info.normal[0] = axis.GetX(); hit.info.normal[1] = axis.GetY(); hit.info.normal[2] = axis.GetZ();
                hit.info.distance = r.mPenetrationDepth;
                hits.push_back(hit);
            }
            WriteAll(hits, out, capacity, count);
            return SHARD_OK;
        }

        JPH::Quat RotationOf(const float q[4])
        {
            if (!q) return JPH::Quat::sIdentity();
            const glm::quat n = glm::normalize(glm::quat(q[3], q[0], q[1], q[2]));
            return JPH::Quat(n.x, n.y, n.z, n.w);
        }

        template <typename Scalar, typename Out>
        ShardResult SHARD_CALL OverlapSphere(const Scalar center[3], float radius, const ShardQueryFilter* filter, Out* out, uint32_t capacity, uint32_t* count)
        {
            try {
                if (!Finite(center) || !(radius > 0.0f) || !std::isfinite(radius)) return SHARD_E_INVALID_ARG;
                JPH::RefConst<JPH::Shape> shape = new JPH::SphereShape(radius);
                return OverlapShape(shape, JPH::RMat44::sTranslation(PositionOf(center)), filter, out, capacity, count);
            } catch (...) { return SHARD_E_INTERNAL; }
        }

        JPH::RefConst<JPH::Shape> BoxOf(const float half[3])
        {
            const JPH::Vec3 h(std::max(half[0], 0.001f), std::max(half[1], 0.001f), std::max(half[2], 0.001f));
            return new JPH::BoxShape(h, std::min(0.05f, std::min(h.GetX(), std::min(h.GetY(), h.GetZ()))));
        }

        template <typename Scalar, typename Out>
        ShardResult SHARD_CALL OverlapBox(const Scalar center[3], const float half[3], const float rotation[4], const ShardQueryFilter* filter, Out* out, uint32_t capacity, uint32_t* count)
        {
            try {
                if (!Finite(center) || !Finite(half) || (rotation && !FiniteQ(rotation))) return SHARD_E_INVALID_ARG;
                JPH::RefConst<JPH::Shape> shape = BoxOf(half);
                return OverlapShape(shape, JPH::RMat44::sRotationTranslation(RotationOf(rotation), PositionOf(center)), filter, out, capacity, count);
            } catch (...) { return SHARD_E_INTERNAL; }
        }

        // Jolt's capsule stands along Y around its centre
        template <typename Scalar>
        bool CapsuleOf(const Scalar from[3], const Scalar to[3], float radius, JPH::RefConst<JPH::Shape>& shape, JPH::RMat44& transform)
        {
            if (!Finite(from) || !Finite(to) || !(radius > 0.0f) || !std::isfinite(radius)) return false;
            const JPH::RVec3 a = PositionOf(from);
            const JPH::Vec3 axis = JPH::Vec3(PositionOf(to) - a);      // the difference of two close doubles : exact enough in float
            const float length = axis.Length();
            shape = new JPH::CapsuleShape(std::max(length * 0.5f, 0.001f), radius);
            JPH::Quat rotation = JPH::Quat::sIdentity();
            if (length > 1e-6f) {
                const JPH::Vec3 up = JPH::Vec3::sAxisY(), direction = axis / length;
                const float d = up.Dot(direction);
                if (d < -0.9999f) rotation = JPH::Quat::sRotation(JPH::Vec3::sAxisX(), JPH_PI);
                else if (d < 0.9999f) rotation = JPH::Quat::sRotation(up.Cross(direction).Normalized(), std::acos(std::clamp(d, -1.0f, 1.0f)));
            }
            transform = JPH::RMat44::sRotationTranslation(rotation, a + axis * 0.5f);
            return true;
        }

        template <typename Scalar, typename Out>
        ShardResult SHARD_CALL OverlapCapsule(const Scalar from[3], const Scalar to[3], float radius, const ShardQueryFilter* filter, Out* out, uint32_t capacity, uint32_t* count)
        {
            try {
                JPH::RefConst<JPH::Shape> shape;
                JPH::RMat44 transform;
                if (!CapsuleOf(from, to, radius, shape, transform)) return SHARD_E_INVALID_ARG;
                return OverlapShape(shape, transform, filter, out, capacity, count);
            } catch (...) { return SHARD_E_INTERNAL; }
        }

        // ---- Sweeps ----

        template <typename Out>
        ShardResult SweepShape(const JPH::Shape* shape, JPH::RMat44Arg start, const float direction[3], float maxDistance, const ShardQueryFilter* filter, Out* out)
        {
            JPH::Vec3 unit;
            if (!ValidOne(out) || !MoveOf(direction, maxDistance, unit)) return SHARD_E_INVALID_ARG;
            Prepared p;
            const ShardResult prepared = Prepare(filter, p);
            if (prepared != SHARD_OK) return prepared;
            if (!p.objectMask) return SHARD_E_NOT_FOUND;

            const JPH::RShapeCast cast(shape, JPH::Vec3::sReplicate(1.0f), start, unit * maxDistance);
            Physics::RaycastBroadPhaseFilter broad(p.broadMask);
            QueryObjectFilter object(p);
            PluginBodyFilter bodies(p.filter, *p.manager);
            const JPH::RVec3 base = start.GetTranslation();
            JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
            p.manager->GetPhysicsSystem().GetNarrowPhaseQuery().CastShape(cast, JPH::ShapeCastSettings(), base, collector, broad, object, bodies);
            if (!collector.HadHit()) return SHARD_E_NOT_FOUND;

            const JPH::ShapeCastResult& r = collector.mHit;
            Hit hit;
            hit.info = Describe(*p.manager, r.mBodyID2, r.mSubShapeID2);
            if (!Named(hit)) return SHARD_E_NOT_FOUND;
            hit.point = base + r.mContactPointOn2;
            const JPH::Vec3 normal = -r.mPenetrationAxis.NormalizedOr(JPH::Vec3::sAxisY());
            hit.info.normal[0] = normal.GetX(); hit.info.normal[1] = normal.GetY(); hit.info.normal[2] = normal.GetZ();
            hit.info.distance = r.mFraction * maxDistance;
            Write(hit, out);
            return SHARD_OK;
        }

        template <typename Scalar, typename Out>
        ShardResult SHARD_CALL SweepSphere(const Scalar origin[3], float radius, const float direction[3], float maxDistance, const ShardQueryFilter* filter, Out* out)
        {
            try {
                if (!Finite(origin) || !(radius > 0.0f) || !std::isfinite(radius)) return SHARD_E_INVALID_ARG;
                JPH::RefConst<JPH::Shape> shape = new JPH::SphereShape(radius);
                return SweepShape(shape, JPH::RMat44::sTranslation(PositionOf(origin)), direction, maxDistance, filter, out);
            } catch (...) { return SHARD_E_INTERNAL; }
        }

        template <typename Scalar, typename Out>
        ShardResult SHARD_CALL SweepBox(const Scalar origin[3], const float half[3], const float rotation[4], const float direction[3], float maxDistance, const ShardQueryFilter* filter, Out* out)
        {
            try {
                if (!Finite(origin) || !Finite(half) || (rotation && !FiniteQ(rotation))) return SHARD_E_INVALID_ARG;
                JPH::RefConst<JPH::Shape> shape = BoxOf(half);
                return SweepShape(shape, JPH::RMat44::sRotationTranslation(RotationOf(rotation), PositionOf(origin)), direction, maxDistance, filter, out);
            } catch (...) { return SHARD_E_INTERNAL; }
        }
    }

    // Main thread, between simulation steps: the physics world rejects changes while it steps.
    void PhysicsBeginFrame()
    {
        std::vector<std::shared_ptr<Collider>> work;
        {
            std::lock_guard<std::mutex> lock(gColliderMutex);
            work.swap(gToApply);
        }
        if (work.empty()) return;
        Physics::PhysicsManager* physics = Manager();
        if (!physics || !physics->IsInitialized()) return;
        JPH::BodyInterface& bodies = physics->GetBodyInterface();
        for (const std::shared_ptr<Collider>& c : work) {
            std::lock_guard<std::mutex> lock(gColliderMutex);
            if (c->destroyed) {
                if (!c->body.IsInvalid()) {
                    physics->RemoveBody(c->body);
                    c->body = JPH::BodyID();
                }
                c->shape = nullptr;
                continue;
            }
            if (c->body.IsInvalid()) {
                if (!c->shape) continue;
                JPH::BodyCreationSettings settings(c->shape, c->position, c->rotation, JPH::EMotionType::Static, JPH::ObjectLayer(0));
                settings.mFriction = c->friction;
                settings.mRestitution = c->restitution;
                settings.mUserData = c->handle;
                Physics::ColliderState state;
                std::string error;
                if (!physics->Collision().MakeState(c->profile, false, nullptr, state, &error)) {
                    c->shape = nullptr;
                    continue;
                }
                physics->Collision().Configure(state, settings, JPH::EMotionType::Static);
                c->body = physics->CreateBody(settings, nullptr, std::move(state), JPH::EActivation::DontActivate);
                c->shape = nullptr;
                c->shapeDirty = c->poseDirty = false;
                continue;
            }
            if (c->shapeDirty && c->shape) {
                bodies.SetShape(c->body, c->shape, false, JPH::EActivation::DontActivate);
                c->shape = nullptr;
            }
            if (c->poseDirty) bodies.SetPositionAndRotation(c->body, c->position, c->rotation, JPH::EActivation::DontActivate);
            c->shapeDirty = c->poseDirty = false;
        }
    }

    namespace {
        ContactInfo Decode(const Objects::Components::PhysicsBody& other, const JPH::ContactManifold* manifold)
        {
            ContactInfo info;
            info.other = other.parent;
            if (!manifold) return info;
            info.hasManifold = true;
            info.normal[0] = manifold->mWorldSpaceNormal.GetX();
            info.normal[1] = manifold->mWorldSpaceNormal.GetY();
            info.normal[2] = manifold->mWorldSpaceNormal.GetZ();
            if (!manifold->mRelativeContactPointsOn1.empty()) {
                const JPH::RVec3 point = manifold->GetWorldSpaceContactPointOn1(0);
                info.hasPoint = true;
                info.point[0] = float(point.GetX());
                info.point[1] = float(point.GetY());
                info.point[2] = float(point.GetZ());
            }
            info.penetration = manifold->mPenetrationDepth;
            return info;
        }
    }

    ContactInfo DecodeContact(const Events::ContactAddedEvent& e) { return Decode(e.otherBody, &e.contactManifold); }
    ContactInfo DecodeContact(const Events::ContactPersistedEvent& e) { return Decode(e.otherBody, &e.contactManifold); }
    ContactInfo DecodeContact(const Events::ContactRemovedEvent& e) { return Decode(e.otherBody, nullptr); }

    const void* PhysicsApi()
    {
        static const ShardPhysicsApi api = {
            sizeof(ShardPhysicsApi),
            &GetVelocity, &SetVelocity, &GetAngularVelocity, &SetAngularVelocity,
            &AddForce, &AddForceAtPoint, &AddTorque, &AddImpulse, &AddImpulseAtPoint, &AddAngularImpulse,
            &GetGravity, &SetCustomGravity, &Raycast,
            &RaycastAll<float, ShardRayHit>, &OverlapSphere<float, ShardRayHit>, &OverlapBox<float, ShardRayHit>, &OverlapCapsule<float, ShardRayHit>,
            &SweepSphere<float, ShardRayHit>, &SweepBox<float, ShardRayHit>,
            &ColliderCreate, &ColliderSetPose, &ColliderUpdate, &ColliderDestroy,
            &RaycastClosest<double, ShardWorldHit>, &RaycastAll<double, ShardWorldHit>, &OverlapSphere<double, ShardWorldHit>, &OverlapBox<double, ShardWorldHit>,
            &OverlapCapsule<double, ShardWorldHit>, &SweepSphere<double, ShardWorldHit>, &SweepBox<double, ShardWorldHit> };
        return &api;
    }
}
