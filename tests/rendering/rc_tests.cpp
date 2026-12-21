#include <gtest/gtest.h>

#include <set>
#include <string>

#include "engine/renderer/features/gi/gi_provider.hpp"
#include "engine/renderer/features/gi/gi_registry.hpp"
#include "engine/renderer/features/gi/rc_manager.hpp"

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
