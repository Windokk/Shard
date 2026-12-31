#ifdef SHARD_HAS_RTXGI

#include <gtest/gtest.h>

#include <filesystem>
#include <random>
#include <string>

#include "engine/renderer/features/gi/gi_registry.hpp"
#include "engine/renderer/rhi/shader_compiler/shader_compiler.hpp"

using namespace Shard::Engine::Rendering;
using namespace Shard::Engine::Rendering::ShaderCompiler;

TEST(RTXGIProvider, IsRegisteredAndDeclaresWhatItNeeds)
{
    RegisterBuiltinGIModels();

    ASSERT_TRUE(GIRegistry::Get().Has("rtxgi"));
    std::unique_ptr<GIProvider> provider = GIRegistry::Get().Create("rtxgi");
    ASSERT_NE(provider, nullptr);

    EXPECT_STREQ(provider->GetId(), "rtxgi");
    EXPECT_STREQ(provider->GetShaderDefine(), "SHARD_GI_MODEL_RTXGI");
    EXPECT_TRUE(provider->GetCapabilities().needsRaytraceScene);
    EXPECT_TRUE(provider->GetUsage().probes);

    GIRendererCaps headless;
    headless.headless = true;
    EXPECT_FALSE(provider->Supports(headless));
}

TEST(RTXGIShaders, TheRayDataVariantOfTheTraceCompiles)
{
    ProgramFiles trace;
    trace.name = "probe_trace";
    trace.stages[static_cast<size_t>(ShaderStageKind::Compute)] =
        std::filesystem::path(SHARD_SOURCE_DIR) / "resources/engine_resources/shaders/compute/probes/probe_trace.comp";

    Options options;
    options.defines.emplace_back("SHARD_RTXGI", "1");

    const Result result = CompileProgramFiles(trace, options);
    EXPECT_TRUE(result.ok) << result.log;
}

// The wrappers next to a copy of the SDK, in the layout that cmake/ShardRTXGI.cmake makes in the build folder
TEST(RTXGIShaders, TheSDKShadersCompileThroughTheWrappers)
{
    if (FindSlangCompiler().empty())
        GTEST_SKIP() << "slangc was not found";

    namespace fs = std::filesystem;
    const fs::path source = SHARD_SOURCE_DIR;
    const fs::path temp = fs::temp_directory_path() / ("shard_rtxgi_" + std::to_string(std::random_device{}()));

    for (const auto& [from, to] : { std::pair{ source / "src/engine/renderer/features/gi/rtxgi/shaders", temp / "compute/rtxgi" },
                                    std::pair{ source / "submodules/RTXGI-DDGI/rtxgi-sdk/shaders", temp / "rtxgi-sdk/shaders" },
                                    std::pair{ source / "submodules/RTXGI-DDGI/rtxgi-sdk/include", temp / "rtxgi-sdk/include" } })
    {
        fs::create_directories(to.parent_path());
        fs::copy(from, to, fs::copy_options::recursive);
    }

    const std::vector<ProgramFiles> programs = FindPrograms(temp / "compute/rtxgi");
    EXPECT_EQ(programs.size(), 4u);
    for (const ProgramFiles& program : programs)
    {
        const Result result = CompileProgramFiles(program);
        EXPECT_TRUE(result.ok) << program.name << "\n" << result.log;
    }

    std::error_code ignored;
    fs::remove_all(temp, ignored);
}

#endif
