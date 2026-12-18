#include <gtest/gtest.h>

#include <string>

#include "engine/renderer/features/gi/gi_registry.hpp"

using namespace Shard::Engine::Rendering;

namespace {

    class FakeProvider final : public GIProvider
    {
        public:

            explicit FakeProvider(std::string id) : m_Id(std::move(id)) {}

            const char* GetId() const override { return m_Id.c_str(); }
            const char* GetShaderDefine() const override { return "SHARD_GI_MODEL_FAKE"; }

        private:

            std::string m_Id;
    };

    // A private registry per test : the global one holds the built-in models.
    struct ScopedModel
    {
        explicit ScopedModel(const std::string& id) : id(id)
        {
            GIRegistry::Get().RegisterModel(id, "test model", [id]() { return std::make_unique<FakeProvider>(id); });
        }
        ~ScopedModel() { GIRegistry::Get().UnregisterModel(id); }
        std::string id;
    };

}

TEST(GIRegistry, CreatesARegisteredModel)
{
    ScopedModel model("test_gi_a");
    ASSERT_TRUE(GIRegistry::Get().Has("test_gi_a"));

    std::unique_ptr<GIProvider> provider = GIRegistry::Get().Create("test_gi_a");
    ASSERT_NE(provider, nullptr);
    EXPECT_STREQ(provider->GetId(), "test_gi_a");
    EXPECT_STREQ(provider->GetShaderDefine(), "SHARD_GI_MODEL_FAKE");
}

TEST(GIRegistry, UnknownIdGivesNothing)
{
    EXPECT_FALSE(GIRegistry::Get().Has("test_gi_missing"));
    EXPECT_EQ(GIRegistry::Get().Create("test_gi_missing"), nullptr);
    EXPECT_FALSE(GIRegistry::Get().UnregisterModel("test_gi_missing"));
}

TEST(GIRegistry, EveryCreateIsANewInstance)
{
    ScopedModel model("test_gi_b");
    std::unique_ptr<GIProvider> first = GIRegistry::Get().Create("test_gi_b");
    std::unique_ptr<GIProvider> second = GIRegistry::Get().Create("test_gi_b");
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    EXPECT_NE(first.get(), second.get());
}

TEST(GIRegistry, RegisteringAgainReplaces)
{
    ScopedModel model("test_gi_c");
    GIRegistry::Get().RegisterModel("test_gi_c", "replaced", []() { return std::make_unique<FakeProvider>("test_gi_c_v2"); });
    EXPECT_STREQ(GIRegistry::Get().Create("test_gi_c")->GetId(), "test_gi_c_v2");

    int count = 0;
    for (const GIModelInfo& info : GIRegistry::Get().List())
        count += info.id == "test_gi_c";
    EXPECT_EQ(count, 1);
}

TEST(GIRegistry, ListIsSortedAndUnregisterRemoves)
{
    ScopedModel b("test_gi_list_b");
    ScopedModel a("test_gi_list_a");

    std::vector<GIModelInfo> list = GIRegistry::Get().List();
    for (size_t i = 1; i < list.size(); i++)
        EXPECT_LT(list[i - 1].id, list[i].id);

    EXPECT_TRUE(GIRegistry::Get().UnregisterModel("test_gi_list_a"));
    EXPECT_FALSE(GIRegistry::Get().Has("test_gi_list_a"));
}

TEST(GIProvider, DefaultsAreNeutral)
{
    FakeProvider provider("x");
    const GICapabilities caps = provider.GetCapabilities();
    EXPECT_FALSE(caps.needsDepthNormals || caps.needsGBuffer || caps.needsVelocity || caps.needsColorHistory || caps.needsRaytraceScene);
    EXPECT_EQ(provider.GetBaker(), nullptr);
    EXPECT_TRUE(provider.GetSettings().is_object());
    EXPECT_TRUE(provider.DescribeSettings().empty());

    GIRendererCaps run;
    EXPECT_TRUE(provider.Supports(run));
    run.headless = true;
    EXPECT_FALSE(provider.Supports(run));
}

TEST(GIProvider, DefaultBindReportsWhetherLightmapsAreRead)
{
    FakeProvider reads("reads");
    GIParams params;
    params.probes = true;
    params.volumeCount = 2;
    reads.Bind(GIViewContext{}, params);
    EXPECT_TRUE(params.valid);
    EXPECT_FALSE(params.disableLightmap);
    EXPECT_FALSE(params.probes);          // a bind starts from nothing
    EXPECT_EQ(params.volumeCount, 0);

    GIParams off;
    std::unique_ptr<GIProvider> offProvider;
    RegisterBuiltinGIModels();
    offProvider = GIRegistry::Get().Create("off");
    ASSERT_NE(offProvider, nullptr);
    offProvider->Bind(GIViewContext{}, off);
    EXPECT_TRUE(off.disableLightmap);
    EXPECT_FALSE(off.probes);

    GIParams baked;
    GIRegistry::Get().Create("baked")->Bind(GIViewContext{}, baked);
    EXPECT_FALSE(baked.disableLightmap);
    EXPECT_FALSE(baked.probes);
}
