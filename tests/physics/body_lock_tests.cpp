#include <gtest/gtest.h>

#include <memory>
#include <vector>

#include "engine/physics/physics_body.hpp"
#include "engine/physics/physics_manager.hpp"
#include "engine/world/actor.hpp"
#include "engine/world/world.hpp"
#include "support/test_engine_context.hpp"

using namespace Shard::Engine;
using Shard::Engine::Objects::Actor;
using Shard::Engine::Core::Object;
using Shard::Engine::Objects::Components::PhysicsBody;
using Shard::Engine::Physics::PhysicsManager;

namespace {

    constexpr float kStep = 1.0f / 60.0f;

    class PlayingContext : public Shard::Tests::TestEngineContext {
        public:
            bool IsInPlayMode() const override { return true; }
    };

    class BodyLocks : public ::testing::Test {
        protected:
            void SetUp() override {
                Core::SetEngine(&context);
                physics.Init(glm::vec3(0.0f, -9.81f, 0.0f));
                context.physicsManager = &physics;
                world = std::make_unique<Worlds::World>("locks", Filesystem::Path());
            }

            void TearDown() override {
                actors.clear();
                world.reset();
                physics.Shutdown();
                context.physicsManager = nullptr;
                Core::SetEngine(nullptr);
            }

            std::shared_ptr<PhysicsBody> MakeBox(glm::vec3 position, JPH::EMotionType motion, glm::bvec3 lockPosition = glm::bvec3(false), glm::bvec3 lockRotation = glm::bvec3(false)) {
                auto actor = Object::CreateWithContext<Actor>(&context, std::string("box"), &context);
                actor->SetWorld(world.get());
                actor->transform->SetPosition(position);
                auto body = actor->AddComponent<PhysicsBody>();
                body->lockPosition = lockPosition;
                body->lockRotation = lockRotation;
                body->CreateBody(motion);
                actors.push_back(actor);
                return body;
            }

            void Play(PhysicsBody& body, int steps) {
                for (int i = 0; i < steps; ++i) {
                    physics.StepSimulation(kStep, false);
                    body.Tick(kStep);
                }
            }

            PlayingContext context;
            PhysicsManager physics;
            std::unique_ptr<Worlds::World> world;
            std::vector<std::shared_ptr<Actor>> actors;
    };
}

TEST_F(BodyLocks, LockedAxesStayAndFreeOnesMove) {
    auto body = MakeBox(glm::vec3(0.0f, 5.0f, 0.0f), JPH::EMotionType::Dynamic, { false, true, false }, { true, true, false });
    body->SetLinearVelocity(glm::vec3(1.0f, 1.0f, 0.0f));
    body->SetAngularVelocity(glm::vec3(2.0f, 2.0f, 2.0f));

    Play(*body, 30);

    EXPECT_NEAR(body->GetPosition().y, 5.0f, 1e-4f);
    EXPECT_GT(body->GetPosition().x, 0.3f);
    EXPECT_NEAR(body->GetAngularVelocity().x, 0.0f, 1e-4f);
    EXPECT_NEAR(body->GetAngularVelocity().y, 0.0f, 1e-4f);
    EXPECT_GT(body->GetAngularVelocity().z, 1.0f);
}

TEST_F(BodyLocks, AFullyLockedBodyDoesNotMove) {
    auto body = MakeBox(glm::vec3(0.0f, 5.0f, 0.0f), JPH::EMotionType::Dynamic, glm::bvec3(true), glm::bvec3(true));
    body->SetLinearVelocity(glm::vec3(1.0f));
    body->SetAngularVelocity(glm::vec3(1.0f));
    body->AddImpulse(glm::vec3(10.0f));

    Play(*body, 30);

    EXPECT_EQ(body->GetPosition(), glm::vec3(0.0f, 5.0f, 0.0f));
    EXPECT_EQ(body->GetRotation(), glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
}

TEST_F(BodyLocks, LocksChangeWhileTheBodyRuns) {
    auto body = MakeBox(glm::vec3(0.0f, 5.0f, 0.0f), JPH::EMotionType::Dynamic);
    Play(*body, 10);
    const float fallen = body->GetPosition().y;
    ASSERT_LT(fallen, 5.0f);

    const FieldInfo* field = nullptr;
    for (const FieldInfo* f : PhysicsBody::descriptor.fields)
        if (std::string_view(f->name) == "lockPosition")
            field = f;
    ASSERT_NE(field, nullptr);

    body->lockPosition = glm::bvec3(false, true, false);
    body->OnFieldChanged(FieldChangedEvent{ field });
    Play(*body, 10);
    EXPECT_NEAR(body->GetPosition().y, fallen, 1e-4f);

    body->lockPosition = glm::bvec3(true);
    body->lockRotation = glm::bvec3(true);
    body->OnFieldChanged(FieldChangedEvent{ field });
    Play(*body, 10);
    EXPECT_NEAR(body->GetPosition().y, fallen, 1e-4f);

    body->lockPosition = glm::bvec3(false);
    body->OnFieldChanged(FieldChangedEvent{ field });
    Play(*body, 10);
    EXPECT_LT(body->GetPosition().y, fallen);
}

TEST_F(BodyLocks, LocksSurviveSaving) {
    auto body = MakeBox(glm::vec3(0.0f), JPH::EMotionType::Dynamic, { true, false, true }, { false, true, false });
    const ordered_json saved = body->Serialize();
    EXPECT_EQ(saved["lockPosition"]["x"], true);
    EXPECT_EQ(saved["lockPosition"]["y"], false);

    auto other = MakeBox(glm::vec3(3.0f, 0.0f, 0.0f), JPH::EMotionType::Dynamic);
    other->Deserialize(json::parse(saved.dump()));
    EXPECT_EQ(other->lockPosition, glm::bvec3(true, false, true));
    EXPECT_EQ(other->lockRotation, glm::bvec3(false, true, false));
}

// Code spins a kinematic body with a velocity : the actor, hence the model, has to turn with its body.
TEST_F(BodyLocks, AKinematicActorFollowsTheVelocityItsBodyIsGiven) {
    auto body = MakeBox(glm::vec3(0.0f, 5.0f, 0.0f), JPH::EMotionType::Kinematic);
    body->Tick(kStep);

    for (int i = 0; i < 30; ++i) {
        body->SetAngularVelocity(glm::vec3(0.0f, 0.0f, 2.0f));
        Play(*body, 1);
    }

    const glm::quat turned = actors.back()->transform->GetWorldRotationQuat();
    EXPECT_NEAR(glm::degrees(glm::angle(turned)), glm::degrees(1.0f), 1.0f);

    actors.back()->transform->SetPosition(glm::vec3(2.0f, 5.0f, 0.0f));
    Play(*body, 2);
    EXPECT_NEAR(body->GetPosition().x, 2.0f, 1e-3f);
}
