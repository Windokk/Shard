#include <gtest/gtest.h>

#include "engine/renderer/rhi/shader/glsl_preprocessor.hpp"
#include "engine/renderer/rhi/shader/shader_param_layout.hpp"

#include <map>

using namespace Shard::Engine::Rendering;

TEST(ShaderParamLayout, GroupsFollowTheAnnotation)
{
    const auto entries = ParseShaderParamLayout(
        "uniform float opacity;\n"
        "// @group Subsurface\n"
        "uniform float subsurface;   // How much light scatters\n"
        "layout(binding = 20) uniform sampler2D subsurfaceMap;\n"
        "// @group Glass\n"
        "uniform vec3 attenuationColor;\n"
        "// @group\n"
        "uniform float after;\n");

    ASSERT_EQ(entries.size(), 5u);
    EXPECT_EQ(entries[0].name, "opacity");
    EXPECT_EQ(entries[0].group, "");
    EXPECT_EQ(entries[1].name, "subsurface");
    EXPECT_EQ(entries[1].group, "Subsurface");
    EXPECT_EQ(entries[1].tooltip, "How much light scatters");
    EXPECT_EQ(entries[2].name, "subsurfaceMap");
    EXPECT_EQ(entries[2].group, "Subsurface");
    EXPECT_EQ(entries[3].group, "Glass");
    EXPECT_EQ(entries[4].group, "");
}

TEST(ShaderParamLayout, IgnoresOtherLinesAndHandlesArrays)
{
    const auto entries = ParseShaderParamLayout(
        "// @group G\n"
        "float uniformScale = 1.0;\n"
        "uniform float weights[4];\n"
        "uniform vec2 offset = vec2(0.0);\n"
        "void main() { }\n");

    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[0].name, "weights");
    EXPECT_EQ(entries[0].group, "G");
    EXPECT_EQ(entries[1].name, "offset");
}

TEST(ShaderParamLayout, LitShaderGroupsItsParameters)
{
    const std::string path = std::string(SHARD_SOURCE_DIR) + "/resources/engine_resources/shaders/mesh/lit.frag";
    std::map<std::string, std::string> groups;
    for (const auto& entry : ParseShaderParamLayout(ResolveGLSLIncludes(Shard::Engine::Filesystem::Path(path))))
        groups[entry.name] = entry.group;

    for (const char* name : { "instanceVariation", "foliageNormal", "foliageGradient", "foliageRootShade", "foliageGroundBlend" })
        EXPECT_EQ(groups.at(name), "Foliage") << name;
    EXPECT_EQ(groups.at("rc_intensity"), "RC");
    EXPECT_EQ(groups.at("ssrIntensity"), "SSR");
    EXPECT_EQ(groups.at("clearcoat"), "Clear coat");
    EXPECT_EQ(groups.at("emissive"), "Emissive");
    EXPECT_EQ(groups.at("translucency"), "");
    EXPECT_EQ(groups.at("albedo"), "");
    EXPECT_EQ(groups.at("normalStrength"), "");
}
