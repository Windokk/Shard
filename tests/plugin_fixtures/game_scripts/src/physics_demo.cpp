#include <shard/game.hpp>

#include "stats.hpp"

class Ball : public Shard::Script {
public:
    void OnFixedTick(float) override
    {
        if (Owner().AddForce({ 0.f, 0.f, 0.f })) ++GetStats().forced;
    }
    void OnContactAdded(const Shard::Contact& contact) override
    {
        ++GetStats().contactsAdded;
        GetStats().contactNormalY = contact.normal.y;
        GetStats().contactPenetration = contact.penetration;
        GetStats().contactOther = contact.other.Name();
    }
    void OnContactEnded(const Shard::Contact&) override { ++GetStats().contactsEnded; }
};
SHARD_REGISTER_SCRIPT_BARE(Ball)

class Probe : public Shard::Script {
public:
    void OnPlay() override
    {
        if (auto hit = Shard::Physics::Raycast(Owner().WorldPosition(), { 0.f, -1.f, 0.f }, 50.f, Shard::Layers::All, Owner())) {
            ++GetStats().rayHits;
            GetStats().rayDistance = hit->distance;
            GetStats().rayNormalY = hit->normal.y;
            GetStats().rayActor = hit->actor.Name();
        }
    }
};
SHARD_REGISTER_SCRIPT_BARE(Probe)

#if defined(_WIN32)
#   define TEST_EXPORT extern "C" __declspec(dllexport)
#else
#   define TEST_EXPORT extern "C" __attribute__((visibility("default")))
#endif

TEST_EXPORT int game_ragdoll_rig()
{
    Shard::SkinData skin;
    const char* names[] = { "Root", "Hips", "Spine", "Head" };
    const float heights[] = { 0.f, 1.f, 0.5f, 0.5f };
    for (int i = 0; i < 4; ++i) {
        Shard::SkinData::Node node;
        node.name = names[i];
        node.parent = i - 1;
        node.translation = { 0.f, heights[i], 0.f };
        skin.nodes.push_back(node);
    }
    skin.jointNodes = { 0, 1, 2, 3 };
    for (float y : { 0.f, 1.f, 1.5f, 2.f })
        skin.inverseBind.insert(skin.inverseBind.end(), { 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, -y, 0.f, 1.f });

    if (Shard::RagdollRig(skin, { { "Hips" }, { "Nobody" } }).IsValid()) return 1;
    const Shard::RagdollRig rig(skin, { { "Spine", "Head" }, { "Hips", "Spine" } });
    if (!rig.IsValid() || rig.Bones()[0].bone != "Hips") return 2;

    Shard::Pose model;
    model.position = { 3.f, 4.f, 5.f };
    model.rotation = Shard::FromEulerDegrees(10.f, 40.f, 0.f);
    Shard::Ragdoll doll = rig.Spawn(model);
    if (!doll) return 3;

    const std::vector<float> rest = rig.BoneMatrices(doll.Poses(), model);
    if (rest.size() != 64) return 4;
    for (size_t i = 0; i < rest.size(); ++i)
        if (std::fabs(rest[i] - (i % 16 % 5 == 0 ? 1.f : 0.f)) > 1e-4f) return 5;

    std::vector<Shard::Pose> locals;
    for (const Shard::SkinData::Node& node : skin.nodes) locals.push_back({ node.translation, node.rotation, node.scale });
    const std::vector<Shard::RagdollPose> targets = rig.Targets(locals, model), poses = doll.Poses();
    if (targets.size() != 2) return 6;
    for (size_t i = 0; i < targets.size(); ++i) {
        if (Shard::Distance(targets[i].position, poses[i].position) > 1e-4f) return 7;
        const Shard::Quat a = targets[i].rotation, b = poses[i].rotation;
        if (std::fabs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w) < 0.9999f) return 8;
    }
    if (!doll.DriveMotors(targets) || !doll.MotorsOff()) return 9;
    if (!doll.AddImpulse(0, { 0.f, 50.f, 0.f }) || !doll.IsActive()) return 10;
    return doll.Velocity(0).y > 0.f ? 0 : 11;
}
