#pragma once

#include <string>

#include "engine/renderer/rhi/instance_draw.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"

namespace Shard::Engine::Rendering {

    inline void BindInstanceFrame(Shader& shader, const InstanceFrame& frame)
    {
        if (shader.GetActiveUniformsMap().count("uFoliageCheap") != 0)
            shader.SetBool("uFoliageCheap", frame.cheapFoliage);
        if (shader.GetActiveUniformsMap().count("uInstanceClock") == 0)
            return;
        shader.SetVec4("uInstanceClock", glm::vec4(frame.time, frame.previousTime, frame.windScale, frame.windDirection));
        shader.SetVec3("uInstanceEye", frame.eye);
        shader.SetInt("uInteractorCount", int(frame.interactorCount));
        for (uint32_t i = 0; i < frame.interactorCount; ++i)
            shader.SetVec4("uInteractor" + std::to_string(i), frame.interactors[i]);
    }
}
