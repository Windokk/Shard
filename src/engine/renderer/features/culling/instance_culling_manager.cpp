#include "instance_culling_manager.hpp"

#include "engine/world/engine.hpp"

#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/gpu_profiler.hpp"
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
        constexpr float kLodSizes[InstanceCullingManager::kMaxLods - 1] = { 0.25f, 0.08f, 0.025f };
        constexpr float kImpostorSize = 0.06f;      // under it a baked billboard replaces the last mesh level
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

        m_GenerateShader = ComputeShader::Create(resRoot / "shaders/compute/instances/generate_instances.comp");
        if (m_GenerateShader && !m_GenerateShader->GetShaderName().empty())
        {
            ComputePipelineSpecifications generate;
            generate.shader = m_GenerateShader;
            generate.debugName = "InstanceGenerate";
            m_GeneratePipeline = renderer->GetOrAddComputePipeline(generate);
        }
        if (!m_GeneratePipeline)
            DEBUG_ERROR("InstanceCullingManager : failed to load shaders/compute/instances/generate_instances.comp - the batches that a field of ground makes are not drawn");
    }

    void InstanceCullingManager::Generate(const InstanceDraw& instances)
    {
        const bool own = !instances.generated && instances.set && instances.set->field && instances.fieldBuffer;
        const bool grouped = instances.pending && !instances.pending->empty();
        if (!instances.buffer || (!own && !grouped))
            return;
        if (own)
        {
            instances.generated = true;
            Generate(*instances.set->field, *instances.buffer, *instances.fieldBuffer, 0, glm::vec3(0.0f));
        }
        if (grouped)
        {
            for (const InstanceDraw::PendingField& pending : *instances.pending)
                Generate(*pending.field, *instances.buffer, *pending.samples, pending.first, pending.offset);
            instances.pending->clear();
        }
    }

    void InstanceCullingManager::Generate(const InstanceField& field, StorageBuffer& transforms, StorageBuffer& samples, uint32_t first, const glm::vec3& offset)
    {
        if (!m_GeneratePipeline)
            return;

        GpuScope scope(m_Renderer->GetRendererAPI()->GetGpuProfiler(), "  generate instances");
        m_GeneratePipeline->Bind();
        transforms.Bind(InstanceDraw::kBinding);
        samples.Bind(kFieldBinding);
        m_GenerateShader->SetInt("uFirst", int(first));
        m_GenerateShader->SetVec3("uOffset", offset);
        m_GenerateShader->SetInt("uCells", int(field.cells));
        m_GenerateShader->SetFloat("uHalf", field.halfSize);
        m_GenerateShader->SetFloat("uCell", field.cell);
        m_GenerateShader->SetVec2("uFieldSize", glm::vec2(float(field.width), float(field.height)));
        m_GenerateShader->SetInt("uSeed", int(field.seed));
        m_GenerateShader->SetVec2("uPick", glm::vec2(float(field.pickIndex), float(field.pickCount)));
        m_GenerateShader->SetVec2("uScale", glm::vec2(field.scaleMin, field.scaleMax));
        m_GenerateShader->SetFloat("uAlign", field.alignToNormal);
        m_GenerateShader->SetVec2("uSlope", glm::vec2(field.slopeMin, field.slopeMax));
        m_Renderer->DispatchCompute(m_GeneratePipeline, (field.cells * field.cells + 63) / 64, 1, 1, MemoryBarrierBit::None);
        m_Renderer->GetRendererAPI()->MemoryBarrier(MemoryBarrierBit::ShaderStorage | MemoryBarrierBit::Command);
        m_Renderer->GetRendererAPI()->InvalidateStateCache();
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
        for (const MeshCPUData& data : BuildMeshLods(source, { { 0.25f, 0.5f, 1.7f }, { 0.08f, 0.2f, 2.8f }, { 0.02f, 0.05f, 5.0f } }))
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
        bool computed = state.frame == m_Frame;
        if (computed)
            for (const DrawCommand& command : drawList)
                if (command.instances && command.instances->Count() > 0 && command.instances->buffer && state.batches.find(command.instances.get()) == state.batches.end())
                {
                    computed = false;       // a pass of the same view that draws a batch the one before did not
                    break;
                }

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
                Generate(*instances);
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

        const std::string scopeName = "  cull " + key;
        GpuScope cullScope(m_Renderer->GetRendererAPI()->GetGpuProfiler(), scopeName.c_str());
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
            m_Shader->SetVec4("uEye", glm::vec4(view.eye, view.lodScale * (instances.set && instances.set->motion.IsFoliage() ? view.foliageBias : 1.0f)));
            m_Shader->SetVec4("uSphere", instances.sphere);
            m_Shader->SetVec4("uLodSizes", glm::vec4(kLodSizes[0], kLodSizes[1], kLodSizes[2], 0.0f));
            m_Shader->SetInt("uCrossfade", view.crossfade ? 1 : 0);
            m_Shader->SetFloat("uThin", view.thinning);
            // grass only : a tree (hierarchical wind) may have a collider, leaving it out would show
            const bool grass = instances.set && instances.set->motion.IsFoliage() && instances.set->motion.fade.z < 0.5f;
            m_Shader->SetFloat("uDensity", grass ? view.foliageDensity : 1.0f);
            float shadowDistance = 0.0f;
            if (view.shadow)
            {
                const float own = instances.set ? instances.set->shadowDistance : 0.0f;
                shadowDistance = view.shadowDistance > 0.0f && own > 0.0f ? std::min(view.shadowDistance, own) : std::max(view.shadowDistance, own);
            }
            m_Shader->SetFloat("uShadowDistance", shadowDistance);
            m_Shader->SetInt("uImpostor", instances.impostorLevel == 0 ? 0 : view.shadow ? 2 : 1);
            m_Shader->SetFloat("uImpostorSize", kImpostorSize);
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
