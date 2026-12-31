#include <gtest/gtest.h>

#include <set>
#include <string>

#include "engine/renderer/features/gi/gi_provider.hpp"
#include "engine/renderer/features/gi/gi_registry.hpp"
#include "engine/renderer/features/gi/rc_manager.hpp"
#include "engine/renderer/features/lighting/probe_manager.hpp"

using namespace Shard::Engine::Rendering;

TEST(RCSettings, DefaultsWhenMissingOrMalformed)
{
    const RCSettings defaults;
    for (const nlohmann::json& json : {nlohmann::json::object(), nlohmann::json::parse("3"), nlohmann::json::parse("[]"), nlohmann::json()})
    {
        const RCSettings settings = RCSettings::FromJson(json);
        EXPECT_EQ(settings.quality, defaults.quality);
        EXPECT_EQ(settings.cascades, defaults.cascades);
        EXPECT_FLOAT_EQ(settings.spacing, defaults.spacing);
        EXPECT_FLOAT_EQ(settings.intensity, defaults.intensity);
        EXPECT_EQ(settings.debug, RCDebug::Off);
    }
}

TEST(RCSettings, RoundTrip)
{
    RCSettings settings;
    settings.quality = RCQuality::Ultra;
    settings.cascades = 3;
    settings.spacing = 0.75f;
    settings.directions = 6;
    settings.firstInterval = 2.0f;
    settings.bounce = 0.5f;
    settings.intensity = 1.5f;
    settings.farInterval = 4;
    settings.mergeVisibility = 1;
    settings.debug = RCDebug::Confidence;

    const RCSettings back = RCSettings::FromJson(settings.ToJson());
    EXPECT_EQ(back.quality, RCQuality::Ultra);
    EXPECT_EQ(back.cascades, 3);
    EXPECT_FLOAT_EQ(back.spacing, 0.75f);
    EXPECT_EQ(back.directions, 6);
    EXPECT_FLOAT_EQ(back.firstInterval, 2.0f);
    EXPECT_FLOAT_EQ(back.bounce, 0.5f);
    EXPECT_FLOAT_EQ(back.intensity, 1.5f);
    EXPECT_EQ(back.farInterval, 4);
    EXPECT_EQ(back.mergeVisibility, 1);
    EXPECT_EQ(back.debug, RCDebug::Confidence);
}

TEST(RCSettings, ValuesAreClampedAndBadTypesIgnored)
{
    const RCSettings settings = RCSettings::FromJson(nlohmann::json::parse(
        R"({"quality": "nonsense", "intensity": -4, "bounce": 7, "spacing": 1e9, "cascades": 99, "directions": "many", "debug": 3})"));

    EXPECT_EQ(settings.quality, RCSettings{}.quality);
    EXPECT_FLOAT_EQ(settings.intensity, 0.0f);
    EXPECT_FLOAT_EQ(settings.bounce, 0.95f);      // the feedback only converges below 1
    EXPECT_FLOAT_EQ(settings.spacing, 4.0f);
    EXPECT_EQ(settings.cascades, RCManager::kMaxCascades);
    EXPECT_EQ(settings.directions, RCSettings{}.directions);
    EXPECT_EQ(settings.debug, RCDebug::Off);
}

TEST(RCSettings, TheGridOfTheQualityCapsTheCascades)
{
    for (RCQuality quality : {RCQuality::Low, RCQuality::Medium, RCQuality::High, RCQuality::Ultra})
    {
        RCSettings settings;
        settings.quality = quality;
        settings.cascades = RCManager::kMaxCascades;

        // Every cascade halves the grid : the last one keeps at least 2 probes per axis, from a whole number
        int grid = settings.Grid();
        for (int n = 1; n < settings.EffectiveCascades(); n++)
        {
            ASSERT_EQ(grid % 2, 0) << RCQualityName(quality);
            grid /= 2;
        }
        EXPECT_GE(grid, 2) << RCQualityName(quality);
        EXPECT_LE(settings.EffectiveCascades(), RCManager::kMaxCascades);
        EXPECT_GE(settings.EffectiveCascades(), 2);
    }
}

TEST(RCSettings, MediumIsTheDefaultQuality)
{
    EXPECT_EQ(RCSettings{}.quality, RCQuality::Medium);
    EXPECT_GE(RCSettings{}.EffectiveCascades(), 2);
}

TEST(RCSettings, TheAutomaticSpacingKeepsTheCubeTheSameSize)
{
    for (RCQuality quality : {RCQuality::Low, RCQuality::Medium, RCQuality::High, RCQuality::Ultra})
    {
        RCSettings settings;
        settings.quality = quality;
        EXPECT_NEAR(settings.EffectiveSpacing() * float(settings.Grid()), 16.0f, 1e-3f);
        EXPECT_GE(settings.EffectiveFirstInterval(), 1.8f * settings.EffectiveSpacing());
    }

    RCSettings manual;
    manual.spacing = 0.25f;
    manual.firstInterval = 3.0f;
    EXPECT_FLOAT_EQ(manual.EffectiveSpacing(), 0.25f);
    EXPECT_FLOAT_EQ(manual.EffectiveFirstInterval(), 3.0f);
}

TEST(RCSettings, QualityBuysProbes)
{
    RCSettings low, medium, high, ultra;
    low.quality = RCQuality::Low;
    medium.quality = RCQuality::Medium;
    high.quality = RCQuality::High;
    ultra.quality = RCQuality::Ultra;

    EXPECT_LT(low.Grid(), medium.Grid());
    EXPECT_LT(medium.Grid(), high.Grid());
    EXPECT_LT(high.Grid(), ultra.Grid());
}

TEST(RCSettings, TheWidestAtlasFitsTheTextureLimit)
{
    RCSettings settings;
    settings.quality = RCQuality::Ultra;
    settings.directions = 8;
    EXPECT_LE(settings.Grid() * settings.Grid() * settings.EffectiveDirections(), 16384);
}

TEST(RCSettings, LayoutChangesAreNoticed)
{
    RCSettings a, b;
    EXPECT_TRUE(a.SameLayout(b));

    b.intensity = 3.0f;
    b.bounce = 0.1f;
    b.debug = RCDebug::Irradiance;
    EXPECT_TRUE(a.SameLayout(b)) << "the intensity, the bounce and the debug view act in the shaders only";

    b.spacing = 1.0f;
    EXPECT_FALSE(a.SameLayout(b));
}

TEST(RCSettings, DescriptionMatchesTheJsonKeys)
{
    std::set<std::string> described;
    for (const GISettingDesc& desc : RCSettings::Describe())
    {
        described.insert(desc.key);
        EXPECT_FALSE(desc.label.empty());
        if (desc.type != GISettingDesc::Type::Enum)
        {
            EXPECT_LT(desc.min, desc.max) << desc.key;
        }
        if (desc.type == GISettingDesc::Type::Enum)
        {
            EXPECT_FALSE(desc.options.empty()) << desc.key;
        }
    }

    std::set<std::string> written;
    const nlohmann::json json = RCSettings{}.ToJson();
    for (auto it = json.begin(); it != json.end(); ++it)
        written.insert(it.key());

    EXPECT_EQ(described, written);
}

TEST(RCSettings, TheQualityPresetCapsTheQualityAndNeverRaisesIt)
{
    RCSettings asked;
    asked.quality = RCQuality::High;
    asked.intensity = 2.0f;

    RCSettings effective;
    EXPECT_FALSE(asked.Capped(0, effective)) << "0 : no dynamic GI";
    ASSERT_TRUE(asked.Capped(1, effective));
    EXPECT_EQ(effective.quality, RCQuality::Low);
    EXPECT_EQ(effective.intensity, 2.0f);
    ASSERT_TRUE(asked.Capped(2, effective));
    EXPECT_EQ(effective.quality, RCQuality::Medium);
    ASSERT_TRUE(asked.Capped(4, effective));
    EXPECT_EQ(effective.quality, RCQuality::High);

    asked.quality = RCQuality::Low;
    ASSERT_TRUE(asked.Capped(4, effective));
    EXPECT_EQ(effective.quality, RCQuality::Low) << "a cap is not a value : it raises nothing";
}

TEST(RCSettings, TracedReflectionsAreOnByDefaultAndOffOnTheLowestCap)
{
    RCSettings asked;
    EXPECT_TRUE(asked.reflections);

    RCSettings effective;
    ASSERT_TRUE(asked.Capped(1, effective));
    EXPECT_FALSE(effective.reflections) << "a ray per pixel is not for the lowest preset";
    ASSERT_TRUE(asked.Capped(2, effective));
    EXPECT_TRUE(effective.reflections);

    asked.reflections = false;
    EXPECT_FALSE(RCSettings::FromJson(asked.ToJson()).reflections);
    ASSERT_TRUE(asked.Capped(4, effective));
    EXPECT_FALSE(effective.reflections) << "a cap turns nothing on";
}

TEST(RCSettings, TheBudgetTracesTheRaysLessOften)
{
    RCSettings settings;
    settings.gpuBudget = 2.0f;

    for (int level = 1; level <= RCSettings::kMaxThrottle; level++)
        EXPECT_LT(settings.RaysPerFrame(level), settings.RaysPerFrame(level - 1)) << "level " << level;
    EXPECT_EQ(settings.Stride(0, 0), 1);
    EXPECT_EQ(settings.Stride(0, RCSettings::kMaxThrottle - 1), 1) << "cascade 0 goes last";

    EXPECT_EQ(settings.NextThrottle(0, 1.0f), 0);
    EXPECT_EQ(settings.NextThrottle(0, 3.0f), 1);
    EXPECT_EQ(settings.NextThrottle(RCSettings::kMaxThrottle, 30.0f), RCSettings::kMaxThrottle);
    EXPECT_EQ(settings.NextThrottle(2, 0.0f), 2) << "no measure : nothing changes";
    EXPECT_EQ(settings.NextThrottle(2, 0.1f), 1) << "one level at a time";
    EXPECT_EQ(settings.NextThrottle(2, 1.99f), 2) << "the level below would not fit";

    settings.gpuBudget = 0.0f;
    EXPECT_EQ(settings.NextThrottle(3, 30.0f), 0) << "no budget, no throttle";
}

TEST(RCSettings, TheFarFieldCoversMoreThanTheCascades)
{
    RCSettings settings;
    ASSERT_GT(settings.FarGrid(), 0) << "there by default";
    EXPECT_FLOAT_EQ(settings.FarSpacing() * float(settings.FarGrid()), settings.farExtent);
    EXPECT_LE(settings.FarGrid(), settings.Grid()) << "it shares cascade 0's atlases";

    for (RCQuality quality : {RCQuality::Low, RCQuality::Medium, RCQuality::High, RCQuality::Ultra})
    {
        settings.quality = quality;
        EXPECT_LE(settings.FarGrid(), std::min(settings.Grid(), 24));
    }

    settings.farExtent = 0.0f;
    EXPECT_EQ(settings.FarGrid(), 0);
    settings.farExtent = 8.0f;
    EXPECT_EQ(settings.FarGrid(), 0) << "inside the cascades : nothing to add";

    const RCSettings without = settings;
    settings.farExtent = 64.0f;
    EXPECT_FALSE(settings.SameLayout(without));
    EXPECT_EQ(RCSettings::FromJson(settings.ToJson()).farExtent, 64.0f);
}

TEST(RCWindow, FollowsTheCameraWithSomeSlack)
{
    const auto base = [](float x, float y, float z, const glm::ivec3& previous, bool reset)
    {
        return RCManager::WindowBase(glm::vec3(x, y, z), 0.5f, 24, previous, reset);
    };

    const glm::ivec3 start = base(4.1f, 0.25f, -0.25f, glm::ivec3(0), true);
    EXPECT_EQ(start, glm::ivec3(8 - 12, 0 - 12, -1 - 12));

    // Back and forth across the boundary at x = 4 : the window stays
    for (float x : {3.999f, 4.001f, 3.9f, 4.1f})
        EXPECT_EQ(base(x, 0.25f, -0.25f, start, false), start) << x;

    // A quarter of a cell past the centre cell [4, 4.5) it follows, on that axis only
    EXPECT_EQ(base(3.8f, 0.25f, -0.25f, start, false), start + glm::ivec3(-1, 0, 0));
    EXPECT_EQ(base(4.1f, 0.25f, 0.2f, start, false), start + glm::ivec3(0, 0, 1));

    // A jump takes it straight there
    EXPECT_EQ(base(100.1f, 0.25f, -0.25f, start, false).x, 200 - 12);
}

TEST(RCSceneContent, AModelThatStartsMovingIsNotAChange)
{
    const std::vector<uint64_t> before{1, 2, 3};
    EXPECT_TRUE(SameSceneContent(before, before, {}));
    EXPECT_FALSE(SameSceneContent(before, {1, 3}, {})) << "removed";
    EXPECT_FALSE(SameSceneContent(before, {1, 2, 3, 4}, {})) << "added";
    EXPECT_FALSE(SameSceneContent({}, before, {})) << "the first build";
    EXPECT_TRUE(SameSceneContent(before, before, {2}));
    EXPECT_TRUE(SameSceneContent(before, {1, 2, 3, 4}, {4})) << "a moving model spawned";
    EXPECT_TRUE(SameSceneContent({1, 2, 3, 4}, before, {4})) << "and gone";
}

TEST(RCProvider, IsRegisteredAndDeclaresWhatItNeeds)
{
    RegisterBuiltinGIModels();

    ASSERT_TRUE(GIRegistry::Get().Has("rc"));
    std::unique_ptr<GIProvider> provider = GIRegistry::Get().Create("rc");
    ASSERT_NE(provider, nullptr);

    EXPECT_STREQ(provider->GetId(), "rc");
    EXPECT_STREQ(provider->GetShaderDefine(), "SHARD_GI_MODEL_RC");

    const GICapabilities caps = provider->GetCapabilities();
    EXPECT_TRUE(caps.needsRaytraceScene);
    EXPECT_FALSE(caps.needsDepthNormals) << "no screen-space data";
    EXPECT_FALSE(caps.needsColorHistory);

    GIRendererCaps renderer;
    renderer.bindlessTextures = true;
    renderer.compute = true;
    EXPECT_TRUE(provider->Supports(renderer));
    renderer.headless = true;
    EXPECT_FALSE(provider->Supports(renderer));
}

TEST(RCProvider, WithoutAResultTheShaderGetsNoCascades)
{
    RegisterBuiltinGIModels();

    std::unique_ptr<GIProvider> provider = GIRegistry::Get().Create("rc");
    ASSERT_NE(provider, nullptr);

    GIParams params;
    params.rc = true;
    provider->Bind(GIViewContext{}, params);

    EXPECT_TRUE(params.valid);
    EXPECT_FALSE(params.rc);
}

TEST(RCProvider, SettingsGoThroughTheProvider)
{
    RegisterBuiltinGIModels();

    std::unique_ptr<GIProvider> provider = GIRegistry::Get().Create("rc");
    ASSERT_NE(provider, nullptr);

    provider->SetSettings(nlohmann::json::parse(R"({"quality": "low", "cascades": 3})"));
    const RCSettings settings = RCSettings::FromJson(provider->GetSettings());
    EXPECT_EQ(settings.quality, RCQuality::Low);
    EXPECT_EQ(settings.cascades, 3);
    EXPECT_FALSE(provider->DescribeSettings().empty());
}

TEST(GIRegistry, TheRemovedScreenSpaceModelBecomesTheRadianceCascades)
{
    RegisterBuiltinGIModels();

    EXPECT_FALSE(GIRegistry::Get().Has("ssgi"));
    EXPECT_EQ(ResolveGIModel("ssgi"), "rc");
}
