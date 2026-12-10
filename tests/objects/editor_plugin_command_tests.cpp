#include <gtest/gtest.h>

#include <memory>

#include "apps/editor/commands/command_stack.hpp"
#include "apps/editor/commands/plugin_command.hpp"
#include "engine/world/world_manager.hpp"
#include "plugins/asset_test_context.hpp"

using namespace Shard::Engine;
using Shard::Editor::Commands::CommandStack;
using Shard::Editor::Commands::PluginCommand;

namespace {
    class WorldsContext : public PluginTest::AssetContext {
    public:
        Worlds::WorldManager* GetWorldManager() const override { return worlds.get(); }
        // Reset while this context is still the engine : its destructor asks the engine
        std::unique_ptr<Worlds::WorldManager> worlds = std::make_unique<Worlds::WorldManager>();
    };

    class PluginCommandTest : public ::testing::Test {
    protected:
        void SetUp() override
        {
            Core::SetEngine(&context);
            world = std::make_shared<Worlds::World>("w", Filesystem::Path("w.world"));
            context.worlds->LoadWorld(world);
            world->SetDirty(false);
            CommandStack::Get().Clear();
        }
        void TearDown() override
        {
            CommandStack::Get().Clear();
            context.worlds->UnloadAllWorlds();
            world.reset();
            context.worlds.reset();
            Core::SetEngine(nullptr);
        }

        void Record(bool changesWorld)
        {
            CommandStack::Get().RecordAndMarkDirty(std::make_unique<PluginCommand>("edit", [] {}, [] {}, changesWorld));
        }
        void ExpectDirtyAfterRecordUndoRedo(bool changesWorld)
        {
            Record(changesWorld);
            EXPECT_EQ(world->IsDirty(), changesWorld);
            world->SetDirty(false);
            CommandStack::Get().Undo();
            EXPECT_EQ(world->IsDirty(), changesWorld);
            world->SetDirty(false);
            CommandStack::Get().Redo();
            EXPECT_EQ(world->IsDirty(), changesWorld);
        }

        WorldsContext context;
        std::shared_ptr<Worlds::World> world;
    };
}

TEST_F(PluginCommandTest, WorldChangeMarksWorldDirty) { ExpectDirtyAfterRecordUndoRedo(true); }
TEST_F(PluginCommandTest, AssetWindowChangeLeavesWorldClean) { ExpectDirtyAfterRecordUndoRedo(false); }
