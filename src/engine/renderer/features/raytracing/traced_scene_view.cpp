#include "traced_scene_view.hpp"

#include <cmath>
#include <cstdio>

#include "engine/world/engine.hpp"
#include "engine/renderer/frontend/renderer.hpp"
#include "engine/renderer/rhi/gpu_profiler.hpp"
#include "engine/renderer/rhi/material/material.hpp"
#include "engine/renderer/rhi/pipelines/pipeline.hpp"
#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"
#include "engine/renderer/rhi/render_pass.hpp"
#include "engine/renderer/rhi/shader/compute_shader.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/resources/framebuffer/framebuffer.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"

namespace Shard::Engine::Rendering::Raytracing {

    namespace {
        constexpr const char* kGBufferPassName = "GBufferPass";
    }

    void TracedSceneView::Activate(Renderer& renderer)
    {
        m_Scene = std::make_unique<TracedScene>();
        if (!m_Scene->IsSupported())
        {
            m_Problem = "ray queries are not available (Vulkan and a GPU with them)";
            return;
        }

        const Filesystem::Path shaders = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders";
        for (size_t variant = 0; variant < m_Shaders.size(); variant++)
        {
            const std::vector<std::string> defines = variant == 1 ? std::vector<std::string>{"SHARD_GBUFFER_MS"} : std::vector<std::string>{};
            m_Shaders[variant] = ComputeShader::Create(shaders / "compute/traced/scene_view.comp", defines);
            if (!m_Shaders[variant])
                continue;
            ComputePipelineSpecifications specs;
            specs.shader = m_Shaders[variant];
            specs.debugName = "TracedSceneView";
            m_Pipelines[variant] = renderer.GetOrAddComputePipeline(specs);
        }

        m_CopyShader = Shader::Create(shaders / "traced/view_copy.vert", shaders / "traced/view_copy.frag", Filesystem::Path(""));
        if (m_CopyShader)
        {
            PipelineSpecifications specs;
            specs.shader = m_CopyShader;
            specs.topology = PrimitiveTopology::Triangles;
            specs.cullMode = CullMode::None;
            specs.depthTest = false;
            specs.depthWrite = false;
            specs.blending = false;
            specs.debugName = "TracedSceneViewCopy";
            m_Copy = Material::Create(m_CopyShader, renderer.GetOrAddPipeline(specs), false, Opacity::Opaque);
        }

        m_Counters = StorageBuffer::Create(CounterCount * sizeof(uint32_t));
    }

    void TracedSceneView::Deactivate(Renderer& renderer)
    {
        (void)renderer;
        m_Scene.reset();
        m_Shaders = {};
        m_Pipelines = {};
        m_Copy.reset();
        m_CopyShader.reset();
        m_Image.reset();
        m_Counters.reset();
        m_Ticket = 0;
        m_Read = false;
        m_Traceable = false;
    }

    void TracedSceneView::BeforeFrame(Renderer& renderer, const RenderSnapshot& snapshot)
    {
        if (!m_Scene || !m_Scene->IsSupported())
            return;

        GpuScope scope(renderer.GetRendererAPI()->GetGpuProfiler(), "Traced structures");
        m_Traceable = m_Scene->Update(renderer, snapshot);
    }

    bool TracedSceneView::Trace(Renderer& renderer, uint32_t width, uint32_t height)
    {
        const RenderSnapshot& snapshot = renderer.GetSnapshot();
        const std::shared_ptr<RenderPass> pass = renderer.HasRenderPass(kGBufferPassName) ? renderer.GetRenderPass(kGBufferPassName) : nullptr;
        const std::shared_ptr<Framebuffer> gbuffer = pass ? pass->target : nullptr;

        m_Problem.clear();
        if (!m_Traceable)
            m_Problem = "there is nothing to trace";
        else if (!snapshot.camera.valid)
            m_Problem = "there is no camera";
        else if (!gbuffer)
            m_Problem = "there is no G-buffer (use the deferred pipeline)";
        else if (gbuffer->GetWidth() != width || gbuffer->GetHeight() != height)
            m_Problem = "the G-buffer is not the size of the picture";
        if (!m_Problem.empty())
            return false;

        const size_t variant = gbuffer->GetSpecifications().multisampled && gbuffer->GetSpecifications().samplesCount > 1 ? 1 : 0;
        const std::shared_ptr<ComputeShader>& shader = m_Shaders[variant];
        m_Samples = variant == 1 ? gbuffer->GetSpecifications().samplesCount : 1;
        if (!shader || !m_Pipelines[variant] || !shader->Poll())
        {
            m_Problem = "the shader is not ready";
            return false;
        }

        if (!m_Image || m_Image->GetWidth() != width || m_Image->GetHeight() != height)
        {
            TextureSpecifications specs;
            specs.width = width;
            specs.height = height;
            specs.format = TextureFormat::RGBA;
            specs.internalFormat = TextureInternalFormat::RGBA16F;
            specs.minFilter = TextureFilter::Nearest;
            specs.magFilter = TextureFilter::Nearest;
            specs.wrapS = TextureWrap::ClampEdge;
            specs.wrapT = TextureWrap::ClampEdge;
            specs.generateMips = false;
            specs.immutableStorage = true;
            m_Image = Texture2D::Create(specs, static_cast<const void*>(nullptr));
        }

        if (m_Ticket != 0 && m_Counters->PollReadback(m_Ticket, m_Latest.data()))
        {
            m_Ticket = 0;
            m_Read = true;
        }
        m_Counters->Fill(0);

        RendererAPI& api = *renderer.GetRendererAPI();
        api.BindTextureUnit(40, gbuffer->GetDepthAttachment());
        api.BindTextureUnit(41, gbuffer->GetColorAttachmentAt(1));
        api.BindTextureUnit(42, gbuffer->GetColorAttachmentAt(0));
        m_Image->BindImage(0, TextureAccess::WriteOnly, 0);
        m_Scene->Bind(0, 1, 2, 43, 44);
        m_Counters->Bind(3);

        const CameraProxy& camera = snapshot.camera;
        const glm::mat4 projection = renderer.JitterProjection(camera.projection);
        m_Pipelines[variant]->Bind();
        shader->SetMat4("uInvViewProjection", glm::inverse(projection * camera.view));
        shader->SetVec3("uCameraPosition", camera.position);
        shader->SetInt("uMode", static_cast<int>(m_Mode));
        shader->SetFloat("uConeSpread", std::atan(2.0f / (std::abs(camera.projection[1][1]) * static_cast<float>(height))));

        renderer.DispatchCompute(m_Pipelines[variant], (width + 7) / 8, (height + 7) / 8, 1,
                                 MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch | MemoryBarrierBit::BufferUpdate);

        if (m_Ticket == 0)
            m_Ticket = m_Counters->RequestReadback(0, CounterCount * sizeof(uint32_t));
        return true;
    }

    void TracedSceneView::PostProcess(Renderer& renderer, const PostProcessContext& ctx)
    {
        if (!m_Copy)
            return;

        const bool traced = Trace(renderer, ctx.width, ctx.height);
        m_Copy->SetTextureParameter("source", traced ? m_Image->GetHandle() : ctx.inputColor);
        renderer.DrawFullscreen(m_Copy, ctx.output);
    }

    std::string TracedSceneView::Report() const
    {
        if (!m_Scene || !m_Scene->IsSupported())
            return m_Problem.empty() ? std::string("not active") : m_Problem;

        const TracedScene::Stats& stats = m_Scene->GetStats();
        const InstancedScene::Stats& structures = stats.structures;
        const double megabyte = 1024.0 * 1024.0;

        char text[1024];
        std::snprintf(text, sizeof(text),
            "bottom levels %u (%u compacted, %u waiting), %llu triangles, %.1f MB\n"
            "top level %u instances, %llu triangles instanced, %.1f MB ; scratch %.1f MB ; tables %.2f MB (%u geometries, %u materials)\n"
            "posed meshes %u (%u skinned this frame), tiles %u (%u computed this frame), %.1f MB of computed vertices\n"
            "tile surfaces %u in the atlas (%u drawn this frame), %.1f MB\n"
            "left out : %u generated batches, %u proxies with no traceable mesh\n"
            "update %.2f ms on the CPU",
            structures.models, structures.compactedModels, structures.pendingModels, static_cast<unsigned long long>(structures.triangles),
            structures.bottomBytes / megabyte, structures.instances, static_cast<unsigned long long>(structures.instancedTriangles), structures.topBytes / megabyte,
            structures.scratchBytes / megabyte, stats.tableBytes / megabyte, stats.geometries, stats.materials,
            stats.posed, stats.skinnedNow, stats.tiles, stats.bakedNow, stats.deformedBytes / megabyte, stats.surfaced, stats.surfacedNow,
            stats.atlasBytes / megabyte, stats.generatedBatches, stats.notResident,
            stats.cpuMilliseconds);
        std::string report = text;

        if (!m_Problem.empty())
            return report + "\nnot traced : " + m_Problem;
        if (!m_Read)
            return report + "\nno frame read back yet";

        const uint32_t both = m_Latest[Both];
        const uint32_t pixels = both + m_Latest[GBufferOnly] + m_Latest[TracedOnly] + m_Latest[Neither];
        const auto share = [](uint32_t part, uint32_t whole) { return whole ? 100.0 * part / whole : 0.0; };
        std::snprintf(text, sizeof(text),
            "\nagainst a G-buffer of %u sample(s), the first one of each pixel\nof %u pixels : %.2f %% both, %.3f %% G-buffer only, %.3f %% rays only, %.2f %% neither\n"
            "where both : depth differs on %.3f %%, vertex normal %.3f %%, shading normal %.3f %%, albedo %.3f %% (mean difference %.4f)",
            m_Samples, pixels, share(both, pixels), share(m_Latest[GBufferOnly], pixels), share(m_Latest[TracedOnly], pixels), share(m_Latest[Neither], pixels),
            share(m_Latest[Depth], both), share(m_Latest[Normal], both), share(m_Latest[ShadingNormal], both), share(m_Latest[Albedo], both),
            both ? m_Latest[AlbedoSum] / 255.0 / both : 0.0);
        return report + text;
    }

}
