#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <set>
#include <string>
#include <vector>

#include "engine/assets/reflection/reflection_fields.hpp"
#include "engine/audio/audio_manager.hpp"
#include "engine/audio/audio_world_data.hpp"
#include "engine/audio/audioID.hpp"
#include "engine/core/collision/collision_profile.hpp"
#include "engine/core/tags/tag_registry.hpp"
#include "engine/physics/physics_body.hpp"
#include "engine/physics/physics_manager.hpp"
#include "engine/plugins/abi/c_plugin.hpp"
#include "engine/physics/physics_world_data.hpp"
#include "engine/renderer/components/render_world_data.hpp"
#include "engine/core/ecs/registry.hpp"
#include "engine/platform/devices/iinput.hpp"
#include "engine/plugins/abi/c_internal.hpp"
#include "engine/plugins/manager.hpp"
#include "engine/world/actor.hpp"
#include "engine/world/components/registry/component_registry.hpp"
#include "engine/world/time_manager.hpp"
#include "engine/world/world.hpp"
#include "plugins/asset_test_context.hpp"
#include "plugins/editor_fakes.hpp"
#include <shard/shard.h>

using namespace Shard::Engine;
using namespace Shard::Engine::Plugins;
using nlohmann::json;

namespace {
    const char* kId = "shard.test.gamescripts";

    class FakeInput : public Core::Platform::IInput {
    public:
        void Init() override {}
        void Tick() override {}
        void Shutdown() override {}
        bool IsKeyDown(Input::Key key) const override { return down.count(key) != 0; }
        bool IsKeyUp(Input::Key key) const override { return down.count(key) == 0; }
        bool WasKeyPressed(Input::Key key) const override { return pressed.count(key) != 0; }
        bool WasKeyReleased(Input::Key) const override { return false; }
        bool IsMouseDown(Input::MouseButton button) const override { return mouseDown.count(button) != 0; }
        bool IsMouseUp(Input::MouseButton button) const override { return mouseDown.count(button) == 0; }
        bool WasMousePressed(Input::MouseButton button) const override { return mousePressed.count(button) != 0; }
        bool WasMouseReleased(Input::MouseButton) const override { return false; }
        void SetCursorVisibility(Core::Platform::CursorVisibility visibility) const override { cursorMode = visibility; }
        void GetCursorPos(double* x, double* y) const override { *x = 12.0; *y = 34.0; }
        void SetCursorPos(double, double) const override {}

        std::set<Input::Key> down, pressed;
        std::set<Input::MouseButton> mouseDown, mousePressed;
        mutable Core::Platform::CursorVisibility cursorMode = Core::Platform::CursorVisibility::Visible;
    };

    class GameContext : public PluginTest::AssetContext {
    public:
        GameContext()
        {
            time.Init(1.0f / 60.0f);
        }
        // Needs the engine set (the sound kind is registered with its resources): call once the test made this context the engine.
        void StartAudio() { audio.Init(1.0f, true); }
        Time::TimeManager* GetTimeManager() const override { return const_cast<Time::TimeManager*>(&time); }
        Audio::AudioManager* GetAudioManager() const override { return const_cast<Audio::AudioManager*>(&audio); }
        Audio::AudioIDManager* GetAudioIDManager() const override { return const_cast<Audio::AudioIDManager*>(&audioIds); }
        Audio::AudioManager audio;
        Audio::AudioIDManager audioIds;
        Core::Platform::IInput* GetInputManager() const override { return const_cast<FakeInput*>(&input); }
        Rendering::IRenderContext* GetRenderContext() const override { return nullptr; }
        Time::TimeManager time;
        FakeInput input;
    };

    class GameScriptsTest : public ::testing::Test {
    protected:
        void SetUp() override
        {
            PluginManager::Get().ResetForTests();
            config.host = Host::Headless;
            config.registerConsoleCommands = false;
            config.pluginPaths.push_back(std::string(SHARD_TEST_PLUGIN_DIR) + "/" + kId);
            Core::SetEngine(&context);
            context.StartAudio();
        }
        void TearDown() override
        {
            world.reset();
            SetEditorUiBackend(nullptr);
            PluginManager::Get().ResetForTests();
            Core::SetEngine(nullptr);
        }

        PluginManager& pm() { return PluginManager::Get(); }
        PluginRecord* Rec() { return pm().Find(kId); }
        template <typename Fn>
        Fn Export(const char* name) { return Rec()->library.Symbol<Fn>(name); }
        int Stat(const char* name) { return Export<int (*)(const char*)>("game_stat")(name); }

        void Start()
        {
            std::string error;
            ASSERT_TRUE(pm().Startup(config, &error)) << error;
            ASSERT_NE(Rec(), nullptr);
            ASSERT_EQ(Rec()->state, PluginState::Initialized) << Rec()->error;
            pm().OnEngineSystemsReady(&context, &scheduler, &events);
            pm().OnEngineInitialized();
            ASSERT_EQ(Rec()->state, PluginState::Enabled) << Rec()->error;
            world = std::make_unique<Worlds::World>("w", Filesystem::Path("w.world"));
        }

        std::shared_ptr<Objects::Actor> NewActor(const std::string& name, std::shared_ptr<Objects::Actor> parent = nullptr)
        {
            auto actor = Core::Object::CreateWithContext<Objects::Actor>(&context, name, &context);
            if (parent) parent->AddChild(actor);
            else world->AddActor(actor);
            return actor;
        }

        std::string Type(const char* script) const { return std::string(kId) + "." + script; }

        bool Alive(const std::shared_ptr<Objects::Actor>& actor)
        {
            return context.GetObjectIDManager()->GetObjectFromID(actor->GetID()).get() == actor.get();
        }

        PluginManagerConfig config;
        GameContext context;
        Core::Ecs::Scheduler scheduler;
        Events::EventDispatcher events;
        std::unique_ptr<Worlds::World> world;
    };
}

TEST_F(GameScriptsTest, EachFileRegistersInOrder)
{
    Start();
    auto& registry = Objects::Components::GetComponentRegistry();
    EXPECT_TRUE(registry.IsRegistered(Type("Health")));
    EXPECT_TRUE(registry.IsRegistered(Type("Mover")));
    EXPECT_TRUE(registry.IsRegistered(Type("Spawner")));
    EXPECT_TRUE(registry.IsRegistered(Type("Velocity")));
    EXPECT_TRUE(scheduler.Has(std::string(kId) + "/drift"));
    EXPECT_EQ(Rec()->errorCount, 0u);
}

TEST_F(GameScriptsTest, ScriptRunsLikeEngineOwn)
{
    Start();
    auto hero = NewActor("Hero");
    ASSERT_NE(hero->AddComponentByName(Type("Health")), nullptr);
    ASSERT_NE(hero->AddComponentByName(Type("Mover")), nullptr);
    EXPECT_EQ(Stat("created"), 1);

    context.time.Advance(0.5f);
    world->Play();
    EXPECT_EQ(Stat("played"), 1);
    auto health = hero->GetComponents()[1];
    EXPECT_EQ(health->Serialize()["label"].get<std::string>(), "unnamed");

    world->Tick();
    EXPECT_EQ(Stat("ticks"), 1);
    EXPECT_FLOAT_EQ(Export<float (*)()>("game_dt")(), 0.5f);
    EXPECT_FLOAT_EQ(hero->transform->GetPosition().x, 1.0f);

    context.input.down.insert(Input::Key::D);
    world->Tick();
    EXPECT_FLOAT_EQ(hero->transform->GetPosition().x, 3.0f);
    context.input.down.clear();

    world->FixedTick();
    world->LateTick();
    EXPECT_EQ(Stat("fixedTicks"), 1);
    EXPECT_EQ(Stat("lateTicks"), 1);
    EXPECT_NEAR(Export<float (*)()>("game_fixed_dt")(), 1.0f / 60.0f, 1e-6f);

    context.input.pressed.insert(Input::Key::Space);
    world->Tick();
    EXPECT_EQ(Stat("crossScript"), 1);
    EXPECT_FLOAT_EQ(health->Serialize()["current"].get<float>(), 40.0f);
    EXPECT_FALSE(health->Serialize().contains("timesHurt"));

    world->Tick();
    EXPECT_TRUE(Alive(hero));
    world->Tick();
    EXPECT_FALSE(Alive(hero));
    EXPECT_EQ(Stat("destroyed"), 1);
    world->Tick();
    EXPECT_EQ(Rec()->errorCount, 0u);
}

TEST_F(GameScriptsTest, ScriptCreatesFindsSpawns)
{
    Start();
    auto hero = NewActor("Hero");
    auto spawner = NewActor("Spawner");
    auto script = spawner->AddComponentByName(Type("Spawner"));
    ASSERT_NE(script, nullptr);
    script->Deserialize(json::parse(R"({"active":true,"count":3})"));

    world->Play();
    EXPECT_EQ(Stat("minions"), 3);
    EXPECT_EQ(spawner->GetChildrenCount(), 3);
    EXPECT_EQ(Stat("created"), 3);
    EXPECT_STREQ(Export<const char* (*)()>("game_found_name")(), "Hero");
    EXPECT_EQ(Stat("spawnedFromJson"), 1);
    EXPECT_EQ(Stat("undeclaredTag"), 0);
    EXPECT_EQ(Rec()->errorCount, 0u);
    (void)hero;
}

TEST_F(GameScriptsTest, ScriptSavedAndCopied)
{
    Start();
    auto boss = NewActor("Boss");
    auto health = boss->AddComponentByName(Type("Health"));
    ASSERT_NE(health, nullptr);
    health->Deserialize(json::parse(R"({"active":true,"maxHealth":250.0,"current":200.0,"label":"the boss","icon":9})"));

    const ordered_json saved = health->Serialize();
    EXPECT_EQ(saved["type"], Type("Health"));
    EXPECT_FLOAT_EQ(saved["maxHealth"].get<float>(), 250.0f);
    EXPECT_EQ(saved["label"].get<std::string>(), "the boss");

    auto copy = boss->Clone();
    ASSERT_NE(copy, nullptr);
    auto copied = copy->GetComponents()[1];
    const ordered_json copySaved = copied->Serialize();
    EXPECT_FLOAT_EQ(copySaved["maxHealth"].get<float>(), 250.0f);
    EXPECT_FLOAT_EQ(copySaved["current"].get<float>(), 200.0f);
    EXPECT_EQ(copySaved["label"].get<std::string>(), "the boss");
    health->Deserialize(json::parse(R"({"active":true,"label":"changed"})"));
    EXPECT_EQ(copied->Serialize()["label"].get<std::string>(), "the boss");

    const ClassDescriptor* descriptor = health->GetDescriptor();
    ASSERT_NE(descriptor, nullptr);
    bool sawText = false, sawAsset = false;
    for (const FieldInfo* field : descriptor->fields) {
        if (std::string(field->name) == "label") sawText = field->type == TypeID::String;
        if (std::string(field->name) == "icon") sawAsset = field->type == TypeID::Asset;
    }
    EXPECT_TRUE(sawText);
    EXPECT_TRUE(sawAsset);
}

TEST_F(GameScriptsTest, EcsComponentAndSystemInFile)
{
    Start();
    Core::Ecs::Registry& ecs = *context.GetEcs();
    struct Velocity { float x, y, z; };
    const auto id = Core::Ecs::ComponentRegistry::Global().Register(("c:" + Type("Velocity")).c_str(), sizeof(Velocity), alignof(Velocity));
    const Core::Ecs::Entity e = ecs.Create();
    const Velocity start{ 0.f, 0.f, 0.f };
    ASSERT_TRUE(ecs.AddRaw(e, id, &start));

    Core::Ecs::Scheduler::FrameTiming timing;
    scheduler.RunFrame(ecs, nullptr, timing);
    scheduler.RunFrame(ecs, nullptr, timing);
    EXPECT_FLOAT_EQ(static_cast<const Velocity*>(ecs.GetRaw(e, id))->x, 2.0f);
    EXPECT_EQ(Stat("driftSteps"), 2);
}

TEST_F(GameScriptsTest, ScriptsStopWithPlugin)
{
    Start();
    auto hero = NewActor("Hero");
    ASSERT_NE(hero->AddComponentByName(Type("Health")), nullptr);
    context.time.Advance(0.1f);
    world->Tick();
    EXPECT_EQ(Stat("ticks"), 1);
    auto stats = Export<int (*)(const char*)>("game_stat");

    // Types leave the registry with the plugin. A script already in a world must not be called into a leaving library. The manager refuses to disable a plugin whose components a world holds, so this goes through the release it would run.
    CAbi::ReleaseScripts(Rec()->owner);
    world->Tick();
    EXPECT_EQ(stats("ticks"), 1);
}

TEST_F(GameScriptsTest, TutorialPlayerMovesAndHurts)
{
    Start();
    auto boss = NewActor("Boss");
    auto bossHealth = boss->AddComponentByName(Type("Health"));
    auto hero = NewActor("Hero");
    ASSERT_NE(hero->AddComponentByName(Type("Player")), nullptr);

    context.time.Advance(0.2f);
    world->Play();
    context.input.down.insert(Input::Key::W);
    world->Tick();
    world->Tick();
    EXPECT_NEAR(hero->transform->GetPosition().z, -2.0f, 1e-4f);
    EXPECT_NEAR(hero->transform->GetPosition().x, 0.0f, 1e-4f);
    EXPECT_FLOAT_EQ(bossHealth->Serialize()["current"].get<float>(), 80.0f);
    EXPECT_EQ(Rec()->errorCount, 0u);
}

TEST_F(GameScriptsTest, ActorReferenceSavedByPath)
{
    Start();
    auto level = NewActor("Level");
    auto turretActor = NewActor("Turret");
    auto script = turretActor->AddComponentByName(Type("Turret"));
    ASSERT_NE(script, nullptr);

    // The path is known before the actor is: the reference waits and is found when the script runs.
    script->Deserialize(json::parse(R"({"active":true,"target":"Level/Enemy","note":"aim","power":2.0})"));
    EXPECT_EQ(script->Serialize()["target"].get<std::string>(), "Level/Enemy");
    world->Play();
    context.time.Advance(0.1f);
    world->Tick();
    EXPECT_EQ(Stat("aimed"), 0);

    auto enemy = NewActor("Enemy", level);
    enemy->transform->SetPosition(glm::vec3(0.0f, 0.0f, -4.0f));
    world->Tick();
    EXPECT_EQ(Stat("aimed"), 1);
    EXPECT_NEAR(Export<float (*)(const char*)>("game_float")("targetDistance"), 4.0f, 1e-4f);

    EXPECT_STREQ(Export<const char* (*)(const char*)>("game_text")("lastNote"), "aim");
    const ordered_json saved = script->Serialize();
    EXPECT_EQ(saved["note"].get<std::string>(), "aim");
    EXPECT_EQ(saved["target"].get<std::string>(), "Level/Enemy");
    EXPECT_FLOAT_EQ(saved["power"].get<float>(), 2.0f);
    script->Deserialize(json::parse(R"({"active":true,"note":"fire"})"));
    world->Tick();
    EXPECT_STREQ(Export<const char* (*)(const char*)>("game_text")("lastNote"), "fire");

    world->SetLoaded(true);                                         // the engine adds a copy's scripts to a loaded world only
    auto copy = turretActor->Clone();
    ASSERT_NE(copy, nullptr);
    auto copied = copy->GetComponents()[1];
    EXPECT_EQ(copied->Serialize()["note"].get<std::string>(), "fire");
    EXPECT_EQ(copied->Serialize()["target"].get<std::string>(), "Level/Enemy");
    world->Tick();
    EXPECT_EQ(Stat("aimed"), 4);

    enemy->Destroy();
    EXPECT_EQ(script->Serialize()["target"].get<std::string>(), "");
    EXPECT_EQ(Rec()->errorCount, 0u);
}

TEST_F(GameScriptsTest, ScriptCallsWorldAudioPrefabs)
{
    Start();
    auto actor = NewActor("Host");
    ASSERT_NE(actor->AddComponentByName(Type("Misc")), nullptr);
    world->Play();
    EXPECT_EQ(Stat("worldLoad"), 0);
    EXPECT_EQ(Stat("playAudio"), 0);
    EXPECT_EQ(Stat("oneShot"), SHARD_E_NOT_FOUND);
    EXPECT_EQ(Stat("prefab"), 1);
    EXPECT_EQ(Stat("missingPrefab"), 1);

    EXPECT_EQ(Stat("randomSame"), 1);
    EXPECT_EQ(Stat("randomOther"), 1);
    Core::Random dice = context.MakeRandomStream(std::string(kId) + "/dice");
    EXPECT_EQ(uint32_t(Stat("randomFirst")), dice.Next());
    Core::Random sphere = context.MakeRandomStream(std::string(kId) + "/sphere");
    const glm::vec3 expected = sphere.OnUnitSphere();
    auto real = Export<float (*)(const char*)>("game_float");
    EXPECT_EQ(real("sphereX"), expected.x);
    EXPECT_EQ(real("sphereY"), expected.y);
    EXPECT_EQ(real("sphereZ"), expected.z);
    EXPECT_EQ(Rec()->errorCount, 0u);
}

TEST_F(GameScriptsTest, PanelOnlyWithEditor)
{
    Start();
    EXPECT_TRUE(pm().Extensions().Get<EditorPanelItem>("editor.panel").empty());
}

namespace {
    std::vector<std::string> gDrawn;
    void SHARD_CALL UiText(ShardStr t) { gDrawn.push_back("text:" + std::string(t.data, size_t(t.size))); }
    int32_t SHARD_CALL UiSliderInt(ShardStr, int32_t* value, int32_t, int32_t) { gDrawn.push_back("slider:" + std::to_string(*value)); *value = 7; return SHARD_TRUE; }
    int32_t SHARD_CALL UiInputText(ShardStr, char* buffer, uint64_t) { gDrawn.push_back(std::string("input:") + buffer); std::snprintf(buffer, 8, "alice"); return SHARD_TRUE; }
    int32_t SHARD_CALL UiButton(ShardStr) { gDrawn.push_back("button"); return SHARD_TRUE; }
    bool UiBegin(const char* title, bool*) { gDrawn.push_back(std::string("begin:") + title); return true; }
    void UiEnd() { gDrawn.push_back("end"); }
}

TEST_F(GameScriptsTest, PanelDrawsEditorWidgets)
{
    ShardUiApi widgets{};
    widgets.structSize = sizeof(widgets);
    widgets.text = &UiText;
    widgets.slider_int = &UiSliderInt;
    widgets.input_text = &UiInputText;
    widgets.button = &UiButton;
    EditorUiBackend backend;
    backend.widgets = &widgets;
    backend.begin = &UiBegin;
    backend.end = &UiEnd;
    gDrawn.clear();
    SetEditorUiBackend(&backend);
    Start();

    const auto all = pm().Extensions().Get<EditorPanelItem>("editor.panel");
    ASSERT_EQ(all.size(), 2u);
    std::vector<std::shared_ptr<EditorPanelItem>> panels;
    for (const auto& panel : all) if (panel->title == "Game debug") panels.push_back(panel);
    ASSERT_EQ(panels.size(), 1u);
    bool open = true;
    panels[0]->draw(&open);
    EXPECT_EQ(Stat("panelDraws"), 1);
    EXPECT_EQ(Stat("panelClicks"), 1);
    const std::vector<std::string> expected = { "begin:Game debug", "text:hello", "slider:3", "input:bob", "button", "end" };
    EXPECT_EQ(gDrawn, expected);
    panels[0]->draw(&open);
    EXPECT_EQ(gDrawn[8], "slider:7");

    std::string error;
    ASSERT_TRUE(pm().Disable(kId, true, &error)) << error;
    EXPECT_TRUE(pm().Extensions().Get<EditorPanelItem>("editor.panel").empty());
    SetEditorUiBackend(nullptr);
}

TEST_F(GameScriptsTest, EditorPluginContributions)
{
    EditorFakes::Log().clear();
    EditorFakes::Notified().clear();
    SetEditorUiBackend(EditorFakes::Backend());
    Start();
    auto& manager = pm();

    const auto menus = manager.Extensions().Get<EditorMenuItem>("editor.menu");
    ASSERT_EQ(menus.size(), 1u);
    EXPECT_EQ(menus[0]->path, "Tools/Demo/Bake all");
    menus[0]->run();
    EXPECT_EQ(Stat("menuRuns"), 1);
    const auto toolbar = manager.Extensions().Get<EditorToolbarItem>("editor.toolbar");
    ASSERT_EQ(toolbar.size(), 1u);
    toolbar[0]->run();
    EXPECT_EQ(Stat("toolbarRuns"), 1);
    ASSERT_EQ(EditorFakes::Notified().size(), 1u);
    EXPECT_EQ(EditorFakes::Notified()[0].first, uint32_t(SHARD_EDITOR_NOTIFY_WARNING));
    EXPECT_EQ(EditorFakes::Notified()[0].second, "pinged");

    auto hero = NewActor("Hero");
    const uint64_t handle = EditorActorHandle(hero);
    const auto inspectors = manager.Extensions().Get<EditorInspectorItem>("editor.inspector");
    ASSERT_EQ(inspectors.size(), 1u);
    inspectors[0]->draw(EditorFakes::Widgets(), handle);
    EXPECT_EQ(Stat("inspectorDraws"), 1);
    EXPECT_STREQ(Export<const char* (*)(const char*)>("game_text")("inspected"), "Hero");
    EXPECT_GE(EditorFakes::Count("separator_text"), 1);
    EXPECT_GE(EditorFakes::Count("begin_disabled"), 1);
    EXPECT_GE(EditorFakes::Count("drag_float3"), 1);
    const auto gizmos = manager.Extensions().Get<EditorGizmoItem>("editor.gizmo");
    ASSERT_EQ(gizmos.size(), 1u);
    gizmos[0]->draw(EditorFakes::Gizmos(), handle);
    EXPECT_EQ(Stat("gizmoDraws"), 1);
    EXPECT_STREQ(Export<const char* (*)(const char*)>("game_text")("gizmoActor"), "Hero");
    EXPECT_EQ(EditorFakes::Count("gizmo.line"), 1);
    EXPECT_EQ(EditorFakes::Count("gizmo.sphere"), 1);
    EXPECT_EQ(EditorFakes::Count("gizmo.text"), 1);

    NotifyEditorSelection({ hero });
    EXPECT_EQ(Stat("selectionEvents"), 1);
    EXPECT_EQ(Stat("selectionSize"), 1);
    NotifyEditorSelection({});
    EXPECT_EQ(Stat("selectionSize"), 0);

    const auto panels = manager.Extensions().Get<EditorPanelItem>("editor.panel");
    std::shared_ptr<EditorPanelItem> widgets;
    for (const auto& panel : panels) if (panel->title == "Demo widgets") widgets = panel;
    ASSERT_NE(widgets, nullptr);
    bool open = true;
    widgets->draw(&open);
    EXPECT_EQ(Stat("widgetDraws"), 1);
    EXPECT_EQ(Stat("tabItems"), 1);
    EXPECT_EQ(Stat("tableCells"), 2);
    EXPECT_EQ(Stat("pickedIndex"), 2);
    EXPECT_EQ(Stat("menuRuns"), 2);
    EXPECT_FLOAT_EQ(Export<float (*)(const char*)>("game_float")("contentWidth"), 123.0f);
    EXPECT_EQ(EditorFakes::Count("begin_tab_bar"), 1);
    EXPECT_EQ(EditorFakes::Count("end_table"), 1);

    std::string error;
    ASSERT_TRUE(pm().Disable(kId, true, &error)) << error;
    EXPECT_TRUE(manager.Extensions().Get<EditorMenuItem>("editor.menu").empty());
    EXPECT_TRUE(manager.Extensions().Get<EditorToolbarItem>("editor.toolbar").empty());
    EXPECT_TRUE(manager.Extensions().Get<EditorInspectorItem>("editor.inspector").empty());
    EXPECT_TRUE(manager.Extensions().Get<EditorGizmoItem>("editor.gizmo").empty());
    NotifyEditorSelection({});
    SetEditorUiBackend(nullptr);
    EXPECT_EQ(Rec()->errorCount, 0u);
}

namespace {
    class GamePhysicsTest : public GameScriptsTest {
    protected:
        void SetUp() override
        {
            GameScriptsTest::SetUp();
            physics.Init(glm::vec3(0.0f, -9.81f, 0.0f));
            context.physicsManager = &physics;
            context.collisionHost = &physics.Collision();
        }
        void TearDown() override
        {
            context.collisionHost = nullptr;
            actors.clear();
            world.reset();
            PluginManager::Get().ResetForTests();
            physics.Shutdown();
            context.physicsManager = nullptr;
            GameScriptsTest::TearDown();
        }

        std::shared_ptr<Objects::Actor> Body(const char* name, glm::vec3 position, glm::vec3 scale, JPH::EMotionType motion)
        {
            auto actor = NewActor(name);
            actor->transform->SetPosition(position);
            actor->transform->SetScale(scale);
            actor->AddComponent<Objects::Components::PhysicsBody>()->CreateBody(motion);
            actors.push_back(actor);
            return actor;
        }

        Physics::PhysicsManager physics;
        std::vector<std::shared_ptr<Objects::Actor>> actors;
    };
}

TEST_F(GamePhysicsTest, ScriptPushesBodiesCastsRays)
{
    Start();
    auto ground = Body("Ground", glm::vec3(0.0f, -0.5f, 0.0f), glm::vec3(40.0f, 1.0f, 40.0f), JPH::EMotionType::Static);
    auto ball = Body("Ball", glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f), JPH::EMotionType::Dynamic);
    ASSERT_NE(ball->AddComponentByName(Type("Ball")), nullptr);
    auto probe = NewActor("Probe");
    probe->transform->SetPosition(glm::vec3(10.0f, 5.0f, 10.0f));
    ASSERT_NE(probe->AddComponentByName(Type("Probe")), nullptr);

    world->Play();
    EXPECT_EQ(Stat("rayHits"), 1);
    EXPECT_NEAR(Export<float (*)(const char*)>("game_float")("rayDistance"), 5.0f, 0.05f);
    EXPECT_NEAR(Export<float (*)(const char*)>("game_float")("rayNormalY"), 1.0f, 0.01f);
    EXPECT_STREQ(Export<const char* (*)(const char*)>("game_text")("rayActor"), "Ground");

    for (int step = 0; step < 90; ++step) physics.StepSimulation(1.0f / 60.0f, false);
    EXPECT_GE(Stat("contactsAdded"), 1);
    EXPECT_NEAR(Export<float (*)(const char*)>("game_float")("contactNormalY"), -1.0f, 0.05f);
    EXPECT_GE(Export<float (*)(const char*)>("game_float")("contactPenetration"), 0.0f);
    EXPECT_STREQ(Export<const char* (*)(const char*)>("game_text")("contactOther"), "Ground");

    world->FixedTick();
    EXPECT_EQ(Stat("forced"), 1);

    const ShardHostApi* host = GetCHostApi();
    const void* table = nullptr;
    ASSERT_EQ(host->query_interface(ShardStr{ SHARD_IFACE_PHYSICS, std::strlen(SHARD_IFACE_PHYSICS) }, 1, 0, &table), SHARD_OK);
    const auto* api = static_cast<const ShardPhysicsApi*>(table);
    const ShardActor ballHandle = CAbi::ActorHandle(ball);
    const float velocity[3] = { 1.0f, 2.0f, 3.0f };
    float read[3] = {};
    ASSERT_EQ(api->set_velocity(ballHandle, velocity), SHARD_OK);
    ASSERT_EQ(api->get_velocity(ballHandle, read), SHARD_OK);
    EXPECT_NEAR(read[0], 1.0f, 1e-4f);
    EXPECT_NEAR(read[2], 3.0f, 1e-4f);
    const float impulse[3] = { 5000.0f, 0.0f, 0.0f };
    ASSERT_EQ(api->add_impulse(ballHandle, impulse), SHARD_OK);
    ASSERT_EQ(api->get_velocity(ballHandle, read), SHARD_OK);
    EXPECT_GT(read[0], 1.5f);
    ASSERT_EQ(api->get_gravity(ballHandle, read), SHARD_OK);
    EXPECT_NEAR(read[1], -9.81f, 1e-3f);
    EXPECT_EQ(api->get_velocity(CAbi::ActorHandle(probe), read), SHARD_E_NOT_FOUND);
    const float nonsense[3] = { NAN, 0.0f, 0.0f };
    EXPECT_EQ(api->set_velocity(ballHandle, nonsense), SHARD_E_INVALID_ARG);

    ShardRayHit hit{};
    hit.structSize = sizeof(hit);
    const float above[3] = { 0.0f, 10.0f, 0.0f };
    const float down[3] = { 0.0f, -1.0f, 0.0f };
    ASSERT_EQ(api->raycast(above, down, 100.0f, SHARD_LAYER_ALL, 0, &hit), SHARD_OK);
    EXPECT_EQ(hit.actor, ballHandle);
    ASSERT_EQ(api->raycast(above, down, 100.0f, SHARD_LAYER_ALL, ballHandle, &hit), SHARD_OK);
    EXPECT_EQ(hit.actor, CAbi::ActorHandle(ground));
    EXPECT_EQ(api->raycast(above, down, 1.0f, SHARD_LAYER_ALL, 0, &hit), SHARD_E_NOT_FOUND);
    EXPECT_EQ(api->raycast(above, down, 100.0f, SHARD_LAYER_STATIC, ballHandle, &hit), SHARD_OK);
    const float nowhere[3] = { 0.0f, 0.0f, 0.0f };
    EXPECT_EQ(api->raycast(above, nowhere, 100.0f, SHARD_LAYER_ALL, 0, &hit), SHARD_E_INVALID_ARG);
    EXPECT_EQ(Rec()->errorCount, 0u);
}

namespace {
    class ExampleGameTest : public GamePhysicsTest {
    protected:
        void StartGame()
        {
            Rendering::RegisterRenderingModule();
            Physics::RegisterPhysicsModule();
            config.pluginPaths.clear();
            config.pluginPaths.push_back(SHARD_GAME_PLUGIN_DIR);
            std::string error;
            ASSERT_TRUE(pm().Startup(config, &error)) << error;
            PluginRecord* game = pm().Find("game");
            ASSERT_NE(game, nullptr);
            ASSERT_EQ(game->state, PluginState::Initialized) << game->error;
            pm().OnEngineSystemsReady(&context, &scheduler, &events);
            pm().OnEngineInitialized();
            ASSERT_EQ(game->state, PluginState::Enabled) << game->error;
            world = std::make_unique<Worlds::World>("w", Filesystem::Path("w.world"));
        }
    };
}

TEST_F(ExampleGameTest, CharacterWalksToLook)
{
    StartGame();
    auto player = NewActor("Player");
    auto character = player->AddComponentByName("game.Character");
    ASSERT_NE(character, nullptr);
    EXPECT_EQ(character->Serialize()["speed"].get<float>(), 30.0f);
    world->Play();
    EXPECT_EQ(context.input.cursorMode, Core::Platform::CursorVisibility::Disabled);

    context.input.down.insert(Input::Key::W);
    context.time.Advance(0.1f);
    world->Tick();
    EXPECT_NEAR(player->transform->GetPosition().z, -3.0f, 1e-4f);
    context.input.down.clear();
    context.input.down.insert(Input::Key::D);
    world->Tick();
    EXPECT_NEAR(player->transform->GetPosition().x, 3.0f, 1e-4f);
    EXPECT_EQ(pm().Find("game")->errorCount, 0u);
}

TEST_F(ExampleGameTest, GunFiresBullet)
{
    StartGame();
    auto holder = NewActor("Gun");
    auto gun = holder->AddComponentByName("game.Gun");
    ASSERT_NE(gun, nullptr);
    gun->Deserialize(json::parse(R"({"active":true,"gunShotIntensity":20.0,"bulletLifetime":1.0})"));
    world->Play();

    context.input.mousePressed.insert(Input::MouseButton::Left);
    context.time.Advance(0.1f);
    world->Tick();
    context.input.mousePressed.clear();

    std::shared_ptr<Objects::Actor> bullet;
    for (auto& [id, actor] : world->GetRootActors()) if (actor->GetName() == "Bullet") bullet = actor;
    ASSERT_NE(bullet, nullptr);
    auto body = bullet->GetComponent<Objects::Components::PhysicsBody>();
    ASSERT_NE(body, nullptr);
    EXPECT_FALSE(body->GetBodyID().IsInvalid());
    const glm::vec3 velocity = body->GetLinearVelocity();
    EXPECT_NEAR(velocity.z, -20.0f, 1e-3f);
    EXPECT_NEAR(bullet->transform->GetPosition().z, -1.0f, 1e-4f);

    for (int i = 0; i < 12; ++i) { context.time.Advance(0.1f); world->Tick(); }
    EXPECT_FALSE(Alive(bullet));
    EXPECT_EQ(pm().Find("game")->errorCount, 0u);
}

TEST_F(ExampleGameTest, KickerIsDeterministic)
{
    StartGame();
    auto ball = Body("Ball", glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(1.0f), JPH::EMotionType::Dynamic);
    auto kicker = ball->AddComponentByName("game.RandomKicker");
    ASSERT_NE(kicker, nullptr);
    kicker->Deserialize(json::parse(R"({"active":true,"interval":1,"strength":1000.0})"));
    world->Play();
    auto body = ball->GetComponent<Objects::Components::PhysicsBody>();
    ASSERT_NE(body, nullptr);

    world->Tick();
    const glm::vec3 first = body->GetLinearVelocity();
    EXPECT_GT(glm::length(first), 0.1f);

    Core::Random expected = context.MakeRandomStream("game/RandomKicker/Ball");
    const glm::vec3 direction = expected.OnUnitSphere();
    EXPECT_GT(glm::dot(glm::normalize(first), direction), 0.999f);
    EXPECT_EQ(pm().Find("game")->errorCount, 0u);
}

TEST_F(GameScriptsTest, FieldsDeclaredInClass)
{
    Start();
    auto actor = NewActor("Subject");
    auto declared = actor->AddComponentByName(Type("Declared"));
    ASSERT_NE(declared, nullptr);

    const ClassDescriptor* descriptor = declared->GetDescriptor();
    ASSERT_NE(descriptor, nullptr);
    std::vector<std::string> names;
    const FieldInfo* power = nullptr;
    const FieldInfo* ammo = nullptr;
    for (const FieldInfo* field : descriptor->fields) {
        names.push_back(field->name);
        if (names.back() == "power") power = field;
        if (names.back() == "ammo") ammo = field;
    }
    EXPECT_EQ(names, (std::vector<std::string>{ "power", "ammo", "aim", "label" }));
    ASSERT_NE(power, nullptr);
    EXPECT_FLOAT_EQ(power->min, 0.0f);
    EXPECT_FLOAT_EQ(power->max, 10.0f);
    EXPECT_EQ(std::string(power->tooltip ? power->tooltip : ""), "how hard it hits");
    ASSERT_NE(ammo, nullptr);
    EXPECT_TRUE(ammo->flags & ReadOnly);

    const ordered_json saved = declared->Serialize();
    EXPECT_FLOAT_EQ(saved["power"].get<float>(), 3.0f);
    EXPECT_FLOAT_EQ(saved["aim"]["z"].get<float>(), -1.0f);
    EXPECT_EQ(saved["label"].get<std::string>(), "declared");
    EXPECT_FALSE(saved.contains("ammo"));
    EXPECT_FALSE(saved.contains("secret"));
    EXPECT_FALSE(saved.contains("plain"));

    declared->Deserialize(json::parse(R"({"active":true,"power":7.0,"aim":{"x":1,"y":2,"z":3},"label":"changed"})"));
    auto copy = actor->Clone();
    ASSERT_NE(copy, nullptr);
    const ordered_json copied = copy->GetComponents()[1]->Serialize();
    EXPECT_FLOAT_EQ(copied["power"].get<float>(), 7.0f);
    EXPECT_FLOAT_EQ(copied["aim"]["y"].get<float>(), 2.0f);
    EXPECT_EQ(copied["label"].get<std::string>(), "changed");
    EXPECT_EQ(Rec()->errorCount, 0u);
}

namespace {
    class TypedComponentsTest : public GamePhysicsTest {
    protected:
        void StartWithEngineComponents()
        {
            Rendering::RegisterRenderingModule();
            Physics::RegisterPhysicsModule();
            Audio::RegisterAudioModule();
            Start();
        }

        std::shared_ptr<Objects::Actor> Root(const char* name)
        {
            for (auto& [id, actor] : world->GetRootActors()) if (actor->GetName() == name) return actor;
            return nullptr;
        }

        static ordered_json Saved(const std::shared_ptr<Objects::Actor>& actor, const char* type)
        {
            for (const auto& component : actor->GetComponents()) {
                const ordered_json saved = component->Serialize();
                if (saved.value("type", std::string()) == type) return saved;
            }
            return ordered_json();
        }

        const ShardActorsApi* Actors()
        {
            const void* table = nullptr;
            const char* id = SHARD_IFACE_ACTORS;
            EXPECT_EQ(GetCHostApi()->query_interface(ShardStr{ id, std::strlen(id) }, 1, 1, &table), SHARD_OK);
            return static_cast<const ShardActorsApi*>(table);
        }

        static ShardStr S(const std::string& text) { return ShardStr{ text.data(), text.size() }; }
    };
}

TEST_F(TypedComponentsTest, ScriptSetsComponentFields)
{
    StartWithEngineComponents();
    auto builder = NewActor("Builder");
    ASSERT_NE(builder->AddComponentByName(Type("Builder")), nullptr);
    world->Play();
    EXPECT_EQ(Rec()->errorCount, 0u);

    auto built = Root("Built");
    ASSERT_NE(built, nullptr);

    const ordered_json light = Saved(built, "light");
    ASSERT_FALSE(light.is_null());
    EXPECT_EQ(light["lightType"].get<std::string>(), "Spot");
    EXPECT_FLOAT_EQ(light["intensity"].get<float>(), 7.5f);
    EXPECT_FLOAT_EQ(light["color"]["b"].get<float>(), 1.0f);
    EXPECT_FLOAT_EQ(light["color"]["r"].get<float>(), 0.25f);
    EXPECT_NEAR(light["innerCutoff"].get<float>(), 10.0f, 1e-3f);
    EXPECT_NEAR(light["outerCutoff"].get<float>(), 30.0f, 1e-3f);
    EXPECT_FALSE(light["castShadows"].get<bool>());
    EXPECT_FLOAT_EQ(Export<float (*)(const char*)>("game_float")("lightIntensity"), 7.5f);

    const ordered_json model = Saved(built, "model");
    ASSERT_FALSE(model.is_null());
    EXPECT_FALSE(model["staticLighting"].get<bool>());
    EXPECT_EQ(model["lightmapResolution"].get<int>(), 256);

    EXPECT_EQ(Stat("shapeCount"), 2);
    EXPECT_EQ(Stat("shapeCountAfterRemove"), 1);
    EXPECT_EQ(Stat("velocitySet"), 1);
    auto body = built->GetComponent<Objects::Components::PhysicsBody>();
    ASSERT_NE(body, nullptr);
    EXPECT_EQ(body->GetShapeCount(), 1u);
    EXPECT_EQ(body->GetShapeType(0), Physics::PhysicsShape::SPHERE);
    EXPECT_FLOAT_EQ(body->GetShapeParams<Objects::Components::SphereParams>(0).radius, 0.25f);
    EXPECT_EQ(body->GetMotionType(), JPH::EMotionType::Dynamic);
    EXPECT_FALSE(body->GetBodyID().IsInvalid());
    const glm::vec3 velocity = body->GetLinearVelocity();
    EXPECT_NEAR(velocity.x, 1.0f, 1e-4f);
    EXPECT_NEAR(velocity.y, 2.0f, 1e-4f);
    EXPECT_NEAR(velocity.z, 3.0f, 1e-4f);
    EXPECT_NEAR(body->GetFriction(), 0.5f, 1e-5f);
    EXPECT_NEAR(body->GetMass(), 12.0f, 1e-3f);

    EXPECT_EQ(Stat("typedRefused"), 2);
    EXPECT_EQ(Stat("noListener"), 1);
    EXPECT_EQ(Stat("hasListener"), 1);
    EXPECT_NEAR(Export<float (*)(const char*)>("game_float")("listenerDoppler"), 2.5f, 1e-4f);
    EXPECT_EQ(Stat("hasListenerAfterRemove"), 0);
    EXPECT_EQ(Rec()->errorCount, 0u);
}

TEST_F(TypedComponentsTest, FieldFunctionsByPath)
{
    StartWithEngineComponents();
    auto actor = NewActor("Subject");
    ASSERT_NE(actor->AddComponentByName("physics_body"), nullptr);
    ASSERT_NE(actor->AddComponentByName("light"), nullptr);
    const ShardActorsApi* api = Actors();
    ASSERT_NE(api, nullptr);
    const ShardActor handle = CAbi::ActorHandle(actor);
    auto read = [&](const char* type, const char* path) {
        std::string out;
        char buffer[512] = {};
        uint64_t size = 0;
        if (api->get_component_field(handle, S(type), S(path), buffer, sizeof(buffer), &size) == SHARD_OK) out.assign(buffer, size_t(size));
        return out;
    };

    EXPECT_EQ(api->set_component_field(handle, S("light"), S("intensity"), S("2.5")), SHARD_OK);
    EXPECT_EQ(read("light", "intensity"), "2.5");
    EXPECT_EQ(api->set_component_field(handle, S("light"), S("lightType"), S("\"Point\"")), SHARD_OK);
    EXPECT_EQ(read("light", "lightType"), "\"Point\"");
    EXPECT_EQ(api->set_component_field(handle, S("light"), S("color"), S("{\"r\":0.5,\"g\":0.25,\"b\":1}")), SHARD_OK);
    EXPECT_EQ(read("light", "color/g"), "0.25");

    EXPECT_EQ(api->set_component_field(handle, S("light"), S("intensity"), S("\"bright\"")), SHARD_E_INVALID_ARG);
    EXPECT_EQ(api->set_component_field(handle, S("light"), S("lightType"), S("\"Laser\"")), SHARD_E_INVALID_ARG);
    EXPECT_EQ(api->set_component_field(handle, S("light"), S("intensity"), S("{not json")), SHARD_E_INVALID_ARG);
    EXPECT_EQ(api->set_component_field(handle, S("light"), S("nosuchfield"), S("1")), SHARD_E_NOT_FOUND);
    EXPECT_EQ(api->set_component_field(handle, S("audio_listener"), S("dopplerFactor"), S("2")), SHARD_E_NOT_FOUND);
    EXPECT_EQ(api->set_component_field(handle, S("light"), S(""), S("1")), SHARD_E_INVALID_ARG);
    EXPECT_EQ(read("light", "intensity"), "2.5");
    EXPECT_EQ(read("light", "nosuchfield"), "");

    EXPECT_EQ(read("light", "active"), "true");
    EXPECT_EQ(api->set_component_field(handle, S("light"), S("active"), S("false")), SHARD_OK);
    EXPECT_EQ(read("light", "active"), "false");

    EXPECT_EQ(api->set_component_field(handle, S("physics_body"), S("shapes/-"),
        S("{\"shape\":\"sphere\",\"params\":{\"radius\":2}}")), SHARD_OK);
    EXPECT_EQ(read("physics_body", "shapes/1/shape"), "\"sphere\"");
    EXPECT_EQ(api->set_component_field(handle, S("physics_body"), S("shapes/1/params/radius"), S("3")), SHARD_OK);
    EXPECT_EQ(read("physics_body", "shapes/1/params/radius"), "3.0");
    EXPECT_EQ(api->set_component_field(handle, S("physics_body"), S("shapes/9/params/radius"), S("3")), SHARD_E_NOT_FOUND);
    EXPECT_EQ(api->erase_component_field(handle, S("physics_body"), S("shapes/1")), SHARD_OK);
    EXPECT_EQ(read("physics_body", "shapes/1"), "");
    EXPECT_EQ(api->erase_component_field(handle, S("physics_body"), S("shapes/1")), SHARD_E_NOT_FOUND);
    EXPECT_EQ(api->erase_component_field(handle, S("physics_body"), S("friction")), SHARD_E_INVALID_ARG);

    const ShardActor gone = handle;
    actor->Destroy();
    EXPECT_EQ(api->set_component_field(gone, S("light"), S("intensity"), S("1")), SHARD_E_STALE_HANDLE);
}

TEST_F(GamePhysicsTest, ScriptRunsInEditMode)
{
    Start();
    auto actor = NewActor("Probe");
    auto script = actor->AddComponentByName(Type("PlatformProbe"));
    ASSERT_NE(script, nullptr);
    auto stat = Export<double (*)(const char*)>("plat_stat");
    EXPECT_EQ(stat("editTicks"), -1000.0);

    world->EditTick();
    world->EditTick();
    EXPECT_EQ(stat("editTicks"), 2.0);
    world->Play();
    world->Stop();

    EXPECT_TRUE(script->ApplyField("speed", 4.0));
    EXPECT_EQ(stat("fieldChanges"), 1.0);
    EXPECT_EQ(stat("lastField"), 1.0);
    EXPECT_TRUE(script->ApplyField("level", 9));
    EXPECT_EQ(stat("lastField"), 0.0);
    EXPECT_EQ(Rec()->errorCount, 0u);
}

TEST_F(GamePhysicsTest, NewInterfacesViaSdk)
{
    Start();
    auto ground = Body("Ground", glm::vec3(0.0f, -0.5f, 0.0f), glm::vec3(40.0f, 1.0f, 40.0f), JPH::EMotionType::Static);
    auto actor = NewActor("Probe");
    auto script = actor->AddComponentByName(Type("PlatformProbe"));
    ASSERT_NE(script, nullptr);
    script->Deserialize(json::parse(R"({"active":true,"level":8})"));
    auto stat = Export<double (*)(const char*)>("plat_stat");

    world->Play();
    EXPECT_EQ(stat("level"), 8.0);
    EXPECT_EQ(stat("fieldLevel"), 0.0);
    EXPECT_EQ(stat("fieldSpeed"), 1.0);
    EXPECT_EQ(stat("fieldNone"), -1.0);

    EXPECT_GE(stat("workers"), 1.0);
    EXPECT_EQ(stat("jobRan"), 42.0);
    EXPECT_EQ(stat("parallelSum"), 332833500.0);
    EXPECT_EQ(stat("asyncCount"), 500.0);
    EXPECT_EQ(stat("postedToMain"), -1000.0);
    pm().BeginFrame(1);
    EXPECT_EQ(stat("postedToMain"), 1.0);
    pm().EndFrame(1);

    EXPECT_NEAR(stat("fixedDt"), 1.0 / 60.0, 1e-6);
    EXPECT_EQ(stat("timeScale"), 1.0);
    EXPECT_EQ(stat("hashStable"), 1.0);

    EXPECT_EQ(stat("reflectSum"), 3.5);
    EXPECT_EQ(stat("reflectMissing"), 0.0);
    EXPECT_EQ(stat("reflectListed"), 1.0);
    EXPECT_GE(stat("reflectComponents"), 1.0);
    EXPECT_EQ(stat("reflectDuplicate"), 1.0);

    EXPECT_GT(stat("udpPort"), 0.0);
    EXPECT_EQ(stat("udpDatagrams"), 1.0);
    EXPECT_STREQ(Export<const char* (*)()>("plat_text")(), "ping");
    EXPECT_EQ(stat("udpClosed"), 1.0);
    EXPECT_EQ(stat("tcpAccepted"), 1.0);
    EXPECT_EQ(stat("tcpConnected"), 1.0);
    EXPECT_EQ(stat("tcpToServer"), 1.0);
    EXPECT_EQ(stat("tcpToClient"), 1.0);
    EXPECT_EQ(stat("tcpServerSawClose"), 1.0);

    EXPECT_EQ(stat("assetResolved"), 0.0);
    EXPECT_EQ(stat("assetExists"), 0.0);
    EXPECT_EQ(stat("assetInfo"), 0.0);
    EXPECT_EQ(stat("assetMesh"), 0.0);
    EXPECT_EQ(stat("assetPathOf"), 0.0);

    EXPECT_EQ(stat("commandOk"), 1.0);
    EXPECT_EQ(stat("commandFound"), 1.0);
    EXPECT_EQ(stat("commandRefused"), 1.0);
    EXPECT_EQ(stat("commandMissing"), 1.0);
    EXPECT_EQ(stat("commandOutput"), 1.0);
    EXPECT_EQ(stat("undoPushed"), 0.0);

    EXPECT_EQ(stat("stableId"), 1.0);
    EXPECT_EQ(stat("stableRoundTrip"), 1.0);
    EXPECT_EQ(stat("inSphere"), 2.0);
    EXPECT_EQ(stat("inBox"), 2.0);

    EXPECT_EQ(stat("rayAll"), 1.0);
    EXPECT_NEAR(stat("rayAllDistance"), 5.0, 0.05);
    EXPECT_EQ(stat("rayAllActor"), 1.0);
    EXPECT_GE(stat("overlapSphere"), 1.0);
    EXPECT_EQ(stat("overlapFar"), 0.0);
    EXPECT_EQ(stat("sweep"), 1.0);
    EXPECT_NEAR(stat("sweepDistance"), 4.5, 0.1);
    EXPECT_EQ(stat("rayCollidersOnly"), 0.0);
    EXPECT_EQ(stat("colliderMade"), 1.0);
    EXPECT_EQ(stat("colliderPose"), 1.0);
    physics.StepSimulation(1.0f / 60.0f, false);
    pm().BeginFrame(2);
    physics.StepSimulation(1.0f / 60.0f, false);
    pm().EndFrame(2);
    auto rayCollider = Export<int (*)()>("plat_ray_collider");
    EXPECT_EQ(rayCollider(), 1);
    EXPECT_NEAR(stat("colliderDistance"), 7.0, 0.05);
    EXPECT_EQ(stat("colliderUserData"), 77.0);
    EXPECT_EQ(stat("colliderHandle"), 1.0);
    EXPECT_EQ(stat("colliderHasActor"), 0.0);
    Export<void (*)()>("plat_release_collider")();
    physics.StepSimulation(1.0f / 60.0f, false);
    EXPECT_EQ(rayCollider(), 0);

    EXPECT_EQ(stat("meshVertices"), 4.0);
    EXPECT_EQ(stat("meshIndices"), 6.0);
    EXPECT_EQ(stat("meshCreated"), 1.0);
    EXPECT_EQ(stat("textureCreated"), 1.0);
    EXPECT_EQ(stat("textureWidth"), 2.0);
    EXPECT_EQ(stat("debugEnabled"), 0.0);
    EXPECT_EQ(Rec()->errorCount, 0u);
}

TEST_F(GamePhysicsTest, ComponentJoinEditLeave)
{
    Start();
    auto actor = NewActor("Lamp");
    auto stat = Export<double (*)(const char*)>("plat_stat");
    auto beacon = actor->AddComponentByName(Type("Beacon"));
    ASSERT_NE(beacon, nullptr);
    EXPECT_EQ(stat("beaconAdded"), 1.0);
    EXPECT_EQ(stat("beaconActorOk"), 1.0);
    EXPECT_EQ(stat("beaconRemoved"), -1000.0);

    EXPECT_TRUE(beacon->ApplyField("power", 7));
    EXPECT_EQ(stat("beaconChanged"), 1.0);
    EXPECT_EQ(stat("beaconField"), 0.0);
    EXPECT_EQ(stat("beaconPowerChanged"), 7.0);

    actor->RemoveComponent(beacon);
    EXPECT_EQ(stat("beaconRemoved"), 1.0);
    EXPECT_EQ(stat("beaconPowerAtRemoval"), 7.0);
    EXPECT_EQ(Rec()->errorCount, 0u);
}

namespace {
    struct Undoable {
        std::string label;
        std::function<void()> undo, redo;
        bool changesWorld = false;
    };
    std::vector<Undoable>& Undos()
    {
        static std::vector<Undoable> undos;
        return undos;
    }
}

TEST_F(GamePhysicsTest, EditorKeepsPluginAdditions)
{
    Undos().clear();
    static const EditorUiBackend backend = [] {
        EditorUiBackend b = *EditorFakes::Backend();
        b.pushUndo = [](const std::string& label, std::function<void()> undo, std::function<void()> redo, bool changesWorld) { Undos().push_back({ label, std::move(undo), std::move(redo), changesWorld }); };
        return b;
    }();
    SetEditorUiBackend(&backend);
    Start();
    auto stat = Export<double (*)(const char*)>("plat_stat");

    const auto openers = pm().Extensions().Get<EditorAssetOpenerItem>("editor.assetopener");
    ASSERT_EQ(openers.size(), 1u);
    EXPECT_EQ(openers[0]->extension, ".beacon");
    openers[0]->open("levels/lamp.beacon");
    EXPECT_EQ(stat("opened"), 1.0);
    EXPECT_STREQ(Export<const char* (*)()>("plat_text")(), "levels/lamp.beacon");
    const auto templates = pm().Extensions().Get<EditorAssetTemplateItem>("editor.assettemplate");
    ASSERT_EQ(templates.size(), 1u);
    EXPECT_EQ(templates[0]->label, "Beacon");
    EXPECT_EQ(templates[0]->defaultName, "new_beacon.beacon");
    EXPECT_EQ(templates[0]->bytes, "{\"power\":3}");

    auto actor = NewActor("Probe");
    ASSERT_NE(actor->AddComponentByName(Type("PlatformProbe")), nullptr);
    world->Play();
    EXPECT_EQ(stat("undoPushed"), 1.0);
    ASSERT_EQ(Undos().size(), 1u);
    EXPECT_EQ(Undos()[0].label, "probe edit");
    EXPECT_TRUE(Undos()[0].changesWorld);

    const auto documents = pm().Extensions().Get<EditorAssetEditorItem>("editor.asseteditor");
    ASSERT_EQ(documents.size(), 1u);
    documents[0]->onOpen("docs/a.probedoc");
    ASSERT_EQ(Undos().size(), 2u);
    EXPECT_EQ(Undos()[1].label, "document edit");
    EXPECT_FALSE(Undos()[1].changesWorld);

    // The panels give the object id of the actor under the drop, the plugin gets a handle
    const auto drops = pm().Extensions().Get<EditorDropHandlerItem>("editor.drophandler");
    ASSERT_EQ(drops.size(), 1u);
    EditorDropEvent drop;
    drop.slot = 1;
    drop.targetObject = actor->GetID().GetAsInt();
    drop.assets = { "a.probedrop" };
    EXPECT_TRUE(drops[0]->handle(drop));
    EXPECT_EQ(stat("dropHasTarget"), 1.0);
    EXPECT_EQ(stat("dropOnProbe"), 1.0);
    drop.targetObject = 0;
    EXPECT_TRUE(drops[0]->handle(drop));
    EXPECT_EQ(stat("dropHasTarget"), 0.0);

    // A viewport tool : the editor owns which one is active, the plugin only hears about it and gets the input of the frames it is active
    const auto tools = pm().Extensions().Get<EditorViewportToolItem>("editor.viewporttool");
    ASSERT_EQ(tools.size(), 1u);
    EXPECT_EQ(tools[0]->name, "Probe Brush");
    EXPECT_FALSE(tools[0]->active);
    ShardViewportInput frame{};
    frame.structSize = sizeof(frame);
    frame.hovered = 1;
    frame.ray_origin[0] = 6378137.25;   // a planet-sized coordinate must survive the trip
    frame.ray_direction[2] = -1.0f;
    frame.scroll = 2.0f;
    frame.buttons = SHARD_VIEWPORT_BUTTON_LEFT;
    frame.modifiers = SHARD_VIEWPORT_MOD_SHIFT;
    EXPECT_TRUE(tools[0]->input(frame));
    EXPECT_EQ(stat("toolRayOriginX"), 6378137.25);
    EXPECT_EQ(stat("toolRayDirZ"), -1.0);
    EXPECT_EQ(stat("toolScroll"), 2.0);
    EXPECT_EQ(stat("toolLeftHeld"), 1.0);
    EXPECT_EQ(stat("toolShift"), 1.0);
    frame.buttons = 0;
    EXPECT_FALSE(tools[0]->input(frame));   // no stroke : the editor may select with this click
    tools[0]->onActive(true);
    EXPECT_EQ(stat("toolActive"), 1.0);
    tools[0]->onActive(false);
    EXPECT_EQ(stat("toolActive"), 0.0);
    tools[0]->draw(nullptr, frame);
    EXPECT_EQ(stat("toolDraws"), 1.0);

    Undos()[0].undo();
    EXPECT_EQ(stat("undone"), 1.0);
    Undos()[0].redo();
    EXPECT_EQ(stat("redone"), 1.0);

    const Undoable kept = Undos()[0];
    std::string error;
    ASSERT_TRUE(pm().Disable(kId, true, &error)) << error;
    kept.undo();
    kept.redo();
    EXPECT_TRUE(pm().Extensions().Get<EditorAssetOpenerItem>("editor.assetopener").empty());
    Undos().clear();
    SetEditorUiBackend(nullptr);
}

namespace {
    Collision::Profile CollisionProfile(const char* name, const char* identity, std::initializer_list<std::pair<const char*, Collision::Response>> rules, Collision::Mode mode = Collision::Mode::Solid)
    {
        Collision::Profile p;
        p.name = name;
        p.identity.Add(Core::Tag::Request(identity));
        for (const auto& [text, response] : rules) p.rules.push_back({ Core::TagQuery::Parse(text), response });
        p.defaultResponse = Collision::Response::Ignore;
        p.mode = mode;
        return p;
    }
}

TEST_F(GamePhysicsTest, ScriptsReceiveTheCollisionEventsTheyName)
{
    Core::TagRegistry::Get().Clear();
    Core::TagRegistry::Get().SetDeclarations(Core::TagSource::Project, "", { { "Hero", "" }, { "Floor", "" }, { "Trigger", "" } });
    Collision::ProfileRegistry::Get().Clear();
    Collision::ProfileRegistry::Get().SetCollisionRoots(Collision::Source::Project, "", { "Hero", "Floor", "Trigger" });
    using R = Collision::Response;
    Collision::ProfileRegistry::Get().Declare(Collision::Source::Project, "", CollisionProfile("Hero", "Hero", { { "Floor", R::Block }, { "Trigger", R::Overlap } }));
    Collision::ProfileRegistry::Get().Declare(Collision::Source::Project, "", CollisionProfile("Floor", "Floor", { { "Hero", R::Block } }));
    Collision::ProfileRegistry::Get().Declare(Collision::Source::Project, "", CollisionProfile("Zone", "Trigger", { { "Hero", R::Overlap } }, Collision::Mode::Sensor));
    Start();

    auto Spawn = [&](const char* name, const char* profile, glm::vec3 position, glm::vec3 scale, JPH::EMotionType motion) {
        auto actor = NewActor(name);
        actor->transform->SetPosition(position);
        actor->transform->SetScale(scale);
        auto body = actor->AddComponent<Objects::Components::PhysicsBody>();
        body->collisionProfile = profile;
        body->CreateBody(motion);
        actors.push_back(actor);
        return actor;
    };

    Spawn("Ground", "Floor", glm::vec3(0.0f, -0.5f, 0.0f), glm::vec3(40.0f, 1.0f, 40.0f), JPH::EMotionType::Static);
    auto zone = Spawn("Zone", "Zone", glm::vec3(0.0f, 5.0f, 0.0f), glm::vec3(4.0f, 2.0f, 4.0f), JPH::EMotionType::Static);
    auto hero = Spawn("Hero", "Hero", glm::vec3(0.0f, 9.0f, 0.0f), glm::vec3(1.0f), JPH::EMotionType::Dynamic);
    ASSERT_NE(zone->AddComponentByName(Type("Zone")), nullptr);
    ASSERT_NE(hero->AddComponentByName(Type("Faller")), nullptr);
    ASSERT_NE(hero->AddComponentByName(Type("Quiet")), nullptr);

    world->Play();
    EXPECT_EQ(Stat("overlapBegins"), 0);
    for (int step = 0; step < 240; ++step) physics.StepSimulation(1.0f / 60.0f, false);

    EXPECT_EQ(Stat("overlapBegins"), 1);
    EXPECT_EQ(Stat("overlapEnds"), 1);
    EXPECT_EQ(Stat("overlapCause"), 1);
    EXPECT_EQ(Stat("overlapCount"), 1);
    EXPECT_STREQ(Export<const char* (*)(const char*)>("game_text")("overlapOther"), "Hero");
    EXPECT_GE(Stat("hits"), 1);
    EXPECT_GT(Export<float (*)(const char*)>("game_float")("hitSpeed"), 3.0f);
    EXPECT_GT(Export<float (*)(const char*)>("game_float")("hitNormalY"), 0.5f);
    EXPECT_EQ(Stat("zoneHits"), 0);
    EXPECT_EQ(Stat("fallerOverlaps"), 0);
    EXPECT_EQ(Stat("quietEvents"), 0);
    EXPECT_EQ(Rec()->errorCount, 0u);
}

TEST_F(GamePhysicsTest, CollisionInterfacePollsEventsExplainsAndQueriesAsAProfile)
{
    Core::TagRegistry::Get().Clear();
    Core::TagRegistry::Get().SetDeclarations(Core::TagSource::Project, "", { { "Hero", "" }, { "Floor", "" }, { "Shot", "" } });
    Collision::ProfileRegistry::Get().Clear();
    Collision::ProfileRegistry::Get().SetCollisionRoots(Collision::Source::Project, "", { "Hero", "Floor", "Shot" });
    using R = Collision::Response;
    Collision::ProfileRegistry::Get().Declare(Collision::Source::Project, "", CollisionProfile("Hero", "Hero", { { "Floor", R::Block } }));
    Collision::ProfileRegistry::Get().Declare(Collision::Source::Project, "", CollisionProfile("Floor", "Floor", { { "Hero | Shot", R::Block } }));
    Collision::ProfileRegistry::Get().Declare(Collision::Source::Project, "", CollisionProfile("Shot", "Shot", { { "Hero", R::Block } }));
    Start();

    auto ground = NewActor("Ground");
    ground->transform->SetPosition(glm::vec3(0.0f, -0.5f, 0.0f));
    ground->transform->SetScale(glm::vec3(40.0f, 1.0f, 40.0f));
    auto groundBody = ground->AddComponent<Objects::Components::PhysicsBody>();
    groundBody->collisionProfile = "Floor";
    groundBody->CreateBody(JPH::EMotionType::Static);
    auto wall = NewActor("Wall");
    wall->transform->SetPosition(glm::vec3(0.0f, 2.0f, 0.0f));
    auto wallBody = wall->AddComponent<Objects::Components::PhysicsBody>();
    wallBody->collisionProfile = "Hero";
    wallBody->CreateBody(JPH::EMotionType::Static);
    auto hero = NewActor("Hero");
    hero->transform->SetPosition(glm::vec3(8.0f, 3.0f, 0.0f));
    auto heroBody = hero->AddComponent<Objects::Components::PhysicsBody>();
    heroBody->collisionProfile = "Hero";
    heroBody->CreateBody(JPH::EMotionType::Dynamic);
    actors = { ground, wall, hero };

    const ShardHostApi* host = GetCHostApi();
    const void* table = nullptr;
    ASSERT_EQ(host->query_interface(ShardStr{ SHARD_IFACE_COLLISION, std::strlen(SHARD_IFACE_COLLISION) }, 1, 0, &table), SHARD_OK);
    const auto* api = static_cast<const ShardCollisionApi*>(table);
    ASSERT_EQ(host->query_interface(ShardStr{ SHARD_IFACE_PHYSICS, std::strlen(SHARD_IFACE_PHYSICS) }, 1, 0, &table), SHARD_OK);
    const auto* physicsApi = static_cast<const ShardPhysicsApi*>(table);
    const ShardPluginCtx ctx = ShardPluginCtx(Rec()->owner);
    ASSERT_NE(ctx, 0u);
    const ShardActor heroHandle = CAbi::ActorHandle(hero);
    const ShardActor groundHandle = CAbi::ActorHandle(ground);

    ShardCollisionSub sub = 0;
    ASSERT_EQ(api->subscribe(ctx, heroHandle, SHARD_COLLISION_HIT, ShardStr{ nullptr, 0 }, 0.0f, 0u, &sub), SHARD_OK);
    ASSERT_NE(sub, 0u);
    ASSERT_EQ(api->subscribe(ctx, heroHandle, 0u, ShardStr{ nullptr, 0 }, 0.0f, 0u, &sub), SHARD_E_INVALID_ARG);
    ASSERT_EQ(api->subscribe(ctx, heroHandle, SHARD_COLLISION_HIT, ShardStr{ "Hero &", 6 }, 0.0f, 0u, &sub), SHARD_E_INVALID_ARG);
    ASSERT_EQ(api->subscribe(ctx, heroHandle, SHARD_COLLISION_HIT, ShardStr{ nullptr, 0 }, 0.0f, 0u, &sub), SHARD_OK);

    for (int step = 0; step < 120; ++step) physics.StepSimulation(1.0f / 60.0f, false);

    ShardCollisionEvent events[8];
    for (ShardCollisionEvent& e : events) e.structSize = sizeof(ShardCollisionEvent);
    uint32_t count = 0;
    ASSERT_EQ(api->poll_events(ctx, sub, events, 8, &count), SHARD_OK);
    ASSERT_GE(count, 1u);
    EXPECT_EQ(events[0].kind, uint32_t(SHARD_COLLISION_HIT));
    EXPECT_EQ(events[0].self, heroHandle);
    EXPECT_EQ(events[0].other, groundHandle);
    EXPECT_GT(events[0].impactSpeed, 3.0f);
    ASSERT_EQ(api->poll_events(ctx, sub, events, 8, &count), SHARD_OK);
    EXPECT_EQ(count, 0u);
    EXPECT_EQ(api->poll_events(ctx, sub + 1000, events, 8, &count), SHARD_E_NOT_FOUND);

    uint64_t size = 0;
    ASSERT_EQ(api->explain(ctx, heroHandle, groundHandle, nullptr, 0, &size), SHARD_OK);
    std::string why(size_t(size), '\0');
    ASSERT_EQ(api->explain(ctx, heroHandle, groundHandle, why.data(), size, &size), SHARD_OK);
    EXPECT_NE(why.find("profile 'Hero'"), std::string::npos);
    EXPECT_NE(why.find("Block"), std::string::npos);

    uint64_t overrideId = 0;
    ASSERT_EQ(api->push_override(ctx, heroHandle, ShardStr{ "dash", 4 }, 5, ShardStr{ "Floor", 5 }, 0u, 0u, &overrideId), SHARD_OK);
    ASSERT_NE(overrideId, 0u);
    ASSERT_EQ(api->explain(ctx, heroHandle, groundHandle, nullptr, 0, &size), SHARD_OK);
    why.assign(size_t(size), '\0');
    ASSERT_EQ(api->explain(ctx, heroHandle, groundHandle, why.data(), size, &size), SHARD_OK);
    EXPECT_NE(why.find("dash"), std::string::npos);
    EXPECT_EQ(api->pop_override(ctx, heroHandle, overrideId), SHARD_OK);
    EXPECT_EQ(api->pop_override(ctx, heroHandle, overrideId), SHARD_E_NOT_FOUND);
    EXPECT_EQ(api->set_profile(ctx, heroHandle, ShardStr{ "Nobody", 6 }), SHARD_E_NOT_FOUND);

    ShardQueryFilter filter{};
    filter.structSize = sizeof(ShardQueryFilter);
    filter.as_profile = ShardStr{ "Shot", 4 };
    ShardRayHit hits[4];
    for (ShardRayHit& h : hits) h.structSize = sizeof(ShardRayHit);
    const float origin[3] = { 0.0f, 10.0f, 0.0f };
    const float down[3] = { 0.0f, -1.0f, 0.0f };
    uint32_t found = 0;
    ASSERT_EQ(physicsApi->raycast_all(origin, down, 30.0f, &filter, hits, 4, &found), SHARD_OK);
    EXPECT_EQ(found, 1u);
    EXPECT_EQ(hits[0].actor, CAbi::ActorHandle(wall));

    filter.as_profile = ShardStr{ "Hero", 4 };
    ASSERT_EQ(physicsApi->raycast_all(origin, down, 30.0f, &filter, hits, 4, &found), SHARD_OK);
    EXPECT_EQ(found, 1u);
    EXPECT_EQ(hits[0].actor, groundHandle);
    filter.as_profile = ShardStr{ nullptr, 0 };
    ASSERT_EQ(physicsApi->raycast_all(origin, down, 30.0f, &filter, hits, 4, &found), SHARD_OK);
    EXPECT_EQ(found, 2u);
    filter.as_profile = ShardStr{ "Hero", 4 };
    filter.as_profile = ShardStr{ "Missing", 7 };
    EXPECT_EQ(physicsApi->raycast_all(origin, down, 30.0f, &filter, hits, 4, &found), SHARD_E_NOT_FOUND);
    filter.as_profile = ShardStr{ nullptr, 0 };
    filter.as_actor = heroHandle;
    ASSERT_EQ(physicsApi->raycast_all(origin, down, 30.0f, &filter, hits, 4, &found), SHARD_OK);
    EXPECT_EQ(found, 1u);
    EXPECT_EQ(hits[0].actor, groundHandle);

    ASSERT_EQ(api->unsubscribe(ctx, sub), SHARD_OK);
    EXPECT_EQ(api->unsubscribe(ctx, sub), SHARD_E_NOT_FOUND);
}

// A height field is a terrain tile : solid below its surface, holes where a height is not finite, a material index per cell reported in the hit
TEST_F(GamePhysicsTest, HeightfieldColliderIsHitHasHolesAndMaterials)
{
    Start();
    const ShardHostApi* host = GetCHostApi();
    const void* table = nullptr;
    ASSERT_EQ(host->query_interface(ShardStr{ SHARD_IFACE_PHYSICS, std::strlen(SHARD_IFACE_PHYSICS) }, 1, 2, &table), SHARD_OK);
    const auto* api = static_cast<const ShardPhysicsApi*>(table);
    const ShardPluginCtx ctx = ShardPluginCtx(Rec()->owner);

    constexpr uint32_t n = 17;                  // 16 cells of 2 m : 32 m wide, centred on the origin
    std::vector<float> heights(n * n, 10.0f);
    heights[8 * n + 8] = std::numeric_limits<float>::quiet_NaN();   // a hole under the centre sample : the four cells around it do not collide
    std::vector<uint8_t> materials((n - 1) * (n - 1), 1);
    for (uint32_t z = 0; z < n - 1; ++z)
        for (uint32_t x = 8; x < n - 1; ++x) materials[z * (n - 1) + x] = 3;

    ShardColliderDesc desc{};
    desc.structSize = sizeof(ShardColliderDesc);
    desc.kind = SHARD_COLLIDER_HEIGHTFIELD;
    desc.heights = heights.data();
    desc.cellMaterials = materials.data();
    desc.sampleCount = n;
    desc.sampleSpacing = 2.0f;
    desc.userData = 99;
    desc.friction = 0.5f;
    desc.rotation[3] = 1.0f;

    // What a plugin gets wrong : too few samples, no spacing, a descriptor from before 1.2
    ShardColliderDesc bad = desc;
    bad.sampleCount = 4;
    ShardCollider collider = 0;
    EXPECT_EQ(api->collider_create(ctx, &bad, &collider), SHARD_E_INVALID_ARG);
    bad = desc;
    bad.sampleSpacing = 0.0f;
    EXPECT_EQ(api->collider_create(ctx, &bad, &collider), SHARD_E_INVALID_ARG);
    bad = desc;
    bad.structSize = uint32_t(offsetof(ShardColliderDesc, rotation) + sizeof(float) * 4);
    EXPECT_EQ(api->collider_create(ctx, &bad, &collider), SHARD_E_INVALID_ARG);

    ASSERT_EQ(api->collider_create(ctx, &desc, &collider), SHARD_OK);
    CAbi::PhysicsBeginFrame();
    physics.StepSimulation(1.0f / 60.0f, false);

    const float down[3] = { 0.0f, -1.0f, 0.0f };
    ShardRayHit hit{};
    hit.structSize = sizeof(ShardRayHit);

    // Left half : material 1, cell (4, 4)
    const float left[3] = { -7.0f, 20.0f, -7.0f };
    ASSERT_EQ(api->raycast(left, down, 50.0f, SHARD_LAYER_ALL, 0, &hit), SHARD_OK);
    EXPECT_NEAR(hit.distance, 10.0f, 0.05f);
    EXPECT_NEAR(hit.normal[1], 1.0f, 1e-3f);
    EXPECT_EQ(hit.collider, collider);
    EXPECT_EQ(hit.userData, 99u);
    EXPECT_EQ(hit.triangle, 4u * (n - 1) + 4u);
    EXPECT_EQ(hit.box, 1u);

    // Right half : material 3, cell (11, 11)
    const float right[3] = { 7.0f, 20.0f, 7.0f };
    ASSERT_EQ(api->raycast(right, down, 50.0f, SHARD_LAYER_ALL, 0, &hit), SHARD_OK);
    EXPECT_EQ(hit.triangle, 11u * (n - 1) + 11u);
    EXPECT_EQ(hit.box, 3u);

    // Through the hole, and outside the tile
    const float hole[3] = { 0.5f, 20.0f, 0.5f };
    EXPECT_EQ(api->raycast(hole, down, 50.0f, SHARD_LAYER_ALL, 0, &hit), SHARD_E_NOT_FOUND);
    const float outside[3] = { 40.0f, 20.0f, 0.0f };
    EXPECT_EQ(api->raycast(outside, down, 50.0f, SHARD_LAYER_ALL, 0, &hit), SHARD_E_NOT_FOUND);

    // Solid below the surface : a ray that starts inside the ground still sees it from above when it comes back up
    const float below[3] = { -7.0f, 0.0f, -7.0f }, up[3] = { 0.0f, 1.0f, 0.0f };
    EXPECT_EQ(api->raycast(below, up, 50.0f, SHARD_LAYER_ALL, 0, &hit), SHARD_OK);

    // A sculpt : the same handle, new ground, a flat plateau 5 m up and no hole
    std::fill(heights.begin(), heights.end(), 5.0f);
    desc.cellMaterials = nullptr;
    ASSERT_EQ(api->collider_update(ctx, collider, &desc), SHARD_OK);
    CAbi::PhysicsBeginFrame();
    physics.StepSimulation(1.0f / 60.0f, false);
    ASSERT_EQ(api->raycast(hole, down, 50.0f, SHARD_LAYER_ALL, 0, &hit), SHARD_OK);
    EXPECT_NEAR(hit.distance, 15.0f, 0.05f);
    EXPECT_EQ(hit.box, 0u);

    // A pose in the world : 100 m to the east
    const double moved[3] = { 100.0, 0.0, 0.0 };
    const float identity[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    ASSERT_EQ(api->collider_set_pose(ctx, collider, moved, identity), SHARD_OK);
    CAbi::PhysicsBeginFrame();
    physics.StepSimulation(1.0f / 60.0f, false);
    EXPECT_EQ(api->raycast(hole, down, 50.0f, SHARD_LAYER_ALL, 0, &hit), SHARD_E_NOT_FOUND);
    const float east[3] = { 100.5f, 20.0f, 0.5f };
    EXPECT_EQ(api->raycast(east, down, 50.0f, SHARD_LAYER_ALL, 0, &hit), SHARD_OK);

    // The surface of a planet : the tile 6 378 km from the origin, turned so that its +y is the local "up" (towards +x there). Jolt keeps double precision positions,
    // so a metre of ground is still a metre of ground at that distance (the ray's own origin is a float : whole metres here, which are exact up to 8 million).
    const double planet[3] = { 6378137.0, 0.0, 0.0 };
    const float upIsEast[4] = { 0.0f, 0.0f, -0.70710678f, 0.70710678f };
    ASSERT_EQ(api->collider_set_pose(ctx, collider, planet, upIsEast), SHARD_OK);
    CAbi::PhysicsBeginFrame();
    physics.StepSimulation(1.0f / 60.0f, false);
    const float skyEast[3] = { 6378137.0f + 20.0f, 0.5f, 0.5f }, towardsCentre[3] = { -1.0f, 0.0f, 0.0f };
    ASSERT_EQ(api->raycast(skyEast, towardsCentre, 50.0f, SHARD_LAYER_ALL, 0, &hit), SHARD_OK);
    EXPECT_NEAR(hit.distance, 15.0f, 0.05f);
    EXPECT_NEAR(hit.normal[0], 1.0f, 1e-3f);

    EXPECT_EQ(api->collider_destroy(ctx, collider), SHARD_OK);
}

// At the radius of the Earth two neighbouring floats are half a metre apart : the double precision queries still resolve millimetres there
TEST_F(GamePhysicsTest, DoublePrecisionQueriesAtPlanetaryScale)
{
    Start();
    const ShardHostApi* host = GetCHostApi();
    const void* table = nullptr;
    ASSERT_EQ(host->query_interface(ShardStr{ SHARD_IFACE_PHYSICS, std::strlen(SHARD_IFACE_PHYSICS) }, 1, 3, &table), SHARD_OK);
    const auto* api = static_cast<const ShardPhysicsApi*>(table);
    const ShardPluginCtx ctx = ShardPluginCtx(Rec()->owner);

    // Two tiles 10 m high, turned so that their +y is +x, 3 m apart along x. Neither pose is a float.
    constexpr uint32_t n = 9;
    const std::vector<float> heights(n * n, 10.0f);
    ShardColliderDesc desc{};
    desc.structSize = sizeof(ShardColliderDesc);
    desc.kind = SHARD_COLLIDER_HEIGHTFIELD;
    desc.heights = heights.data();
    desc.sampleCount = n;
    desc.sampleSpacing = 2.0f;
    desc.rotation[2] = -0.70710678f;
    desc.rotation[3] = 0.70710678f;

    constexpr double base = 6378137.125;
    desc.position[0] = base;
    ShardCollider upper = 0, lower = 0;
    ASSERT_EQ(api->collider_create(ctx, &desc, &upper), SHARD_OK);
    desc.position[0] = base - 3.0;
    ASSERT_EQ(api->collider_create(ctx, &desc, &lower), SHARD_OK);
    CAbi::PhysicsBeginFrame();
    physics.StepSimulation(1.0f / 60.0f, false);

    constexpr double surface = base + 10.0;
    const float down[3] = { -1.0f, 0.0f, 0.0f };

    ShardWorldHit hit{};
    hit.structSize = sizeof(ShardWorldHit);
    const double justAbove[3] = { surface + 0.0625, 0.25, 0.25 };
    ASSERT_EQ(api->raycast_d(justAbove, down, 50.0f, nullptr, &hit), SHARD_OK);
    EXPECT_EQ(hit.collider, upper);
    EXPECT_NEAR(hit.distance, 0.0625f, 0.005f);
    EXPECT_NEAR(hit.point[0], surface, 0.005);
    EXPECT_NEAR(hit.point[1], 0.25, 0.005);
    EXPECT_NEAR(hit.normal[0], 1.0f, 1e-3f);

    // Both tiles along the ray, nearest first, in an array whose elements are larger than the host's (a plugin built against a later SDK)
    struct LaterHit { ShardWorldHit hit; double added; };
    LaterHit all[3] = {};
    for (LaterHit& h : all) { h.hit.structSize = sizeof(LaterHit); h.added = 42.0; }
    uint32_t found = 0;
    ASSERT_EQ(api->raycast_all_d(justAbove, down, 50.0f, nullptr, &all[0].hit, 3, &found), SHARD_OK);
    ASSERT_EQ(found, 2u);
    EXPECT_EQ(all[0].hit.collider, upper);
    EXPECT_EQ(all[1].hit.collider, lower);
    EXPECT_NEAR(all[1].hit.point[0], surface - 3.0, 0.005);
    EXPECT_EQ(all[0].added, 42.0);
    EXPECT_EQ(all[1].added, 42.0);

    // Volumes : what a quarter of a metre decides
    const double above[3] = { surface + 0.5, 0.25, 0.25 };
    ASSERT_EQ(api->overlap_sphere_d(above, 0.375f, nullptr, nullptr, 0, &found), SHARD_OK);
    EXPECT_EQ(found, 0u);
    ShardWorldHit touched[2] = {};
    for (ShardWorldHit& h : touched) h.structSize = sizeof(ShardWorldHit);
    ASSERT_EQ(api->overlap_sphere_d(above, 0.625f, nullptr, touched, 2, &found), SHARD_OK);
    ASSERT_EQ(found, 1u);
    EXPECT_NEAR(touched[0].distance, 0.125f, 0.01f);
    EXPECT_NEAR(touched[0].point[0], surface, 0.01);

    const float half[3] = { 0.375f, 0.375f, 0.375f };
    ASSERT_EQ(api->overlap_box_d(above, half, nullptr, nullptr, nullptr, 0, &found), SHARD_OK);
    EXPECT_EQ(found, 0u);
    const double feet[3] = { surface + 0.25, 0.25, 0.25 }, head[3] = { surface + 1.75, 0.25, 0.25 };
    ASSERT_EQ(api->overlap_capsule_d(feet, head, 0.375f, nullptr, nullptr, 0, &found), SHARD_OK);
    EXPECT_EQ(found, 1u);

    const double high[3] = { surface + 5.0, 0.25, 0.25 };
    ASSERT_EQ(api->sweep_sphere_d(high, 0.5f, down, 20.0f, nullptr, &hit), SHARD_OK);
    EXPECT_NEAR(hit.distance, 4.5f, 0.005f);
    EXPECT_NEAR(hit.point[0], surface, 0.01);
    ASSERT_EQ(api->sweep_box_d(high, half, nullptr, down, 20.0f, nullptr, &hit), SHARD_OK);
    EXPECT_NEAR(hit.distance, 4.625f, 0.005f);

    // What a plugin gets wrong
    ShardWorldHit small{};
    small.structSize = 16;
    EXPECT_EQ(api->raycast_d(justAbove, down, 50.0f, nullptr, &small), SHARD_E_INVALID_ARG);
    EXPECT_EQ(api->raycast_all_d(justAbove, down, 50.0f, nullptr, &small, 1, &found), SHARD_E_INVALID_ARG);
    const double nowhere[3] = { std::numeric_limits<double>::infinity(), 0.0, 0.0 };
    EXPECT_EQ(api->raycast_d(nowhere, down, 50.0f, nullptr, &hit), SHARD_E_INVALID_ARG);

    EXPECT_EQ(api->collider_destroy(ctx, upper), SHARD_OK);
    EXPECT_EQ(api->collider_destroy(ctx, lower), SHARD_OK);
}

TEST_F(GamePhysicsTest, RagdollFallsHoldsTogetherAndIsFoundByQueries)
{
    Start();
    auto ground = Body("Ground", glm::vec3(0.0f, -0.5f, 0.0f), glm::vec3(40.0f, 1.0f, 40.0f), JPH::EMotionType::Static);
    auto owner = NewActor("Owner");
    actors.push_back(owner);

    const ShardHostApi* host = GetCHostApi();
    const void* table = nullptr;
    ASSERT_EQ(host->query_interface(ShardStr{ SHARD_IFACE_RAGDOLL, std::strlen(SHARD_IFACE_RAGDOLL) }, 1, 0, &table), SHARD_OK);
    const auto* api = static_cast<const ShardRagdollApi*>(table);
    ASSERT_EQ(host->query_interface(ShardStr{ SHARD_IFACE_PHYSICS, std::strlen(SHARD_IFACE_PHYSICS) }, 1, 0, &table), SHARD_OK);
    const auto* physicsApi = static_cast<const ShardPhysicsApi*>(table);
    const ShardPluginCtx ctx = ShardPluginCtx(Rec()->owner);

    ShardRagdollPart parts[2] = {};
    for (int i = 0; i < 2; ++i) {
        parts[i].structSize = sizeof(ShardRagdollPart);
        parts[i].shape = SHARD_RAGDOLL_CAPSULE;
        parts[i].parent = i - 1;
        parts[i].mass = 5.0f;
        parts[i].size[0] = 0.3f;
        parts[i].size[1] = 0.1f;
        parts[i].rotation[3] = 1.0f;
        parts[i].position[1] = 3.0 + i * 0.8;
    }
    parts[1].joint[1] = 3.4;
    parts[1].twistAxis[1] = 1.0f;
    parts[1].planeAxis[0] = 1.0f;
    parts[1].swingNormal = parts[1].swingPlane = 0.5f;
    ShardRagdollDesc desc{};
    desc.structSize = sizeof(ShardRagdollDesc);
    desc.parts = parts;
    desc.partCount = 2;
    desc.owner = CAbi::ActorHandle(owner);
    desc.userData = 42;
    desc.friction = 0.5f;

    ShardRagdoll doll = 0;
    parts[1].parent = 1;
    EXPECT_EQ(api->create(ctx, &desc, &doll), SHARD_E_INVALID_ARG);
    parts[1].parent = 0;
    desc.profile = ShardStr{ "Nobody", 6 };
    EXPECT_EQ(api->create(ctx, &desc, &doll), SHARD_E_NOT_FOUND);
    desc.profile = ShardStr{ nullptr, 0 };
    ASSERT_EQ(api->create(ctx, &desc, &doll), SHARD_OK);

    const float origin[3] = { -5.0f, 3.8f, 0.0f }, along[3] = { 1.0f, 0.0f, 0.0f };
    ShardRayHit hit{};
    hit.structSize = sizeof(ShardRayHit);
    ASSERT_EQ(physicsApi->raycast(origin, along, 20.0f, SHARD_LAYER_ALL, 0, &hit), SHARD_OK);
    EXPECT_EQ(hit.collider, doll);
    EXPECT_EQ(hit.box, 1u);
    EXPECT_EQ(hit.userData, 42u);
    EXPECT_EQ(hit.actor, desc.owner);
    EXPECT_EQ(physicsApi->raycast(origin, along, 20.0f, SHARD_LAYER_ALL, desc.owner, &hit), SHARD_E_NOT_FOUND);

    const float push[3] = { 5.0f, 0.0f, 0.0f };
    ASSERT_EQ(api->add_impulse(ctx, doll, 1, push, nullptr), SHARD_OK);
    EXPECT_EQ(api->add_impulse(ctx, doll, 2, push, nullptr), SHARD_E_INVALID_ARG);
    for (int step = 0; step < 240; ++step) physics.StepSimulation(1.0f / 60.0f, false);

    ShardRagdollPose poses[2];
    uint32_t count = 0;
    ASSERT_EQ(api->get_pose(ctx, doll, poses, 2, &count), SHARD_OK);
    ASSERT_EQ(count, 2u);
    EXPECT_LT(poses[0].position[1], 0.8);
    EXPECT_GT(poses[0].position[1], 0.0);
    EXPECT_LT(poses[1].position[1], 1.2);
    const double dx = poses[1].position[0] - poses[0].position[0], dy = poses[1].position[1] - poses[0].position[1], dz = poses[1].position[2] - poses[0].position[2];
    EXPECT_LT(std::sqrt(dx * dx + dy * dy + dz * dz), 0.85);

    EXPECT_EQ(api->drive_kinematic(ctx, doll, poses, 2, 1.0f / 60.0f), SHARD_E_INVALID_ARG);
    ASSERT_EQ(api->set_mode(ctx, doll, SHARD_RAGDOLL_KINEMATIC), SHARD_OK);
    poses[0].position[1] += 2.0;
    poses[1].position[1] += 2.0;
    ASSERT_EQ(api->drive_kinematic(ctx, doll, poses, 2, 1.0f / 60.0f), SHARD_OK);
    physics.StepSimulation(1.0f / 60.0f, false);
    ShardRagdollPose moved[2];
    ASSERT_EQ(api->get_pose(ctx, doll, moved, 2, &count), SHARD_OK);
    EXPECT_NEAR(moved[0].position[1], poses[0].position[1], 1e-3);

    EXPECT_EQ(api->destroy(ctx, doll), SHARD_OK);
    EXPECT_EQ(api->destroy(ctx, doll), SHARD_E_STALE_HANDLE);
    EXPECT_EQ(api->get_pose(ctx, doll, poses, 2, &count), SHARD_E_STALE_HANDLE);

    ASSERT_EQ(api->create(ctx, &desc, &doll), SHARD_OK);
    actors.pop_back();
    owner->Destroy();
    owner.reset();
    CAbi::RagdollBeginFrame();
    EXPECT_EQ(api->get_pose(ctx, doll, poses, 2, &count), SHARD_E_STALE_HANDLE);

    EXPECT_EQ(Export<int (*)()>("game_ragdoll_rig")(), 0);
}
