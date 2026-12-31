#include "occlusion_culling_manager.hpp"

#include "engine/world/engine.hpp"

#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/material/material.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh.hpp"
#include "engine/renderer/rhi/instance_draw.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"
#include "engine/renderer/rhi/shader/compute_shader.hpp"
#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"

#include "engine/core/config/cvar.hpp"
#include "engine/core/diagnostics/logger.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Shard::Engine::Rendering {

    static_assert(sizeof(glm::mat4) == 64 && sizeof(glm::vec4) == 16 && sizeof(glm::uvec4) == 16,
        "InstanceGPU must stay tightly packed to match occlusion_cull.comp's std430 Instance");

    namespace {

        // Each pass builds a pyramid of its depth and runs two culling dispatches : a small scene draws faster than that
        Core::CVar<int> cvMinTriangles("render.occlusion_min_triangles", 250000,
            "A pass that submits fewer triangles than this draws them all, without the GPU occlusion culling (0 : always cull)");

        // Stops counting at `enough`
        bool SubmitsTriangles(const std::vector<DrawCommand>& drawList, uint64_t enough)
        {
            uint64_t triangles = 0;
            for (const DrawCommand& command : drawList)
            {
                const uint32_t instances = command.instances ? command.instances->Count() : 1u;
                triangles += uint64_t(command.indexCount / 3) * instances;
                if (triangles >= enough)
                    return true;
            }
            return false;
        }

        std::shared_ptr<ComputePipeline> MakePipeline(IRenderContext* renderer, const std::shared_ptr<ComputeShader>& shader, const char* debugName)
        {
            ComputePipelineSpecifications specs;
            specs.shader = shader;
            specs.debugName = debugName;
            return renderer->GetOrAddComputePipeline(specs);
        }

        uint32_t NextPowerOfTwo(uint32_t value)
        {
            uint32_t result = 1;
            while (result < value)
                result <<= 1;
            return result;
        }
    }

    void OcclusionCullingManager::Init(IRenderContext* renderer, ScreenSpaceService* screenSpace)
    {
        m_Renderer = renderer;
        m_ScreenSpace = screenSpace;
        m_Ready = false;

        Filesystem::Path resRoot = Core::GetEngine().GetFileManager()->GetEngineResRoot();

        m_CullShader = ComputeShader::Create(resRoot / "shaders/compute/culling/occlusion_cull.comp");

        // ComputeShader::Create returns an object even if the file is missing, and dispatching it is a silent no-op.
        const auto loaded = [](const std::shared_ptr<ComputeShader>& shader) { return shader && !shader->GetShaderName().empty(); };

        if (!m_ScreenSpace || !m_ScreenSpace->IsReady() || !loaded(m_CullShader))
        {
            DEBUG_ERROR("OcclusionCullingManager : failed to load shaders/compute/culling/occlusion_cull.comp or the Hi-Z service - GPU occlusion culling is disabled "
                "(is engine_resources up to date next to the executable?)");
            return;
        }

        m_CullPipeline = MakePipeline(renderer, m_CullShader, "OcclusionCull");

        m_Ready = m_CullPipeline != nullptr;
    }

    bool OcclusionCullingManager::IsCullable(const DrawCommand& command)
    {
        return !command.fullscreenTri
            && command.mesh
            && !command.surface          // its tiles are instanced, and already selected for the frustum
            && command.material
            && command.indexCount > 0
            && command.material->GetOpacity() != Opacity::Translucent;
    }

    void OcclusionCullingManager::EnsureCapacity(PassState& pass, uint32_t slots, bool& instancesDirty)
    {
        if (slots <= pass.capacity)
            return;

        const uint32_t capacity = std::max(64u, NextPowerOfTwo(slots));

        const size_t previousSize = pass.cpuInstances.size();
        pass.cpuInstances.resize(capacity);
        std::memset(pass.cpuInstances.data() + previousSize, 0, (capacity - previousSize) * sizeof(InstanceGPU));

        std::vector<uint32_t> zeroState(capacity, 0u);
        std::vector<uint32_t> zeroCommands((size_t)capacity * 5, 0u);

        pass.instances = StorageBuffer::Create(capacity * (uint32_t)sizeof(InstanceGPU));
        pass.state = StorageBuffer::Create(capacity * (uint32_t)sizeof(uint32_t));
        pass.commands = StorageBuffer::Create(capacity * 5 * (uint32_t)sizeof(uint32_t));

        pass.state->SetData(zeroState.data(), capacity * (uint32_t)sizeof(uint32_t));
        pass.commands->SetData(zeroCommands.data(), capacity * 5 * (uint32_t)sizeof(uint32_t));

        pass.capacity = capacity;
        instancesDirty = true;
    }

    bool OcclusionCullingManager::EnsureHiZ(PassState& pass, uint32_t width, uint32_t height)
    {
        return m_ScreenSpace->EnsureHiZ(pass.hiz, width, height, HiZMode::Farthest);
    }

    void OcclusionCullingManager::DispatchCull(const std::string& passKey, PassState& pass, const glm::mat4& viewProj, int phase, StorageBuffer* instanceArgs)
    {
        m_CullPipeline->Bind();

        // read only for the draws that name a slot in it (draw.w) ; otherwise any buffer will do
        (instanceArgs ? instanceArgs : pass.state.get())->Bind(kInstanceArgsBinding);

        pass.instances->Bind(kInstanceBinding);
        pass.state->Bind(kStateBinding);
        pass.commands->Bind(kCommandBinding);
        pass.hiz.texture->Bind(kHiZUnit);

        m_CullShader->SetMat4("viewProj", viewProj);
        m_CullShader->SetInt("instanceCount", (int)pass.slotCount);
        m_CullShader->SetInt("phase", phase);
        m_CullShader->SetInt("hizLevels", (int)pass.hiz.levels);
        m_CullShader->SetInt("hizSizeX", (int)pass.hiz.width);
        m_CullShader->SetInt("hizSizeY", (int)pass.hiz.height);

        MemoryBarrierBit barriers = MemoryBarrierBit::ShaderStorage | MemoryBarrierBit::Command;
        if (m_CollectStats)
            barriers = barriers | MemoryBarrierBit::BufferUpdate;

        m_Renderer->DispatchCompute(m_CullPipeline, (pass.slotCount + 63) / 64, 1, 1, barriers);

        if (m_CollectStats)
        {
            std::vector<uint32_t> commands((size_t)pass.slotCount * 5);
            pass.commands->GetData(commands.data(), (uint32_t)(commands.size() * sizeof(uint32_t)));

            PassStats& stats = m_Stats[passKey];
            uint32_t drawn = 0;
            uint64_t triangles = 0;
            for (uint32_t slot = 0; slot < pass.slotCount; slot++)
            {
                if (commands[slot * 5 + 1] != 0)
                {
                    drawn++;
                    triangles += uint64_t(commands[slot * 5] / 3) * commands[slot * 5 + 1];
                }
            }

            if (phase == 1)
            {
                stats = PassStats{};
                stats.cullableCommands = (uint32_t)pass.slotOf.size();
                for (const InstanceGPU& instance : pass.cpuInstances)
                    if (instance.boundsMin.w > 0.5f)
                        stats.trianglesCullable += uint64_t(instance.draw.x / 3) * instance.draw.z;
                stats.drawnInPhase1 = drawn;
                stats.trianglesDrawn = triangles;
            }
            else
            {
                stats.drawnInPhase2 = drawn;
                stats.trianglesDrawn += triangles;
            }
        }
    }

    void OcclusionCullingManager::BuildHiZ(PassState& pass, const Target& target)
    {
        HiZSource source;
        source.depthTexture = target.depthTexture;
        source.multisampled = target.multisampled;
        source.samples = target.samples;
        m_ScreenSpace->BuildHiZ(pass.hiz, source);
    }

    bool OcclusionCullingManager::PrepareFirstPhase(const std::string& passKey, std::vector<DrawCommand>& drawList, const glm::mat4& viewProj, const Target& target,
                                                    StorageBuffer* instanceArgs)
    {
        if (!m_Ready || target.width == 0 || target.height == 0 || target.depthTexture == 0)
            return false;

        if (!SubmitsTriangles(drawList, uint64_t(std::max(cvMinTriangles.Get(), 0))))
        {
            m_Stats.erase(passKey);
            return false;
        }

        PassState& pass = m_Passes[passKey];
        pass.frame++;

        bool instancesDirty = false;
        size_t found = 0;

        for (DrawCommand& command : drawList)
        {
            if (!IsCullable(command))
            {
                command.cullSlot = -1;
                continue;
            }

            uint32_t slot;
            auto it = pass.slotOf.find(command.commandID);
            if (it != pass.slotOf.end())
            {
                slot = it->second;
            }
            else
            {
                if (!pass.freeSlots.empty())
                {
                    slot = pass.freeSlots.back();
                    pass.freeSlots.pop_back();
                }
                else
                {
                    slot = pass.slotCount++;
                }
                pass.slotOf.emplace(command.commandID, slot);
            }

            if (slot >= pass.cpuInstances.size())
            {
                const size_t previousSize = pass.cpuInstances.size();
                pass.cpuInstances.resize((size_t)slot + 1);
                std::memset(pass.cpuInstances.data() + previousSize, 0, (pass.cpuInstances.size() - previousSize) * sizeof(InstanceGPU));
            }
            if (slot >= pass.lastSeen.size())
                pass.lastSeen.resize((size_t)slot + 1, 0u);
            pass.lastSeen[slot] = pass.frame;

            InstanceGPU instance;
            std::memset(&instance, 0, sizeof(instance));
            instance.model = command.modelMatrix;
            instance.boundsMin = glm::vec4(command.boundsMin, 1.0f);
            instance.boundsMax = glm::vec4(command.boundsMax, 0.0f);
            // a lower level of detail draws nothing without the per-instance culling
            const uint32_t instanceCount = !command.instances ? 1u : command.instanceLod > 0 ? 0u : command.instances->Count();
            const uint32_t culledSlot = instanceArgs && command.instances && command.instanceArgs >= 0 ? uint32_t(command.instanceArgs) + 1u : 0u;
            instance.draw = glm::uvec4(command.indexCount, command.indexOffset, instanceCount, culledSlot);

            if (std::memcmp(&pass.cpuInstances[slot], &instance, sizeof(InstanceGPU)) != 0)
            {
                pass.cpuInstances[slot] = instance;
                instancesDirty = true;
            }

            command.cullSlot = (int32_t)slot;
            found++;
        }

        if (pass.slotOf.size() != found)
        {
            for (auto it = pass.slotOf.begin(); it != pass.slotOf.end();)
            {
                if (pass.lastSeen[it->second] == pass.frame)
                {
                    ++it;
                    continue;
                }

                std::memset(&pass.cpuInstances[it->second], 0, sizeof(InstanceGPU));
                pass.freeSlots.push_back(it->second);
                instancesDirty = true;
                it = pass.slotOf.erase(it);
            }
        }

        if (found == 0)
            return false;

        EnsureCapacity(pass, pass.slotCount, instancesDirty);
        if (!EnsureHiZ(pass, target.width, target.height))
            return false;

        if (instancesDirty)
            pass.instances->SetData(pass.cpuInstances.data(), pass.capacity * (uint32_t)sizeof(InstanceGPU));

        DispatchCull(passKey, pass, viewProj, 1, instanceArgs);
        return true;
    }

    void OcclusionCullingManager::PrepareSecondPhase(const std::string& passKey, const glm::mat4& viewProj, const Target& target,
                                                     StorageBuffer* instanceArgs)
    {
        auto it = m_Passes.find(passKey);
        if (it == m_Passes.end())
            return;

        PassState& pass = it->second;

        BuildHiZ(pass, target);
        DispatchCull(passKey, pass, viewProj, 2, instanceArgs);
    }

    const OcclusionCullingManager::PassStats* OcclusionCullingManager::GetStats(const std::string& passKey) const
    {
        auto it = m_Stats.find(passKey);
        return it == m_Stats.end() ? nullptr : &it->second;
    }

    uint32_t OcclusionCullingManager::GetIndirectBuffer(const std::string& passKey) const
    {
        auto it = m_Passes.find(passKey);
        if (it == m_Passes.end() || !it->second.commands)
            return 0;

        return it->second.commands->GetHandle();
    }

    void OcclusionCullingManager::Forget(const std::string& passKey)
    {
        m_Passes.erase(passKey);
        m_Stats.erase(passKey);
    }
}
