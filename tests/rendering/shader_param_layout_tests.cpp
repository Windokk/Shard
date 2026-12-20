#include <gtest/gtest.h>

#include "engine/renderer/rhi/shader/shader_param_layout.hpp"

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
