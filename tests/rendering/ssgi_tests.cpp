#include <gtest/gtest.h>

#include <set>
#include <string>

#include "engine/renderer/features/gi/gi_registry.hpp"
#include "engine/renderer/features/gi/ssgi_manager.hpp"

using namespace Shard::Engine::Rendering;

TEST(SSGISettings, DefaultsWhenMissingOrMalformed)
{
    const SSGISettings defaults;
    for (const nlohmann::json& json : {nlohmann::json::object(), nlohmann::json::parse("3"), nlohmann::json::parse("[]"), nlohmann::json()})
    {
        const SSGISettings settings = SSGISettings::FromJson(json);
        EXPECT_EQ(settings.quality, defaults.quality);
        EXPECT_FLOAT_EQ(settings.intensity, defaults.intensity);
        EXPECT_FLOAT_EQ(settings.maxDistance, defaults.maxDistance);
        EXPECT_FLOAT_EQ(settings.thickness, defaults.thickness);
    }
}

TEST(SSGISettings, RoundTrip)
{
    SSGISettings settings;
    settings.quality = SSGIQuality::Ultra;
    settings.intensity = 1.5f;
    settings.maxDistance = 30.0f;
    settings.thickness = 0.25f;

    const SSGISettings back = SSGISettings::FromJson(settings.ToJson());
    EXPECT_EQ(back.quality, SSGIQuality::Ultra);
    EXPECT_FLOAT_EQ(back.intensity, 1.5f);
    EXPECT_FLOAT_EQ(back.maxDistance, 30.0f);
    EXPECT_FLOAT_EQ(back.thickness, 0.25f);
}

TEST(SSGISettings, ValuesAreClampedAndBadTypesIgnored)
{
    const SSGISettings settings = SSGISettings::FromJson(nlohmann::json::parse(
        R"({"quality": "nonsense", "intensity": -4, "maxDistance": 1e9, "thickness": "wide"})"));

    EXPECT_EQ(settings.quality, SSGISettings{}.quality);
    EXPECT_FLOAT_EQ(settings.intensity, 0.0f);
    EXPECT_FLOAT_EQ(settings.maxDistance, 200.0f);
    EXPECT_FLOAT_EQ(settings.thickness, SSGISettings{}.thickness);
}

TEST(SSGISettings, FallbackRoundTripsAndDefaultsToTheWorld)
{
    EXPECT_EQ(SSGISettings{}.fallback, SSGIFallback::World);

    SSGISettings settings;
    settings.fallback = SSGIFallback::Sky;
    EXPECT_EQ(SSGISettings::FromJson(settings.ToJson()).fallback, SSGIFallback::Sky);
    EXPECT_EQ(SSGISettings::FromJson(nlohmann::json::parse(R"({"fallback": "nonsense"})")).fallback, SSGIFallback::World);
}

TEST(SSGISettings, QualityNamesRoundTrip)
{
    for (SSGIQuality quality : {SSGIQuality::Low, SSGIQuality::Medium, SSGIQuality::High, SSGIQuality::Ultra})
    {
        SSGISettings settings;
        settings.quality = quality;
        EXPECT_EQ(SSGISettings::FromJson(settings.ToJson()).quality, quality) << SSGIQualityName(quality);
    }
}

TEST(SSGISettings, QualityBuysResolutionAndSteps)
{
    SSGISettings low, medium, high, ultra;
    low.quality = SSGIQuality::Low;
    medium.quality = SSGIQuality::Medium;
    high.quality = SSGIQuality::High;
    ultra.quality = SSGIQuality::Ultra;

    EXPECT_GT(low.Divisor(), medium.Divisor());
    EXPECT_GE(medium.Divisor(), high.Divisor());
    EXPECT_GT(high.Divisor(), ultra.Divisor());
    EXPECT_EQ(ultra.Divisor(), 1);

    EXPECT_LT(low.MaxSteps(), medium.MaxSteps());
    EXPECT_LT(medium.MaxSteps(), high.MaxSteps());
    EXPECT_LT(high.MaxSteps(), ultra.MaxSteps());

    EXPECT_LE(low.FilterPasses(), medium.FilterPasses());
    EXPECT_LE(medium.FilterPasses(), high.FilterPasses());
    EXPECT_GE(ultra.FilterPasses(), 1);

    EXPECT_GE(low.ColorLod(), ultra.ColorLod());
}

TEST(SSGISettings, DescriptionMatchesTheJsonKeys)
{
    std::set<std::string> described;
    for (const GISettingDesc& desc : SSGISettings::Describe())
    {
        described.insert(desc.key);
        EXPECT_FALSE(desc.label.empty());
        if (desc.type == GISettingDesc::Type::Float)
        {
            EXPECT_LT(desc.min, desc.max) << desc.key;
        }
        if (desc.type == GISettingDesc::Type::Enum)
        {
            EXPECT_FALSE(desc.options.empty()) << desc.key;
        }
    }

    std::set<std::string> written;
    const nlohmann::json json = SSGISettings{}.ToJson();
    for (auto it = json.begin(); it != json.end(); ++it)
        written.insert(it.key());

    EXPECT_EQ(described, written);
}

TEST(SSGIProvider, IsRegisteredAndDeclaresWhatItNeeds)
{
    RegisterBuiltinGIModels();

    ASSERT_TRUE(GIRegistry::Get().Has("ssgi"));
    std::unique_ptr<GIProvider> provider = GIRegistry::Get().Create("ssgi");
    ASSERT_NE(provider, nullptr);

    EXPECT_STREQ(provider->GetId(), "ssgi");

    const GICapabilities caps = provider->GetCapabilities();
    EXPECT_TRUE(caps.needsDepthNormals);
    EXPECT_TRUE(caps.needsColorHistory);
    EXPECT_FALSE(caps.usesBakedData);

    // By default the lightmaps and the probes light what the screen does not see
    EXPECT_TRUE(provider->GetUsage().lightmaps);
    EXPECT_TRUE(provider->GetUsage().probes);

    // With the sky as the fallback the model replaces them
    provider->SetSettings(nlohmann::json::parse(R"({"fallback": "sky"})"));
    EXPECT_FALSE(provider->GetUsage().lightmaps);
    EXPECT_FALSE(provider->GetUsage().probes);

    GIRendererCaps headless;
    headless.headless = true;
    EXPECT_FALSE(provider->Supports(headless));
    EXPECT_TRUE(provider->Supports(GIRendererCaps{}));
}

TEST(SSGIProvider, WithoutAResultTheShaderGetsNoScreenData)
{
    RegisterBuiltinGIModels();
    std::unique_ptr<GIProvider> provider = GIRegistry::Get().Create("ssgi");
    ASSERT_NE(provider, nullptr);

    GIParams params;
    params.ssgi = true;
    provider->Bind(GIViewContext{}, params);

    EXPECT_TRUE(params.valid);
    EXPECT_FALSE(params.ssgi);
    EXPECT_FALSE(params.ssgiWorldFallback);
    EXPECT_FALSE(params.disableLightmap);
    EXPECT_FALSE(params.probes);

    provider->SetSettings(nlohmann::json::parse(R"({"fallback": "sky"})"));
    provider->Bind(GIViewContext{}, params);
    EXPECT_TRUE(params.disableLightmap);
}

TEST(SSGIProvider, SettingsGoThroughTheProvider)
{
    RegisterBuiltinGIModels();
    std::unique_ptr<GIProvider> provider = GIRegistry::Get().Create("ssgi");
    ASSERT_NE(provider, nullptr);

    provider->SetSettings(nlohmann::json::parse(R"({"quality": "low", "intensity": 2})"));
    const SSGISettings settings = SSGISettings::FromJson(provider->GetSettings());
    EXPECT_EQ(settings.quality, SSGIQuality::Low);
    EXPECT_FLOAT_EQ(settings.intensity, 2.0f);
    EXPECT_FALSE(provider->DescribeSettings().empty());
}
