#include "instance_culling_manager.hpp"

#include "engine/world/engine.hpp"

#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh_lod.hpp"
#include "engine/renderer/rhi/shader/compute_shader.hpp"
#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"

#include "engine/core/diagnostics/logger.hpp"

#include <algorithm>

namespace Shard::Engine::Rendering {

    namespace {

        constexpr size_t kMinLodTriangles = 300;        // a mesh below this is drawn as it is
        // Projected radius of an instance, in half screen heights, under which the next level takes over
        constexpr float kLodSizes[InstanceCullingManager::kMaxLods - 1] = { 0.25f, 0.08f };
        constexpr uint32_t kArgWords = 5;

        uint32_t NextPowerOfTwo(uint32_t value)
        {
            uint32_t result = 64;
            while (result < value)
                result <<= 1;
            return result;
        }
    }

    void InstanceCullingManager::Init(IRenderContext* renderer)
    {
        m_Renderer = renderer;
        m_Ready = false;

        const Filesystem::Path resRoot = Core::GetEngine().GetFileManager()->GetEngineResRoot();
        m_Shader = ComputeShader::Create(resRoot / "shaders/compute/culling/instance_cull.comp");

        if (!m_Shader || m_Shader->GetShaderName().empty())
        {
            DEBUG_ERROR("InstanceCullingManager : failed to load shaders/compute/culling/instance_cull.comp - instances are drawn without culling");
            return;
        }

        ComputePipelineSpecifications specs;
        specs.shader = m_Shader;
        specs.debugName = "InstanceCull";
        m_Pipeline = renderer->GetOrAddComputePipeline(specs);
        m_Ready = m_Pipeline != nullptr;
    }

    const std::vector<std::shared_ptr<Mesh>>& InstanceCullingManager::LodsOf(const std::shared_ptr<Mesh>& mesh)
    {
        static const std::vector<std::shared_ptr<Mesh>> none;
        if (!m_Ready || !mesh || mesh->GetSkin() || mesh->IsSkinnable() || mesh->GetIndexCount() / 3 < kMinLodTriangles)
            return none;

        const auto found = m_Lods.find(mesh.get());
        if (found != m_Lods.end() && found->second.source.lock() == mesh)
            return found->second.levels;

        if (!mesh->IsResident())
            return none;        // tried again with the next instances of this mesh
        const std::shared_ptr<const MeshCPUCopy> copy = mesh->AcquireCPUData();
        if (!copy)
            return none;

        for (auto it = m_Lods.begin(); it != m_Lods.end();)
            it = it->second.source.expired() ? m_Lods.erase(it) : std::next(it);

        MeshCPUData source;
        source.vertices = copy->vertices;
        source.indices = copy->indices;
        source.submeshes = mesh->GetSubMeshes();
        source.layout = mesh->GetVertexLayout();
        source.lightmapTiles = mesh->GetLightmapTiles();
        source.success = true;

        LodEntry& entry = m_Lods[mesh.get()];
        entry.source = mesh;
        entry.levels.clear();
        std::string sizes = std::to_string(source.indices.size() / 3);
        for (const MeshCPUData& data : BuildMeshLods(source, { { 0.25f, 0.5f, 1.7f }, { 0.08f, 0.2f, 2.8f } }))
        {
            std::shared_ptr<Mesh> level = Mesh::Create();
            if (!level)
                break;
            level->SetAssetID(mesh->GetAssetID());      // its draw commands are told apart by their index, after those of the source
            level->CreateFromData(data);
            entry.levels.push_back(std::move(level));
            sizes += " / " + std::to_string(data.indices.size() / 3);
        }
        if (!entry.levels.empty())
            DEBUG_INFO("Instance levels of detail : ", sizes, " triangles");
        return entry.levels;
    }

    bool InstanceCullingManager::Prepare(const std::string& key, std::vector<DrawCommand>& drawList, const View& view)
    {
        if (!m_Ready)
            return false;

        ViewState& state = m_Views[key];
        const bool computed = state.frame == m_Frame;

        std::vector<const DrawCommand*> batches;        // one command of each batch, in the list's order
        uint32_t visibleCount = 0, drawCount = 0;
        if (!computed)
        {
            state.batches.clear();
            for (const DrawCommand& command : drawList)
            {
                const InstanceDraw* instances = command.instances.get();
                if (!instances || instances->Count() == 0 || !instances->buffer)
                    continue;
                const auto [it, added] = state.batches.try_emplace(instances);
                if (!added)
                    continue;
                Batch& batch = it->second;
                batch.count = instances->Count();
                batch.lods = std::clamp(instances->lodCount, 1u, kMaxLods);
                batch.submeshes = std::max(instances->submeshCount, 1u);
                batch.firstVisible = visibleCount;
                batch.firstDraw = drawCount;
                visibleCount += batch.count * batch.lods;
                drawCount += batch.lods * batch.submeshes;
                batches.push_back(&command);
            }
        }

        for (DrawCommand& command : drawList)
        {
            command.instanceArgs = -1;
            if (!command.instances)
                continue;
            const auto it = state.batches.find(command.instances.get());
            if (it == state.batches.end() || command.instanceLod >= it->second.lods || command.instanceSubmesh >= it->second.submeshes)
                continue;
            command.instanceArgs = int32_t(it->second.firstDraw + command.instanceLod * it->second.submeshes + command.instanceSubmesh);
        }

        if (computed)
            return !state.batches.empty();
        state.frame = m_Frame;
        if (batches.empty())
            return false;

        if (visibleCount > state.visibleCapacity || !state.visible)
        {
            state.visibleCapacity = NextPowerOfTwo(visibleCount);
            state.visible = StorageBuffer::Create(state.visibleCapacity * uint32_t(sizeof(uint32_t)));
        }
        if (drawCount > state.drawCapacity || !state.args)
        {
            state.drawCapacity = NextPowerOfTwo(drawCount);
            state.args = StorageBuffer::Create(state.drawCapacity * kArgWords * uint32_t(sizeof(uint32_t)));
        }

        // count, instanceCount (the compute pass counts it), firstIndex, baseVertex, baseInstance
        state.argData.assign(size_t(state.drawCapacity) * kArgWords, 0u);
        for (const DrawCommand& command : drawList)
        {
            if (command.instanceArgs < 0)
                continue;
            state.argData[size_t(command.instanceArgs) * kArgWords + 0] = command.indexCount;
            state.argData[size_t(command.instanceArgs) * kArgWords + 2] = command.indexOffset;
        }
        state.args->SetData(state.argData.data(), uint32_t(state.argData.size() * sizeof(uint32_t)));

        m_Pipeline->Bind();
        for (const DrawCommand* command : batches)
        {
            const InstanceDraw& instances = *command->instances;
            const Batch& batch = state.batches.at(&instances);

            instances.buffer->Bind(InstanceDraw::kBinding);
            state.visible->Bind(InstanceDraw::kVisibleBinding);
            state.args->Bind(kArgsBinding);

            m_Shader->SetMat4("uModel", command->modelMatrix);
            for (int i = 0; i < 6; ++i)
                m_Shader->SetVec4("uPlane" + std::to_string(i), view.hasPlanes ? view.planes[i] : glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
            m_Shader->SetVec4("uEye", glm::vec4(view.eye, view.lodScale));
            m_Shader->SetVec4("uSphere", instances.sphere);
            m_Shader->SetVec4("uLodSizes", glm::vec4(kLodSizes[0], kLodSizes[1], 0.0f, 0.0f));
            m_Shader->SetInt("uCount", int(batch.count));
            m_Shader->SetInt("uLods", int(batch.lods));
            m_Shader->SetInt("uSubmeshes", int(batch.submeshes));
            m_Shader->SetInt("uFirstDraw", int(batch.firstDraw));
            m_Shader->SetInt("uFirstVisible", int(batch.firstVisible));

            m_Renderer->DispatchCompute(m_Pipeline, (batch.count + 63) / 64, 1, 1, MemoryBarrierBit::None);
        }
        m_Renderer->GetRendererAPI()->MemoryBarrier(MemoryBarrierBit::ShaderStorage | MemoryBarrierBit::Command);
        m_Renderer->GetRendererAPI()->InvalidateStateCache();
        return true;
    }

    bool InstanceCullingManager::Find(const std::string& key, const DrawCommand& command, CulledInstances& out) const
    {
        const auto view = m_Views.find(key);
        if (view == m_Views.end() || view->second.frame != m_Frame || !command.instances)
            return false;

        const auto it = view->second.batches.find(command.instances.get());
        if (it == view->second.batches.end() || command.instanceLod >= it->second.lods || command.instanceSubmesh >= it->second.submeshes)
            return false;

        const Batch& batch = it->second;
        out.visible = view->second.visible.get();
        out.args = view->second.args.get();
        out.firstVisible = batch.firstVisible + command.instanceLod * batch.count;
        out.argsSlot = batch.firstDraw + command.instanceLod * batch.submeshes + command.instanceSubmesh;
        return true;
    }

    StorageBuffer* InstanceCullingManager::ArgsOf(const std::string& key) const
    {
        const auto view = m_Views.find(key);
        return view != m_Views.end() && view->second.frame == m_Frame ? view->second.args.get() : nullptr;
    }
}
