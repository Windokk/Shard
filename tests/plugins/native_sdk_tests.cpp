#include <gtest/gtest.h>

#include <functional>
#include <string>

#include <shard/shard_editor.h>

#include "engine/physics/physics_manager.hpp"
#include "engine/plugins/abi/c_plugin.hpp"
#include "engine/plugins/manager.hpp"
#include "plugins/plugin_test_utils.hpp"
#include "support/test_engine_context.hpp"

using namespace Shard::Engine;
using namespace Shard::Engine::Plugins;

// A C++ plugin reaches the C ABI through PluginContext::CHost : what it creates there is its own and goes with it.
namespace {
    const char* kId = "shard.test.nativesdk";

    struct Undo {
        std::string label;
        std::function<void()> undo, redo;
        bool changesWorld = false;
    };
    std::vector<Undo> gUndos;

    class NativeSdkTest : public ::testing::Test {
    protected:
        void SetUp() override
        {
            PluginManager::Get().ResetForTests();
            physics.Init(glm::vec3(0.0f, -9.81f, 0.0f));
            context.physicsManager = &physics;
            context.collisionHost = &physics.Collision();
            Core::SetEngine(&context);
            gUndos.clear();
            backend.pushUndo = [](const std::string& label, std::function<void()> undo, std::function<void()> redo, bool changesWorld) {
                gUndos.push_back({ label, std::move(undo), std::move(redo), changesWorld });
            };
            backend.widgets = &widgets;                       // the three that make the host an editor, never called here
            backend.begin = [](const char*, bool*) { return false; };
            backend.end = [] {};
            SetEditorUiBackend(&backend);

            config.host = Host::Headless;
            config.registerConsoleCommands = false;
            config.pluginPaths.push_back(std::string(SHARD_TEST_PLUGIN_DIR) + "/" + kId);
            std::string error;
            ASSERT_TRUE(pm().Startup(config, &error)) << error;
            pm().OnEngineSystemsReady(nullptr, &scheduler, &events);
            pm().OnEngineInitialized();
            ASSERT_NE(Rec(), nullptr);
            ASSERT_EQ(Rec()->state, PluginState::Enabled) << Rec()->error;
        }

        void TearDown() override
        {
            gUndos.clear();
            SetEditorUiBackend(nullptr);
            PluginManager::Get().ResetForTests();
            context.collisionHost = nullptr;
            physics.Shutdown();
            context.physicsManager = nullptr;
            Core::SetEngine(nullptr);
        }

        PluginManager& pm() { return PluginManager::Get(); }
        PluginRecord* Rec() { return pm().Find(kId); }

        template <typename Fn>
        Fn Export(const char* name) { return Rec()->library.Symbol<Fn>(name); }

        // Colliders enter the physics world at the start of a frame
        void Frame()
        {
            pm().BeginFrame(++frame);
            physics.StepSimulation(1.0f / 60.0f, false);
            pm().EndFrame(frame);
        }

        Shard::Tests::TestEngineContext context;
        Physics::PhysicsManager physics;
        ShardUiApi widgets{};
        EditorUiBackend backend;
        PluginManagerConfig config;
        Core::Ecs::Scheduler scheduler;
        Events::EventDispatcher events;
        uint64_t frame = 0;
    };
}

TEST_F(NativeSdkTest, CppPluginBuildsAHeightfieldAndReadsItBack)
{
    ASSERT_EQ(Export<int (*)()>("native_sdk_attached")(), 1);
    ASSERT_EQ(Export<int (*)(float)>("native_sdk_make_tile")(3.0f), 1);
    Frame();
    const auto ground = Export<double (*)(double, double, double)>("native_sdk_ground");
    EXPECT_NEAR(ground(5.0, -5.0, -1000.0), 3.0, 0.01);
    EXPECT_EQ(ground(100.0, 0.0, -1000.0), -1000.0);
}

TEST_F(NativeSdkTest, CppPluginRecordsUndoEntries)
{
    const auto value = Export<int (*)()>("native_sdk_value");
    ASSERT_EQ(Export<int (*)(int)>("native_sdk_edit")(7), 1);
    ASSERT_EQ(gUndos.size(), 1u);
    EXPECT_EQ(gUndos[0].label, "Set value");
    EXPECT_TRUE(gUndos[0].changesWorld);
    gUndos[0].undo();
    EXPECT_EQ(value(), 0);
    gUndos[0].redo();
    EXPECT_EQ(value(), 7);
}
