#include "path_tracer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include <glm/gtc/matrix_transform.hpp>

#include "raytracer.hpp"

#include "engine/core/config/cvar.hpp"
#include "engine/renderer/features/lighting/light_manager.hpp"
#include "engine/renderer/frontend/pipelines/render_pipeline.hpp"
#include "engine/renderer/frontend/renderer.hpp"
#include "engine/renderer/rhi/gpu_profiler.hpp"
#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/resources/framebuffer/framebuffer.hpp"
#include "engine/renderer/rhi/resources/texture/cubemap/cubemap.hpp"
#include "engine/renderer/rhi/resources/texture/cubemap/envmap.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"
#include "engine/renderer/rhi/shader/compute_shader.hpp"
#include "engine/world/engine.hpp"

namespace Shard::Engine::Rendering::Raytracing {

    namespace {

        Core::CVar<bool> cvAccumulate("pt.accumulate", true,
            "Path traced pipeline : average the frames while the camera and the scene are still, restarting on any change (off : every frame stands alone, one path a pixel)");
        Core::CVar<int> cvBounces("pt.bounces", 6, "Path traced pipeline : the surfaces a path goes over at most, the one seen included (1 : direct light only)");
        Core::CVar<int> cvSamples("pt.samples", 1, "Path traced pipeline : the paths traced for each pixel every frame, averaged : less noise, and about as many times the cost",
            Core::CVarFlags::None, 1, 16);
        Core::CVar<float> cvIndirectIntensity("pt.indirect_intensity", 1.0f,
            "Path traced pipeline : multiplies the light bounced between surfaces (1 : physically correct, 0 : direct light and reflections only)",
            Core::CVarFlags::None, 0.0f, 16.0f);
        Core::CVar<float> cvFireflyClamp("pt.firefly_clamp", 10.0f,
            "Path traced pipeline : clamps the luminance of a sample so one lucky path leaves no white speck, when the frames are not averaged (0 : never)");
        Core::CVar<float> cvRenderScale("pt.render_scale", 1.0f,
            "Path traced pipeline : the fraction of the display's size, on each axis, the scene is drawn and traced at, then enlarged (0.25 to 1). Ignored while pt.dlss rebuilds the picture",
            Core::CVarFlags::None, 0.25f, 1.0f);
        Core::CVar<std::string> cvDlss("pt.dlss", "quality",
            "Path traced pipeline : DLSS Ray Reconstruction denoises and enlarges the picture, in builds made with SHARD_DLSS on a GPU that has it : "
            "off, dlaa (no enlarging), quality, balanced, performance or ultra");

        float ReconstructionScale(ReconstructionQuality quality)
        {
            switch (quality)
            {
                case ReconstructionQuality::Native:           return 1.0f;
                case ReconstructionQuality::Quality:          return 2.0f / 3.0f;
                case ReconstructionQuality::Balanced:         return 0.58f;
                case ReconstructionQuality::Performance:      return 0.5f;
                case ReconstructionQuality::UltraPerformance: return 1.0f / 3.0f;
            }
            return 1.0f;
        }

        void Mix(uint64_t& hash, const void* data, size_t size)
        {
            const uint8_t* bytes = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < size; i++)
                hash = (hash ^ bytes[i]) * 1099511628211ULL;
        }

        std::shared_ptr<Texture2D> CreateImage(uint32_t width, uint32_t height, TextureInternalFormat format)
        {
            TextureSpecifications specs;
            specs.width = width;
            specs.height = height;
            specs.format = TextureFormat::RGBA;
            specs.internalFormat = format;
            specs.minFilter = TextureFilter::Nearest;
            specs.magFilter = TextureFilter::Nearest;
            specs.wrapS = TextureWrap::ClampEdge;
            specs.wrapT = TextureWrap::ClampEdge;
            specs.generateMips = false;
            specs.immutableStorage = true;
            return Texture2D::Create(specs, static_cast<const void*>(nullptr));
        }
    }

    PathTracer::PathTracer() : m_Scene(std::make_unique<TracedScene>()) {}

    PathTracer::~PathTracer() = default;

    bool PathTracer::IsSupported() const { return m_Scene->IsSupported(); }

    uint32_t PathTracer::GetResult() const { return m_Output && m_Samples > 0 ? m_Output->GetHandle() : 0; }

    glm::vec3 PathTracer::SkyColorWithoutSkybox() { return RaytraceSettings{}.skyColor; }

    void PathTracer::Prepare(Renderer& renderer, const RenderSnapshot& snapshot)
    {
        if (!m_Scene->IsSupported())
            return;

        if (!m_TracePipeline)
        {
            const Filesystem::Path shaders = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders/compute/pt";
            const auto load = [&](const char* name, const char* debugName, std::shared_ptr<ComputeShader>& shader, std::shared_ptr<ComputePipeline>& pipeline) {
                shader = ComputeShader::Create(shaders / name);
                if (!shader)
                    return;
                ComputePipelineSpecifications specs;
                specs.shader = shader;
                specs.debugName = debugName;
                pipeline = renderer.GetOrAddComputePipeline(specs);
            };
            load("path_trace.slang", "PathTrace", m_TraceShader, m_TracePipeline);
            load("sky_map.slang", "PathTraceSkyMap", m_SkyShader, m_SkyPipeline);
        }

        {
            GpuScope scope(renderer.GetRendererAPI()->GetGpuProfiler(), "Traced structures");
            m_Traceable = m_Scene->Update(renderer, snapshot, true);
        }
        PrepareLights(renderer);
        PrepareSky(renderer, snapshot);
    }

    void PathTracer::PrepareLights(Renderer& renderer)
    {
        std::vector<LightData> lights;
        for (const std::shared_ptr<LightData>& light : renderer.GetLightManager()->GetLights())
            if (light)
                lights.push_back(*light);
        // The directional lights last : the reservoirs keep them apart
        const auto directional = std::stable_partition(lights.begin(), lights.end(), [](const LightData& light) { return light.type != 0; });
        m_DirectionalCount = static_cast<uint32_t>(lights.end() - directional);
        m_LightCount = static_cast<uint32_t>(lights.size());
        if (lights.empty())
            lights.emplace_back();      // never an empty buffer

        const size_t size = lights.size() * sizeof(LightData);
        if (m_LightBuffer && m_UploadedLights.size() == size && std::memcmp(m_UploadedLights.data(), lights.data(), size) == 0)
            return;
        if (!m_LightBuffer)
            m_LightBuffer = StorageBuffer::Create(static_cast<uint32_t>(size));
        m_LightBuffer->SetData(lights.data(), static_cast<uint32_t>(size));
        const uint8_t* bytes = reinterpret_cast<const uint8_t*>(lights.data());
        m_UploadedLights.assign(bytes, bytes + size);
    }

    void PathTracer::PrepareSky(Renderer& renderer, const RenderSnapshot& snapshot)
    {
        m_Sky = snapshot.environment.skybox ? snapshot.environment.skybox->GetCubemap() : nullptr;
        if (m_Sky && !m_Sky->IsValid())
            m_Sky.reset();

        if (!m_SkyRows)
        {
            m_SkyRows = StorageBuffer::Create(kSkyHeight * sizeof(float));
            m_SkyTexels = StorageBuffer::Create(kSkyWidth * kSkyHeight * sizeof(float));
        }

        if (!m_Sky || (m_Sky.get() == m_MappedSky && m_Sky->GetHandle() == m_MappedHandle) || !m_SkyPipeline || !m_SkyShader->Poll())
            return;

        m_Sky->Bind(kSkyUnit);
        m_SkyRows->Bind(kSkyRowBinding);
        m_SkyTexels->Bind(kSkyTexelBinding);
        for (int pass = 0; pass < 2; pass++)
        {
            m_SkyPipeline->Bind();
            m_SkyShader->SetInt("uPass", pass);
            renderer.DispatchCompute(m_SkyPipeline, pass == 0 ? (kSkyHeight + 63) / 64 : 1, 1, 1, MemoryBarrierBit::ShaderStorage);
        }
        m_MappedSky = m_Sky.get();
        m_MappedHandle = m_Sky->GetHandle();
    }

    bool PathTracer::NeedsVelocity() const { return m_Scene->IsSupported() && Reservoirs::Wanted(); }

    void PathTracer::Trace(Renderer& renderer, const std::shared_ptr<Framebuffer>& gbuffer, uint32_t velocity, bool velocityHistoryValid)
    {
        const RenderSnapshot& snapshot = renderer.GetSnapshot();
        const CameraProxy& camera = snapshot.camera;

        m_Problem.clear();
        if (!m_Scene->IsSupported())
            m_Problem = "ray queries are not available (Vulkan and a GPU with them)";
        else if (!camera.valid)
            m_Problem = "there is no camera";
        else if (!m_Traceable)
            m_Problem = "there is nothing to trace";
        else if (!gbuffer)
            m_Problem = "there is no G-buffer";
        else if (!m_TracePipeline || !m_TraceShader->Poll())
            m_Problem = "the shader is not ready";
        else if (m_Sky && (m_Sky.get() != m_MappedSky || m_Sky->GetHandle() != m_MappedHandle))
            m_Problem = "the sky's importance map is not built yet";
        if (!m_Problem.empty())
        {
            m_Samples = 0;
            m_Reservoirs.Drop();
            return;
        }

        const uint32_t width = gbuffer->GetWidth(), height = gbuffer->GetHeight();
        if (!m_Output || m_Output->GetWidth() != width || m_Output->GetHeight() != height)
        {
            m_Output = CreateImage(width, height, TextureInternalFormat::RGBA16F);
            m_Accumulation = CreateImage(width, height, TextureInternalFormat::RGBA32F);
            m_Samples = 0;
        }
        const bool denoised = Reconstruction().has_value();
        const uint32_t guideWidth = denoised ? width : 1, guideHeight = denoised ? height : 1;
        if (!m_Guides.diffuseAlbedo || m_Guides.diffuseAlbedo->GetWidth() != guideWidth || m_Guides.diffuseAlbedo->GetHeight() != guideHeight)
        {
            m_Guides.diffuseAlbedo = CreateImage(guideWidth, guideHeight, TextureInternalFormat::RGBA8);
            m_Guides.specularAlbedo = CreateImage(guideWidth, guideHeight, TextureInternalFormat::RGBA8);
            m_Guides.normalRoughness = CreateImage(guideWidth, guideHeight, TextureInternalFormat::RGBA16F);
            m_Guides.specularDistance = CreateImage(guideWidth, guideHeight, TextureInternalFormat::R16F);
        }

        const uint32_t terms = renderer.GetLightingTerms();
        const int bounces = std::clamp(cvBounces.Get(), 1, 64);
        const bool accumulate = cvAccumulate.Get() && !denoised;
        const int paths = cvSamples.Get();
        const float indirectIntensity = cvIndirectIntensity.Get();
        const glm::vec3 ambient = snapshot.environment.ambientColor;
        const float skyIntensity = snapshot.environment.skyIntensity;

        // The average restarts when anything it depends on changes. The matrices without their jitter : it moves every frame, which the average wants.
        uint64_t state = 1469598103934665603ULL;
        Mix(state, &camera.view, sizeof(camera.view));
        Mix(state, &camera.projection, sizeof(camera.projection));
        Mix(state, &camera.position, sizeof(camera.position));
        Mix(state, &ambient, sizeof(ambient));
        Mix(state, &skyIntensity, sizeof(skyIntensity));
        Mix(state, &m_MappedHandle, sizeof(m_MappedHandle));
        const bool hasSky = m_Sky != nullptr;
        Mix(state, &hasSky, sizeof(hasSky));
        Mix(state, m_UploadedLights.data(), m_UploadedLights.size());
        Mix(state, &terms, sizeof(terms));
        Mix(state, &bounces, sizeof(bounces));
        Mix(state, &paths, sizeof(paths));
        Mix(state, &indirectIntensity, sizeof(indirectIntensity));
        const uint64_t resampling = Reservoirs::SettingsKey();
        Mix(state, &resampling, sizeof(resampling));
        const uint64_t scene = m_Scene->GetStateHash();
        Mix(state, &scene, sizeof(scene));
        if (state != m_State || !accumulate)
            m_Samples = 0;
        m_State = state;

        RendererAPI& api = *renderer.GetRendererAPI();
        api.BindTextureUnit(kDepthUnit, gbuffer->GetDepthAttachment());
        api.BindTextureUnit(kNormalUnit, gbuffer->GetColorAttachmentAt(1));
        api.BindTextureUnit(kAlbedoUnit, gbuffer->GetColorAttachmentAt(0));
        api.BindTextureUnit(kMaterialUnit, gbuffer->GetColorAttachmentAt(2));
        api.BindTextureUnit(kBakedUnit, gbuffer->GetColorAttachmentAt(3));
        api.BindTextureUnit(kExtraUnit, gbuffer->GetColorAttachmentAt(4));
        if (m_Sky)
            m_Sky->Bind(kSkyUnit);
        m_Scene->Bind(kSceneBinding, kGeometryBinding, kMaterialBinding, kSurfaceColorUnit, kSurfaceNormalUnit);
        m_LightBuffer->Bind(kLightBinding);
        m_Scene->BindEmitters(kEmitterBinding);
        m_SkyRows->Bind(kSkyRowBinding);
        m_SkyTexels->Bind(kSkyTexelBinding);
        m_Output->BindImage(0, TextureAccess::WriteOnly, 0);
        m_Accumulation->BindImage(1, TextureAccess::ReadWrite, 0);
        m_Guides.diffuseAlbedo->BindImage(2, TextureAccess::WriteOnly, 0);
        m_Guides.specularAlbedo->BindImage(3, TextureAccess::WriteOnly, 0);
        m_Guides.normalRoughness->BindImage(4, TextureAccess::WriteOnly, 0);
        m_Guides.specularDistance->BindImage(5, TextureAccess::WriteOnly, 0);

        const glm::mat4 invViewProjection = glm::inverse(renderer.JitterProjection(camera.projection) * camera.view);
        // Terrain is traced without its morphing, and batches at full detail and still : only then can the drawn surface lie under the traced one
        const TracedScene::Stats& traced = m_Scene->GetStats();
        const bool standOnTraced = traced.tiles > 0 || traced.batches > 0;

        Reservoirs::View view;
        view.invViewProjection = invViewProjection;
        view.cameraPosition = camera.position;
        view.cameraForward = -glm::normalize(glm::vec3(camera.view[0][2], camera.view[1][2], camera.view[2][2]));
        view.renderOrigin = snapshot.renderOrigin;
        view.width = width;
        view.height = height;
        view.terms = terms;
        view.mipBias = renderer.GetTextureMipBias();
        view.standOnTraced = standOnTraced;
        view.velocity = velocity;
        view.historyValid = velocityHistoryValid;
        view.localLights = m_LightCount - m_DirectionalCount;
        view.directionalLights = m_DirectionalCount;
        view.emitters = m_Scene->GetEmitterCount();
        view.emitterPower = m_Scene->GetEmitterPower();
        const float fireflyClamp = accumulate ? 0.0f : std::max(cvFireflyClamp.Get(), 0.0f);
        view.bounces = bounces;
        view.fireflyClamp = fireflyClamp;
        view.indirectIntensity = indirectIntensity;
        view.samples = m_Samples;
        if (!m_NoDirect)
        {
            m_NoDirect = CreateImage(1, 1, TextureInternalFormat::RGBA16F);
            m_NoSecondary = StorageBuffer::Create(32);
        }
        m_NoSecondary->Bind(43);
        const Reservoirs::Plan plan = m_Reservoirs.Begin(renderer, view);
        (plan.direct ? plan.direct : m_NoDirect)->BindImage(6, TextureAccess::ReadOnly, 0);
        if (plan.indirect)          // ReSTIR GI reads the picture the trace writes
            m_Output->BindImage(0, TextureAccess::ReadWrite, 0);

        m_TracePipeline->Bind();
        m_TraceShader->SetInt("uReservoirDirect", plan.direct ? 1 : 0);
        m_TraceShader->SetInt("uReservoirIndirect", plan.indirect ? 1 : 0);
        m_TraceShader->SetMat4("uInvViewProjection", invViewProjection);
        m_TraceShader->SetVec3("uCameraPosition", camera.position);
        m_TraceShader->SetFloat("uConeSpread", std::atan(2.0f / (std::abs(camera.projection[1][1]) * static_cast<float>(height))));
        m_TraceShader->SetVec3("uAmbientColor", ambient);
        m_TraceShader->SetFloat("uSkyIntensity", skyIntensity);
        m_TraceShader->SetVec3("uSkyColor", SkyColorWithoutSkybox());
        m_TraceShader->SetInt("uHasSky", m_Sky ? 1 : 0);
        m_TraceShader->SetInt("uSample", static_cast<int>(m_Samples));
        m_TraceShader->SetInt("uFrame", static_cast<int>(m_Frame++));
        m_TraceShader->SetInt("uMaxBounces", bounces);
        m_TraceShader->SetInt("uSamplesPerPixel", paths);
        m_TraceShader->SetInt("uLightCount", static_cast<int>(m_LightCount));
        m_TraceShader->SetInt("uEmitterCount", static_cast<int>(m_Scene->GetEmitterCount()));
        m_TraceShader->SetFloat("uEmitterPower", m_Scene->GetEmitterPower());
        m_TraceShader->SetInt("uTerms", static_cast<int>(terms));
        m_TraceShader->SetFloat("uFireflyClamp", fireflyClamp);
        m_TraceShader->SetFloat("uIndirectIntensity", indirectIntensity);
        m_TraceShader->SetInt("uStandOnTraced", standOnTraced ? 1 : 0);
        m_TraceShader->SetInt("uGuides", denoised ? 1 : 0);
        m_TraceShader->SetFloat("uMipBias", renderer.GetTextureMipBias());

        // The accumulation is read by the next frame's dispatch, the result by the composite pass
        renderer.DispatchCompute(m_TracePipeline, (width + 7) / 8, (height + 7) / 8, 1,
            MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch | MemoryBarrierBit::ShaderStorage);
        m_Reservoirs.Finish(renderer);
        m_Samples++;
    }

    std::optional<ReconstructionQuality> PathTracer::Reconstruction() const
    {
        if (!m_CanReconstruct)
            return std::nullopt;

        const std::string mode = cvDlss.Get();
        if (mode == "dlaa")
            return ReconstructionQuality::Native;
        if (mode == "quality")
            return ReconstructionQuality::Quality;
        if (mode == "balanced")
            return ReconstructionQuality::Balanced;
        if (mode == "performance")
            return ReconstructionQuality::Performance;
        if (mode == "ultra")
            return ReconstructionQuality::UltraPerformance;
        return std::nullopt;
    }

    void PathTracer::SetReconstructionAvailable(bool available)
    {
        m_CanReconstruct = available;
    }

    float PathTracer::RenderScale() const
    {
        const std::optional<ReconstructionQuality> quality = Reconstruction();
        return quality ? ReconstructionScale(*quality) : cvRenderScale.Get();
    }

    uint32_t PathTracer::JitterPhases() const
    {
        const std::optional<ReconstructionQuality> quality = Reconstruction();
        if (!quality)
            return 0;

        // 8 samples for every pixel of the output, and 32 at least, which Ray Reconstruction asks for
        const float scale = ReconstructionScale(*quality);
        return std::max(32u, static_cast<uint32_t>(std::ceil(8.0f / (scale * scale))));
    }

    uint32_t PathTracer::Reconstruct(Renderer& renderer, const std::shared_ptr<Framebuffer>& gbuffer, const UpscaleContext& context)
    {
        const std::optional<ReconstructionQuality> quality = Reconstruction();
        // The guides are those of this frame's trace, at the size of the picture
        if (!quality || m_Samples == 0 || !gbuffer || !m_Guides.diffuseAlbedo || m_Guides.diffuseAlbedo->GetWidth() != uint32_t(context.sceneSize.x)
            || m_Guides.diffuseAlbedo->GetHeight() != uint32_t(context.sceneSize.y))
            return 0;

        const uint32_t width = uint32_t(context.displaySize.x), height = uint32_t(context.displaySize.y);
        if (!m_Reconstructed || m_Reconstructed->GetWidth() != width || m_Reconstructed->GetHeight() != height)
            m_Reconstructed = CreateImage(width, height, TextureInternalFormat::RGBA16F);

        const RenderSnapshot& snapshot = renderer.GetSnapshot();
        const CameraProxy& camera = snapshot.camera;

        RayReconstructionFrame frame;
        frame.reset = !context.historyValid || m_ReconstructedFrame + 1 != m_Frame;
        // The world moves with the render origin : positions of one frame and the next are compared from a point that does not
        if (frame.reset)
            m_WorldOrigin = snapshot.renderOrigin;
        frame.worldToView = camera.view * glm::translate(glm::mat4(1.0f), glm::vec3(Core::WorldPosition::Offset(m_WorldOrigin, snapshot.renderOrigin)));
        frame.viewToClip = camera.projection;
        frame.color = context.color;
        frame.depth = gbuffer->GetDepthAttachment();
        frame.velocity = context.velocity;
        frame.diffuseAlbedo = m_Guides.diffuseAlbedo->GetHandle();
        frame.specularAlbedo = m_Guides.specularAlbedo->GetHandle();
        frame.normalRoughness = m_Guides.normalRoughness->GetHandle();
        frame.specularDistance = m_Guides.specularDistance->GetHandle();
        frame.output = m_Reconstructed->GetHandle();
        frame.renderWidth = uint32_t(context.sceneSize.x);
        frame.renderHeight = uint32_t(context.sceneSize.y);
        frame.outputWidth = width;
        frame.outputHeight = height;
        frame.jitter = context.jitter;
        frame.quality = *quality;

        if (!renderer.GetRendererAPI()->ReconstructRays(frame))
            return 0;

        m_ReconstructedFrame = m_Frame;
        return m_Reconstructed->GetHandle();
    }

    std::string PathTracer::Report() const
    {
        const TracedScene::Stats& stats = m_Scene->GetStats();
        char text[512];
        std::snprintf(text, sizeof(text),
            "%u frame(s) averaged ; %u light(s), %u emissive triangle(s) listed (%u left out), %s\n"
            "%u instances, %.1f MB of structures, %u tile surfaces ; scene update %.2f ms on the CPU",
            m_Samples, m_LightCount, stats.emitters, stats.unlistedEmitters, m_Sky ? "a sky box" : "no sky box",
            stats.structures.instances, (stats.structures.bottomBytes + stats.structures.topBytes) / (1024.0 * 1024.0), stats.surfaced, stats.cpuMilliseconds);
        std::string report = text;
        if (const std::string resampling = m_Reservoirs.Report(); !resampling.empty())
            report += "\n" + resampling;
        if (!m_Problem.empty())
            report += "\nnot traced : " + m_Problem;
        return report;
    }

}
