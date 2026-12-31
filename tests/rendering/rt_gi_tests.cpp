#include <gtest/gtest.h>

#include <filesystem>

#include <nlohmann/json.hpp>

#include "engine/renderer/features/gi/gi_registry.hpp"
#include "engine/renderer/features/gi/rt_manager.hpp"
#include "engine/renderer/rhi/shader_compiler/shader_compiler.hpp"

using namespace Shard::Engine::Rendering;
using namespace Shard::Engine::Rendering::ShaderCompiler;

TEST(RTProvider, IsRegisteredAndNeedsRayQueriesAndADeferredPipeline)
{
    RegisterBuiltinGIModels();

    ASSERT_TRUE(GIRegistry::Get().Has("rt"));
    std::unique_ptr<GIProvider> provider = GIRegistry::Get().Create("rt");
    ASSERT_NE(provider, nullptr);

    EXPECT_STREQ(provider->GetId(), "rt");
    EXPECT_STREQ(provider->GetShaderDefine(), "SHARD_GI_MODEL_RT");

    GIRendererCaps caps;
    caps.rayQuery = true;
    caps.bindlessTextures = true;
    caps.compute = true;
    caps.deferred = true;
    EXPECT_TRUE(provider->Supports(caps));

    GIRendererCaps without = caps;
    without.rayQuery = false;       // OpenGL, or a GPU without VK_KHR_ray_query
    EXPECT_FALSE(provider->Supports(without));

    without = caps;
    without.deferred = false;
    EXPECT_FALSE(provider->Supports(without));
}

TEST(RTSettings, AreClampedAndSurviveARoundTrip)
{
    const RTSettings settings = RTSettings::FromJson({{"samples", 100}, {"bounces", 0}, {"intensity", 2.5}, {"history", -3}, {"filterPasses", 9}, {"debug", "noisy"}});
    EXPECT_EQ(settings.samples, 8);
    EXPECT_EQ(settings.bounces, 1);
    EXPECT_FLOAT_EQ(settings.intensity, 2.5f);
    EXPECT_EQ(settings.history, 1);
    EXPECT_EQ(settings.filterPasses, 5);
    EXPECT_EQ(settings.debug, RTDebug::Noisy);

    // The last frame's light is reused unless it is turned off, and only by a boolean
    EXPECT_TRUE(RTSettings{}.feedback);
    EXPECT_FALSE(RTSettings::FromJson({{"feedback", false}}).feedback);
    EXPECT_TRUE(RTSettings::FromJson({{"feedback", 0}}).feedback);
    EXPECT_EQ(RTSettings{}.bounces, 2);

    // So is the accumulation in the world
    EXPECT_TRUE(RTSettings{}.cache);
    EXPECT_FALSE(RTSettings::FromJson({{"cache", false}}).cache);
    EXPECT_TRUE(RTSettings::FromJson({{"cache", 0}}).cache);

    EXPECT_EQ(RTSettings::FromJson(settings.ToJson()).ToJson(), settings.ToJson());
    EXPECT_EQ(RTSettings::FromJson(nlohmann::json::object()).ToJson(), RTSettings{}.ToJson());
}

TEST(RTSettings, QualityPresetsCapWhatRuns)
{
    RTSettings asked;
    asked.samples = 8;
    asked.bounces = 4;
    asked.filterPasses = 5;

    RTSettings effective;
    EXPECT_FALSE(asked.Capped(0, effective));

    ASSERT_TRUE(asked.Capped(1, effective));
    EXPECT_EQ(effective.samples, 1);
    EXPECT_EQ(effective.bounces, 1);
    EXPECT_EQ(effective.filterPasses, 3);

    ASSERT_TRUE(asked.Capped(2, effective));
    EXPECT_EQ(effective.samples, 1);
    EXPECT_EQ(effective.bounces, 2);

    ASSERT_TRUE(asked.Capped(4, effective));
    EXPECT_EQ(effective.ToJson(), asked.ToJson());
}

// The passes that fill and read the accumulation in the world see the same table, in both of their variants
TEST(RTShaders, TheAccumulationInTheWorldIsOneStorageBuffer)
{
    for (const char* name : {"rt_cache", "rt_temporal"})
    {
        ProgramFiles files;
        files.name = name;
        files.stages[static_cast<size_t>(ShaderStageKind::Compute)] =
            std::filesystem::path(SHARD_SOURCE_DIR) / "resources/engine_resources/shaders/compute/rt" / (std::string(name) + ".comp");

        for (const bool multisampled : {false, true})
        {
            Options options;
            if (multisampled)
                options.defines.emplace_back("SHARD_GBUFFER_MS", "1");

            const Result result = CompileProgramFiles(files, options);
            ASSERT_TRUE(result.ok) << name << " : " << result.log;

            int tables = 0;
            for (const ReflectedBinding& binding : result.binary.reflection.bindings)
                if (binding.set == BindingSets::StorageBuffers && binding.binding == 14u)
                    tables++;
            EXPECT_EQ(tables, 1) << name;
        }
    }
}

// The structure has to reach the shader as a descriptor. Built from a device address instead, glslang's relaxed Vulkan rules turn it into a variable nothing is bound to,
// which compiles without an error and loses the device at the first dispatch.
TEST(RTShaders, TheAccelerationStructureIsABindingOfTheStorageBufferSet)
{
    ProgramFiles trace;
    trace.name = "rt_trace";
    trace.stages[static_cast<size_t>(ShaderStageKind::Compute)] =
        std::filesystem::path(SHARD_SOURCE_DIR) / "resources/engine_resources/shaders/compute/rt/rt_trace.comp";

    for (const bool multisampled : {false, true})
    {
        Options options;
        if (multisampled)
            options.defines.emplace_back("SHARD_GBUFFER_MS", "1");

        const Result result = CompileProgramFiles(trace, options);
        ASSERT_TRUE(result.ok) << result.log;

        int structures = 0;
        for (const ReflectedBinding& binding : result.binary.reflection.bindings)
        {
            if (binding.kind != BindingKind::AccelerationStructure)
                continue;

            structures++;
            EXPECT_EQ(binding.set, BindingSets::StorageBuffers);
            EXPECT_EQ(binding.binding, 13u);
        }
        EXPECT_EQ(structures, 1);
    }
}
