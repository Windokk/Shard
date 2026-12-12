#include <gtest/gtest.h>

#include <cmath>

#include "support/test_engine_context.hpp"

#include "engine/world/actor.hpp"
#include "engine/renderer/components/camera.hpp"
#include "engine/renderer/rhi/depth_convention.hpp"

using namespace Shard::Engine::Core;
using namespace Shard::Engine::Objects;
using namespace Shard::Engine::Objects::Components;
namespace Depth = Shard::Engine::Rendering::Depth;

class CameraTest : public ::testing::Test {
    protected:
        void SetUp() override {
            SetEngine(&context);
            actor = Object::CreateWithContext<Actor>(&context, std::string("Player"), &context);
            camera = actor->AddComponent<Camera>();
        }

        void TearDown() override {
            camera.reset();
            actor.reset();
            SetEngine(nullptr);
        }

        float DepthAtDistance(float distance) {
            glm::vec4 clip = camera->GetProjection() * glm::vec4(0.0f, 0.0f, -distance, 1.0f);
            return clip.z / clip.w;   // the depth buffer value : reversed Z in [0, 1], 1 at the near plane
        }

        Shard::Tests::TestEngineContext context;
        std::shared_ptr<Actor> actor;
        std::shared_ptr<Camera> camera;
};

TEST_F(CameraTest, DefaultPlanesAreValid) {
    EXPECT_GT(camera->nearPlane, 0.0f);
    EXPECT_GT(camera->farPlane, camera->nearPlane);
}

TEST_F(CameraTest, ZeroNearPlaneClamped) {
    camera->Init(1280, 720, 0.0f, 110.0f, 60.0f, false, 10.0f);
    camera->UpdateMatrix();

    EXPECT_GE(camera->nearPlane, Camera::MIN_NEAR_PLANE);

    float nearDepth = DepthAtDistance(1.0f);
    float farDepth = DepthAtDistance(50.0f);

    EXPECT_TRUE(std::isfinite(nearDepth));
    EXPECT_GT(nearDepth, farDepth);
    EXPECT_GT(farDepth, 0.0f);
}

TEST_F(CameraTest, NegativeNearPlaneIsClamped) {
    camera->Init(1280, 720, -5.0f, 100.0f, 60.0f, false, 10.0f);

    EXPECT_GE(camera->nearPlane, Camera::MIN_NEAR_PLANE);
}

TEST_F(CameraTest, FarStaysBeyondNear) {
    camera->Init(1280, 720, 0.5f, 0.0f, 60.0f, false, 10.0f);
    camera->UpdateMatrix();

    EXPECT_GT(camera->farPlane, camera->nearPlane);
}

TEST_F(CameraTest, EditedPlanesSanitized) {
    camera->nearPlane = 0.0f;
    camera->UpdateMatrix();

    EXPECT_GE(camera->nearPlane, Camera::MIN_NEAR_PLANE);
    EXPECT_GT(DepthAtDistance(10.0f), 0.0f);
}

TEST_F(CameraTest, ValidPlanesAreLeftUntouched) {
    camera->Init(1280, 720, 0.3f, 250.0f, 60.0f, false, 10.0f);
    camera->UpdateMatrix();

    EXPECT_FLOAT_EQ(camera->nearPlane, 0.3f);
    EXPECT_FLOAT_EQ(camera->farPlane, 250.0f);
}

TEST_F(CameraTest, OrthographicKeepsNearPlane) {
    camera->Init(1280, 720, 0.0f, 100.0f, 60.0f, true, 10.0f);
    camera->UpdateMatrix();

    EXPECT_FLOAT_EQ(camera->nearPlane, 0.0f);
}

TEST_F(CameraTest, DepthIsReversedFromNearToFar) {
    camera->Init(1280, 720, 0.1f, 1000.0f, 60.0f, false, 10.0f);
    camera->UpdateMatrix();

    EXPECT_NEAR(DepthAtDistance(0.1f), Depth::kViewNear, 1e-5f);
    EXPECT_NEAR(DepthAtDistance(1000.0f), Depth::kViewFar, 1e-5f);
    EXPECT_LT(DepthAtDistance(1001.0f), 0.0f);   // clipped
}

TEST_F(CameraTest, InfiniteFarPlaneNeverClipsAndKeepsDistancesApart) {
    camera->Init(1280, 720, 0.1f, 100.0f, 60.0f, false, 10.0f);
    camera->infiniteFarPlane = true;
    camera->UpdateMatrix();

    const glm::mat4 projection = camera->GetProjection();
    // Two surfaces 1 m apart at the radius of the Earth still have different depths, and the distance is recovered from them
    const float a = DepthAtDistance(6'371'000.0f), b = DepthAtDistance(6'371'100.0f);
    EXPECT_GT(a, b);
    EXPECT_GT(b, 0.0f);
    EXPECT_NEAR(projection[3][2] / (a + projection[2][2]), 6'371'000.0f, 1.0f);
}

TEST_F(CameraTest, ScreenRayIsFiniteWithAnInfiniteFarPlane) {
    camera->Init(1280, 720, 0.1f, 100.0f, 60.0f, false, 10.0f);
    camera->infiniteFarPlane = true;
    camera->UpdateMatrix();

    glm::vec3 origin, centre, corner;
    camera->ScreenRay(640.0f, 360.0f, origin, centre);
    camera->ScreenRay(0.0f, 0.0f, origin, corner);

    EXPECT_NEAR(glm::length(centre), 1.0f, 1e-5f);
    EXPECT_NEAR(glm::length(corner), 1.0f, 1e-5f);
    EXPECT_NEAR(centre.x, 0.0f, 1e-4f);
    EXPECT_NEAR(centre.y, 0.0f, 1e-4f);
    EXPECT_GT(corner.y, 0.0f);   // the top of the screen looks up
    EXPECT_LT(corner.x, 0.0f);
}
