#pragma once

#include <string>
#include <vector>

namespace Shard::Engine::Rendering {

    struct ShaderParamLayoutEntry
    {
        std::string name;
        std::string group;
        std::string tooltip;
    };

    // `// @group Name` opens a group for the uniforms and samplers that follow, `// @group` alone closes it.
    // The comment after a declaration becomes its tooltip.
    std::vector<ShaderParamLayoutEntry> ParseShaderParamLayout(const std::string& source);

}
