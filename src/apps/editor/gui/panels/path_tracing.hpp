#pragma once

#include <string>

#include "engine/renderer/frontend/pipelines/render_pipeline.hpp"
#include "engine/renderer/frontend/renderer.hpp"

// What the settings panels share about the path-traced render pipeline : it computes all the lighting, so picking it is picking the global illumination too
namespace Shard::Editor::GUI::PathTracing {

    inline constexpr const char* kPipeline = "path-traced";
    inline constexpr const char* kName = "Hardware path tracing";

    // A pipeline of that name, or a .renderpipeline asset of that type
    inline bool IsPathTraced(const std::string& pipeline)
    {
        for (const Engine::Rendering::RenderPipelineInfo& info : Engine::Rendering::RenderPipelineRegistry::Get().List())
            if (info.name == pipeline)
                return info.type == kPipeline;
        return false;
    }

    // Set by another panel to have Project Settings opened where the path tracer's settings are
    inline bool& SettingsRequested()
    {
        static bool requested = false;
        return requested;
    }

}
