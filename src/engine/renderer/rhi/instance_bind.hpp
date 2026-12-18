#pragma once

#include <string>

#include "engine/renderer/rhi/instance_draw.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"

namespace Shard::Engine::Rendering {

    // What a draw of an instance batch binds besides the transforms : the custom data, and whether the draw turns its instances to the camera. `batchOrigin` is the
    // batch's place in render space (the translation of its model matrix).
    inline void BindInstanceExtras(Shader& shader, const InstanceDraw& instances, bool billboard, const glm::vec3& eye, const glm::vec3& batchOrigin)
    {
        const auto& active = shader.GetActiveUniformsMap();
        if (active.count("uInstanceHasCustom") != 0)
            shader.SetBool("uInstanceHasCustom", instances.customBuffer != nullptr);
        if (instances.customBuffer)
            instances.customBuffer->Bind(InstanceDraw::kCustomBinding);
        else
            instances.buffer->Bind(InstanceDraw::kCustomBinding);
        if (active.count("uInstanceBillboard") != 0) {
            shader.SetBool("uInstanceBillboard", billboard);
            shader.SetVec3("uImpostorCenter", instances.impostorCenter);
            shader.SetVec3("uInstanceEyeLocal", eye - batchOrigin);
        }
    }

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
        if (shader.GetActiveUniformsMap().count("uWindZoneCount") != 0) {
            shader.SetInt("uWindZoneCount", int(frame.windZoneCount));
            for (uint32_t i = 0; i < frame.windZoneCount; ++i) {
                shader.SetVec4("uWindZoneA" + std::to_string(i), frame.windZones[i][0]);
                shader.SetVec4("uWindZoneB" + std::to_string(i), frame.windZones[i][1]);
            }
            shader.SetVec2("uWindGust", glm::vec2(frame.gust, 1.0f / std::max(frame.gustScale, 1.0f)));
        }
    }
}
