#pragma once

#include <filesystem>
#include <string_view>

// `#include "engine:common/tiled_surface.glsl"` : a file of the engine's shaders, from a shader that lives anywhere (a plugin, a project). Both include
// resolvers (the OpenGL preprocessor and the Vulkan compiler) use this.
namespace Shard::Engine::Rendering::ShaderCompiler {

    inline constexpr std::string_view kEngineIncludePrefix = "engine:";

    inline bool IsEngineInclude(std::string_view include) { return include.substr(0, kEngineIncludePrefix.size()) == kEngineIncludePrefix; }

    // The folder "engine:" names, <engine resources>/shaders. Set once the resources are found (the engine, ShardShaderc).
    void SetEngineShaderRoot(const std::filesystem::path& root);

    // Empty when the root is not set or the path tries to leave it
    std::filesystem::path ResolveEngineInclude(std::string_view include);
}
