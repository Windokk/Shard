#include <gtest/gtest.h>

#include "engine/renderer/features/gi/gi_settings.hpp"

using namespace Shard::Engine::Rendering;

TEST(GISettings, MissingIsAuto)
{
    const GISettings gi = ParseGISettings(nlohmann::json::object());
    EXPECT_EQ(gi.model, kGIModelAuto);
    EXPECT_TRUE(gi.IsDefault());
}

TEST(GISettings, MalformedIsAuto)
{
    EXPECT_TRUE(ParseGISettings(nlohmann::json::parse(R"({"gi": 3})")).IsDefault());
    EXPECT_TRUE(ParseGISettings(nlohmann::json::parse(R"({"gi": {"model": 7}})")).IsDefault());
    EXPECT_TRUE(ParseGISettings(nlohmann::json::parse(R"({"gi": {"model": ""}})")).IsDefault());
    EXPECT_TRUE(ParseGISettings(nlohmann::json::parse("[]")).IsDefault());
}

TEST(GISettings, DefaultWritesNothing)
{
    nlohmann::ordered_json world = nlohmann::ordered_json::object();
    WriteGISettings(GISettings{}, world);
    EXPECT_FALSE(world.contains("gi"));
}

TEST(GISettings, RoundTrip)
{
    GISettings gi;
    gi.model = "ddgi";
    gi.settings = nlohmann::json::parse(R"({"hysteresis": 0.95, "rays": 128})");

    nlohmann::ordered_json world = nlohmann::ordered_json::object();
    WriteGISettings(gi, world);
    ASSERT_TRUE(world.contains("gi"));

    const GISettings back = ParseGISettings(nlohmann::json::parse(world.dump()));
    EXPECT_EQ(back, gi);
}

TEST(GISettings, ModelWithoutSettingsRoundTrips)
{
    GISettings gi;
    gi.model = "off";

    nlohmann::ordered_json world = nlohmann::ordered_json::object();
    WriteGISettings(gi, world);
    EXPECT_FALSE(world["gi"].contains("settings"));
    EXPECT_EQ(ParseGISettings(nlohmann::json::parse(world.dump())), gi);
}

TEST(GISettings, UnknownModelIdIsKept)
{
    const GISettings gi = ParseGISettings(nlohmann::json::parse(R"({"gi": {"model": "from_a_plugin"}})"));
    EXPECT_EQ(gi.model, "from_a_plugin");
    EXPECT_FALSE(gi.IsDefault());
}

TEST(GISettings, AutoWithSettingsIsNotDefault)
{
    GISettings gi;
    gi.settings = nlohmann::json::parse(R"({"ddgi": {"rays": 64}})");
    EXPECT_FALSE(gi.IsDefault());

    nlohmann::ordered_json world = nlohmann::ordered_json::object();
    WriteGISettings(gi, world);
    EXPECT_EQ(world["gi"]["model"], "auto");
}

TEST(GISettings, TheRemovedScreenSpaceModelMigratesToTheRadianceCascades)
{
    const GISettings gi = ParseGISettings(nlohmann::json::parse(
        R"({"gi": {"model": "ssgi", "settings": {"quality": "ultra", "intensity": 5.0, "maxDistance": 20.0}}})"));

    EXPECT_EQ(gi.model, "rc");
    EXPECT_TRUE(gi.settings.empty()) << "the settings of the removed model are not the new one's";
}

TEST(GISettings, TheLeftoverSettingsOfTheRemovedModelAreDropped)
{
    // A world that chose another model afterwards keeps the old blob : its keys must not reach the new model
    const GISettings gi = ParseGISettings(nlohmann::json::parse(
        R"({"gi": {"model": "ddgi", "settings": {"fallback": "world", "intensity": 5.0, "quality": "ultra", "thickness": 0.3}}})"));

    EXPECT_EQ(gi.model, "ddgi");
    EXPECT_TRUE(gi.settings.empty());
}
