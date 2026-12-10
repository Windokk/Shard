// Shard C++ SDK : ragdolls (shard_ragdoll.h), made part by part or from the skeleton of a skinned model.
//
//   auto skin = Shard::Assets::ReadSkin(modelId);
//   Shard::RagdollRig rig(*skin, { { "Hips", "Spine", 0.15f, 12.f }, { "Spine", "Head", 0.16f, 20.f }, { "Head", "", 0.11f, 5.f } });
//   Shard::Ragdoll doll = rig.Spawn(actor.WorldPose());
//   // every frame
//   std::vector<float> bones = rig.BoneMatrices(doll.Poses(), actor.WorldPose());
//   object.SetBonePose(bones.data(), uint32_t(bones.size() / 16));
//
// A Ragdoll owns its handle (move only) : it goes when the object does.
#pragma once

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <shard/shard_ragdoll.h>
#include <shard/cpp/actor.hpp>
#include <shard/cpp/assets.hpp>
#include <shard/cpp/detail.hpp>
#include <shard/cpp/math.hpp>

namespace Shard {

    enum class RagdollShape : uint32_t { Capsule = SHARD_RAGDOLL_CAPSULE, Box = SHARD_RAGDOLL_BOX, Sphere = SHARD_RAGDOLL_SPHERE };

    /// A part and the joint that holds it to its parent (ShardRagdollPart), in the world
    struct RagdollPart {
        RagdollShape shape = RagdollShape::Capsule;
        int32_t parent = -1;
        float mass = 0.f;
        Vec3 size{ 0.2f, 0.1f, 0.f };       ///< capsule : half height, radius ; box : half extents ; sphere : radius
        Vec3 position;
        Quat rotation;
        Vec3 joint;
        Vec3 twistAxis{ 0.f, 1.f, 0.f };
        Vec3 planeAxis{ 1.f, 0.f, 0.f };
        float swingNormal = Radians(30.f);
        float swingPlane = Radians(30.f);
        float twistMin = Radians(-20.f);
        float twistMax = Radians(20.f);
        float frictionTorque = 0.f;
    };

    struct RagdollOptions {
        ShardActor owner = 0;
        uint64_t userData = 0;
        std::string profile;
        float friction = 0.5f;
        float restitution = 0.f;
        float linearDamping = 0.05f;
        float angularDamping = 0.05f;
        bool kinematic = false;
        bool selfCollision = true;
    };

    struct RagdollPose {
        Vec3 position;
        Quat rotation;
    };

    namespace detail {
        inline const ShardRagdollApi& RagdollApi() { return Require<ShardRagdollApi>(SHARD_IFACE_RAGDOLL); }

        inline std::vector<ShardRagdollPose> ToAbi(const std::vector<RagdollPose>& poses)
        {
            std::vector<ShardRagdollPose> out;
            out.reserve(poses.size());
            for (const RagdollPose& p : poses)
                out.push_back({ { p.position.x, p.position.y, p.position.z }, { p.rotation.x, p.rotation.y, p.rotation.z, p.rotation.w } });
            return out;
        }

        using Matrix = std::array<float, 16>;

        inline Matrix Compose(Vec3 t, Quat r, Vec3 s = { 1.f, 1.f, 1.f })
        {
            const Vec3 x = (r * Vec3{ 1.f, 0.f, 0.f }) * s.x, y = (r * Vec3{ 0.f, 1.f, 0.f }) * s.y, z = (r * Vec3{ 0.f, 0.f, 1.f }) * s.z;
            return { x.x, x.y, x.z, 0.f, y.x, y.y, y.z, 0.f, z.x, z.y, z.z, 0.f, t.x, t.y, t.z, 1.f };
        }
        inline Matrix Multiply(const Matrix& a, const Matrix& b)
        {
            Matrix out{};
            for (int column = 0; column < 4; ++column)
                for (int row = 0; row < 4; ++row)
                    for (int k = 0; k < 4; ++k) out[size_t(column * 4 + row)] += a[size_t(k * 4 + row)] * b[size_t(column * 4 + k)];
            return out;
        }
        inline Vec3 Column(const Matrix& m, int c) { return { m[size_t(c * 4)], m[size_t(c * 4 + 1)], m[size_t(c * 4 + 2)] }; }
        inline Matrix InverseAffine(const Matrix& m)
        {
            const Vec3 a = Column(m, 0), b = Column(m, 1), c = Column(m, 2), t = Column(m, 3);
            const float det = Dot(a, Cross(b, c));
            const float k = std::fabs(det) > 1e-20f ? 1.f / det : 0.f;
            const Vec3 r0 = Cross(b, c) * k, r1 = Cross(c, a) * k, r2 = Cross(a, b) * k;
            return { r0.x, r1.x, r2.x, 0.f, r0.y, r1.y, r2.y, 0.f, r0.z, r1.z, r2.z, 0.f, -Dot(r0, t), -Dot(r1, t), -Dot(r2, t), 1.f };
        }
        inline Quat RotationBetween(Vec3 from, Vec3 to)
        {
            const float d = Dot(from, to);
            if (d < -0.9999f) return { 1.f, 0.f, 0.f, 0.f };
            const Vec3 c = Cross(from, to);
            return Normalize(Quat{ c.x, c.y, c.z, 1.f + d });
        }
        inline RagdollPose Decompose(const Matrix& m)
        {
            const Vec3 x = Normalize(Column(m, 0)), y = Normalize(Column(m, 1));
            const Vec3 z = Normalize(Cross(x, y));
            return { Column(m, 3), LookRotation(-z, Cross(z, x)) };
        }
    }

    /// A ragdoll of the plugin. The calls on an empty or dead one do nothing and say so.
    class Ragdoll {
    public:
        Ragdoll() = default;
        explicit Ragdoll(ShardRagdoll handle) : m_Handle(handle) {}
        Ragdoll(Ragdoll&& other) noexcept : m_Handle(std::exchange(other.m_Handle, 0)) {}
        Ragdoll& operator=(Ragdoll&& other) noexcept
        {
            if (this != &other) {
                Reset();
                m_Handle = std::exchange(other.m_Handle, 0);
            }
            return *this;
        }
        Ragdoll(const Ragdoll&) = delete;
        Ragdoll& operator=(const Ragdoll&) = delete;
        ~Ragdoll() { Reset(); }

        /// Empty when the host refused it (the log says why). thread : script
        static Ragdoll Create(const std::vector<RagdollPart>& parts, const RagdollOptions& options = {})
        {
            std::vector<ShardRagdollPart> abi;
            abi.reserve(parts.size());
            for (const RagdollPart& p : parts) {
                ShardRagdollPart a{};
                a.structSize = sizeof(ShardRagdollPart);
                a.shape = uint32_t(p.shape);
                a.parent = p.parent;
                a.mass = p.mass;
                const Vec3 vectors[] = { p.size, p.twistAxis, p.planeAxis };
                float* targets[] = { a.size, a.twistAxis, a.planeAxis };
                for (int i = 0; i < 3; ++i) { targets[i][0] = vectors[i].x; targets[i][1] = vectors[i].y; targets[i][2] = vectors[i].z; }
                a.rotation[0] = p.rotation.x; a.rotation[1] = p.rotation.y; a.rotation[2] = p.rotation.z; a.rotation[3] = p.rotation.w;
                a.position[0] = p.position.x; a.position[1] = p.position.y; a.position[2] = p.position.z;
                a.joint[0] = p.joint.x; a.joint[1] = p.joint.y; a.joint[2] = p.joint.z;
                a.swingNormal = p.swingNormal;
                a.swingPlane = p.swingPlane;
                a.twistMin = p.twistMin;
                a.twistMax = p.twistMax;
                a.frictionTorque = p.frictionTorque;
                abi.push_back(a);
            }
            ShardRagdollDesc desc{};
            desc.structSize = sizeof(ShardRagdollDesc);
            desc.flags = (options.kinematic ? SHARD_RAGDOLL_START_KINEMATIC : 0u) | (options.selfCollision ? 0u : SHARD_RAGDOLL_NO_SELF_COLLISION);
            desc.parts = abi.data();
            desc.partCount = uint32_t(abi.size());
            desc.owner = options.owner;
            desc.userData = options.userData;
            desc.profile = Str(options.profile);
            desc.friction = options.friction;
            desc.restitution = options.restitution;
            desc.linearDamping = options.linearDamping;
            desc.angularDamping = options.angularDamping;
            ShardRagdoll handle = 0;
            return detail::RagdollApi().create(detail::PluginHandle(), &desc, &handle) == SHARD_OK ? Ragdoll(handle) : Ragdoll();
        }

        ShardRagdoll Handle() const { return m_Handle; }
        explicit operator bool() const { return m_Handle != 0; }
        void Reset()
        {
            if (m_Handle && detail::Host()) {
                if (const ShardRagdollApi* api = detail::Interface<ShardRagdollApi>(SHARD_IFACE_RAGDOLL)) api->destroy(detail::PluginHandle(), m_Handle);
            }
            m_Handle = 0;
        }

        std::vector<RagdollPose> Poses() const
        {
            ShardRagdollPose abi[SHARD_RAGDOLL_MAX_PARTS];
            uint32_t count = 0;
            if (detail::RagdollApi().get_pose(detail::PluginHandle(), m_Handle, abi, SHARD_RAGDOLL_MAX_PARTS, &count) != SHARD_OK) return {};
            std::vector<RagdollPose> out(count);
            for (uint32_t i = 0; i < count; ++i) {
                out[i].position = { float(abi[i].position[0]), float(abi[i].position[1]), float(abi[i].position[2]) };
                out[i].rotation = { abi[i].rotation[0], abi[i].rotation[1], abi[i].rotation[2], abi[i].rotation[3] };
            }
            return out;
        }
        bool SetPoses(const std::vector<RagdollPose>& poses) const
        {
            const std::vector<ShardRagdollPose> abi = detail::ToAbi(poses);
            return detail::RagdollApi().set_pose(detail::PluginHandle(), m_Handle, abi.data(), uint32_t(abi.size())) == SHARD_OK;
        }
        bool SetKinematic(bool kinematic) const
        {
            return detail::RagdollApi().set_mode(detail::PluginHandle(), m_Handle, kinematic ? SHARD_RAGDOLL_KINEMATIC : SHARD_RAGDOLL_DYNAMIC) == SHARD_OK;
        }
        bool DriveKinematic(const std::vector<RagdollPose>& poses, float seconds) const
        {
            const std::vector<ShardRagdollPose> abi = detail::ToAbi(poses);
            return detail::RagdollApi().drive_kinematic(detail::PluginHandle(), m_Handle, abi.data(), uint32_t(abi.size()), seconds) == SHARD_OK;
        }
        bool DriveMotors(const std::vector<RagdollPose>& poses, float frequency = 10.f, float damping = 1.f, float maxTorque = 500.f) const
        {
            const std::vector<ShardRagdollPose> abi = detail::ToAbi(poses);
            const ShardRagdollMotor motor{ sizeof(ShardRagdollMotor), frequency, damping, maxTorque };
            return detail::RagdollApi().drive_motors(detail::PluginHandle(), m_Handle, &motor, abi.data(), uint32_t(abi.size())) == SHARD_OK;
        }
        bool MotorsOff() const { return detail::RagdollApi().drive_motors(detail::PluginHandle(), m_Handle, nullptr, nullptr, 0) == SHARD_OK; }

        Vec3 Velocity(uint32_t part = 0) const
        {
            float v[3] = {};
            detail::RagdollApi().get_velocity(detail::PluginHandle(), m_Handle, part, v, nullptr);
            return { v[0], v[1], v[2] };
        }
        bool SetVelocity(Vec3 linear) const
        {
            const float v[3] = { linear.x, linear.y, linear.z };
            return detail::RagdollApi().set_velocity(detail::PluginHandle(), m_Handle, v, nullptr) == SHARD_OK;
        }
        bool AddImpulse(uint32_t part, Vec3 impulse) const
        {
            const float i[3] = { impulse.x, impulse.y, impulse.z };
            return detail::RagdollApi().add_impulse(detail::PluginHandle(), m_Handle, part, i, nullptr) == SHARD_OK;
        }
        bool AddImpulseAtPoint(uint32_t part, Vec3 impulse, Vec3 point) const
        {
            const float i[3] = { impulse.x, impulse.y, impulse.z }, p[3] = { point.x, point.y, point.z };
            return detail::RagdollApi().add_impulse(detail::PluginHandle(), m_Handle, part, i, p) == SHARD_OK;
        }
        bool IsActive() const
        {
            int32_t active = SHARD_FALSE;
            return detail::RagdollApi().is_active(detail::PluginHandle(), m_Handle, &active) == SHARD_OK && active == SHARD_TRUE;
        }
        bool Activate() const { return detail::RagdollApi().activate(detail::PluginHandle(), m_Handle) == SHARD_OK; }

    private:
        ShardRagdoll m_Handle = 0;
    };

    /// A part of a RagdollRig : the capsule that goes from the node `bone` to the node `end`
    struct RagdollBone {
        std::string bone{};
        std::string end{};              ///< empty : the first child of `bone` ; a bone without a child gets a sphere
        float radius = 0.08f;
        float mass = 0.f;
        float swing = Radians(30.f);    ///< half angle of the cone the part swings in, from the rest pose
        float twist = Radians(20.f);    ///< either way around the bone
        float frictionTorque = 0.f;
    };

    /// Fits a ragdoll on a skeleton (Assets::ReadSkin) and turns the pose of its parts back into the bone matrices of the skinned mesh. A bone
    /// without a part follows the nearest one above it. Part indices are those of `Bones()`, parents first.
    class RagdollRig {
    public:
        RagdollRig(SkinData skin, std::vector<RagdollBone> bones) : m_Skin(std::move(skin))
        {
            const size_t nodeCount = m_Skin.nodes.size();
            m_Rest.resize(nodeCount);
            std::vector<detail::Matrix> locals;
            locals.reserve(nodeCount);
            for (const SkinData::Node& n : m_Skin.nodes) locals.push_back(detail::Compose(n.translation, n.rotation, n.scale));
            m_Order = ParentsFirst();
            for (int32_t node : m_Order) {
                const int32_t parent = m_Skin.nodes[size_t(node)].parent;
                m_Rest[size_t(node)] = parent >= 0 ? detail::Multiply(m_Rest[size_t(parent)], locals[size_t(node)]) : locals[size_t(node)];
            }

            m_PartOfNode.assign(nodeCount, -1);
            for (int32_t node : m_Order) {
                for (const RagdollBone& bone : bones) {
                    if (bone.bone != m_Skin.nodes[size_t(node)].name) continue;
                    m_PartOfNode[size_t(node)] = int32_t(m_Bones.size());
                    m_Bones.push_back(bone);
                    m_Nodes.push_back(node);
                    break;
                }
            }
            m_Valid = !m_Bones.empty() && m_Bones.size() == bones.size();
            for (size_t i = 0; i < m_Nodes.size(); ++i) {
                int32_t above = m_Skin.nodes[size_t(m_Nodes[i])].parent;
                while (above >= 0 && m_PartOfNode[size_t(above)] < 0) above = m_Skin.nodes[size_t(above)].parent;
                m_Parents.push_back(above >= 0 ? m_PartOfNode[size_t(above)] : -1);
                if (i > 0 && above < 0) m_Valid = false;
            }
        }

        /// False : a bone is not in the skeleton or listed twice, or not all of them hang under the first one
        bool IsValid() const { return m_Valid; }
        const std::vector<RagdollBone>& Bones() const { return m_Bones; }

        /// The parts for a model standing at `model` (its rest pose)
        std::vector<RagdollPart> Parts(const Pose& model) const
        {
            std::vector<RagdollPart> parts;
            const detail::Matrix world = detail::Compose(model.position, model.rotation, model.scale);
            const float scale = std::max({ std::fabs(model.scale.x), std::fabs(model.scale.y), std::fabs(model.scale.z) });
            for (size_t i = 0; i < m_Bones.size(); ++i) {
                const RagdollBone& bone = m_Bones[i];
                const Vec3 from = detail::Column(detail::Multiply(world, m_Rest[size_t(m_Nodes[i])]), 3);
                const int32_t end = EndOf(i);
                const Vec3 to = end >= 0 ? detail::Column(detail::Multiply(world, m_Rest[size_t(end)]), 3) : from;
                const float radius = bone.radius * scale;
                const float length = Distance(from, to);
                const Vec3 direction = length > 1e-5f ? (to - from) / length : model.rotation * Vec3{ 0.f, 1.f, 0.f };

                RagdollPart part;
                part.parent = m_Parents[i];
                part.mass = bone.mass;
                part.shape = length > 1e-5f ? RagdollShape::Capsule : RagdollShape::Sphere;
                part.size = part.shape == RagdollShape::Capsule ? Vec3{ std::max(length * 0.5f - radius, 0.01f), radius, 0.f } : Vec3{ radius, 0.f, 0.f };
                part.position = Lerp(from, to, 0.5f);
                part.rotation = detail::RotationBetween({ 0.f, 1.f, 0.f }, direction);
                part.joint = from;
                part.twistAxis = direction;
                part.planeAxis = part.rotation * Vec3{ 1.f, 0.f, 0.f };
                part.swingNormal = part.swingPlane = bone.swing;
                part.twistMin = -bone.twist;
                part.twistMax = bone.twist;
                part.frictionTorque = bone.frictionTorque;
                parts.push_back(part);
            }
            return parts;
        }

        Ragdoll Spawn(const Pose& model, const RagdollOptions& options = {}) const
        {
            return m_Valid ? Ragdoll::Create(Parts(model), options) : Ragdoll();
        }

        /// 16 floats a joint, column major, for RenderObject::SetBonePose on an object drawn at `model`. Empty when `parts` does not match.
        std::vector<float> BoneMatrices(const std::vector<RagdollPose>& parts, const Pose& model) const
        {
            if (!m_Valid || parts.size() != m_Bones.size()) return {};
            const detail::Matrix world = detail::Compose(model.position, model.rotation, model.scale);
            const detail::Matrix toModel = detail::InverseAffine(world);
            const std::vector<RagdollPart> rest = Parts(model);

            std::vector<detail::Matrix> moved(parts.size());
            for (size_t i = 0; i < parts.size(); ++i)
                moved[i] = detail::Multiply(detail::Compose(parts[i].position, parts[i].rotation),
                                            detail::InverseAffine(detail::Compose(rest[i].position, rest[i].rotation)));

            std::vector<detail::Matrix> nodes(m_Skin.nodes.size());
            for (int32_t node : m_Order) {
                const size_t n = size_t(node);
                const int32_t parent = m_Skin.nodes[n].parent;
                const int32_t part = m_PartOfNode[n];
                if (part >= 0)
                    nodes[n] = detail::Multiply(moved[size_t(part)], detail::Multiply(world, m_Rest[n]));
                else if (parent >= 0 && HasPartAbove(parent))
                    nodes[n] = detail::Multiply(nodes[size_t(parent)], detail::Multiply(detail::InverseAffine(m_Rest[size_t(parent)]), m_Rest[n]));
                else
                    nodes[n] = detail::Multiply(moved[0], detail::Multiply(world, m_Rest[n]));
            }

            std::vector<float> out;
            out.reserve(m_Skin.jointNodes.size() * 16);
            for (size_t j = 0; j < m_Skin.jointNodes.size(); ++j) {
                detail::Matrix inverseBind;
                std::copy_n(m_Skin.inverseBind.begin() + std::ptrdiff_t(j * 16), 16, inverseBind.begin());
                const detail::Matrix m = detail::Multiply(toModel, detail::Multiply(nodes[size_t(m_Skin.jointNodes[j])], inverseBind));
                out.insert(out.end(), m.begin(), m.end());
            }
            return out;
        }

        /// Where the parts are when the skeleton has the local transforms `locals` (one per node, from an animation) : the targets of
        /// DriveKinematic and DriveMotors. Empty when `locals` does not match.
        std::vector<RagdollPose> Targets(const std::vector<Pose>& locals, const Pose& model) const
        {
            if (!m_Valid || locals.size() != m_Skin.nodes.size()) return {};
            const detail::Matrix world = detail::Compose(model.position, model.rotation, model.scale);
            std::vector<detail::Matrix> nodes(locals.size());
            for (int32_t node : m_Order) {
                const size_t n = size_t(node);
                const detail::Matrix local = detail::Compose(locals[n].position, locals[n].rotation, locals[n].scale);
                const int32_t parent = m_Skin.nodes[n].parent;
                nodes[n] = detail::Multiply(parent >= 0 ? nodes[size_t(parent)] : world, local);
            }
            const std::vector<RagdollPart> rest = Parts(model);
            std::vector<RagdollPose> out;
            for (size_t i = 0; i < m_Nodes.size(); ++i) {
                const size_t n = size_t(m_Nodes[i]);
                const detail::Matrix offset = detail::Multiply(detail::InverseAffine(detail::Multiply(world, m_Rest[n])),
                                                               detail::Compose(rest[i].position, rest[i].rotation));
                out.push_back(detail::Decompose(detail::Multiply(nodes[n], offset)));
            }
            return out;
        }

    private:
        std::vector<int32_t> ParentsFirst() const
        {
            std::vector<int32_t> order;
            std::vector<bool> done(m_Skin.nodes.size(), false);
            for (size_t i = 0; i < m_Skin.nodes.size(); ++i) {
                std::vector<int32_t> chain;
                for (int32_t n = int32_t(i); n >= 0 && !done[size_t(n)]; n = m_Skin.nodes[size_t(n)].parent) {
                    done[size_t(n)] = true;
                    chain.push_back(n);
                }
                order.insert(order.end(), chain.rbegin(), chain.rend());
            }
            return order;
        }

        int32_t EndOf(size_t part) const
        {
            const RagdollBone& bone = m_Bones[part];
            for (size_t n = 0; n < m_Skin.nodes.size(); ++n) {
                if (bone.end.empty() ? m_Skin.nodes[n].parent == m_Nodes[part] : m_Skin.nodes[n].name == bone.end) return int32_t(n);
            }
            return -1;
        }

        bool HasPartAbove(int32_t node) const
        {
            for (int32_t n = node; n >= 0; n = m_Skin.nodes[size_t(n)].parent)
                if (m_PartOfNode[size_t(n)] >= 0) return true;
            return false;
        }

        SkinData m_Skin;
        std::vector<RagdollBone> m_Bones;
        std::vector<int32_t> m_Nodes;
        std::vector<int32_t> m_Parents;
        std::vector<int32_t> m_PartOfNode;
        std::vector<int32_t> m_Order;
        std::vector<detail::Matrix> m_Rest;
        bool m_Valid = false;
    };
}
