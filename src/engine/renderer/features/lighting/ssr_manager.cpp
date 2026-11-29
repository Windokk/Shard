#include "ssr_manager.hpp"

#include "engine/world/engine.hpp"
#include "engine/core/diagnostics/logger.hpp"

#include "engine/renderer/features/lighting/ssao_manager.hpp"
#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/render_pass.hpp"
#include "engine/renderer/rhi/gpu_profiler.hpp"
#include "engine/renderer/rhi/material/material.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/renderer/rhi/shader/compute_shader.hpp"
#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"
#include "engine/renderer/rhi/resources/framebuffer/framebuffer.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"

#include <glm/gtc/matrix_inverse.hpp>

#include <algorithm>
#include <cmath>

namespace Shard::Engine::Rendering {

    namespace {

        constexpr uint32_t kUnitSource = 49;
        constexpr uint32_t kUnitHiZ = 50;
        constexpr uint32_t kUnitNormal = 51;
        constexpr uint32_t kUnitHistory = 52;
        constexpr uint32_t kUnitSurface = 53;

        constexpr const char* kGBufferPassName = "GBufferPass";

        constexpr uint32_t kMaxHiZLevels = 10;
        constexpr uint32_t kMaxPyramidLevels = 9;

        uint32_t MipLevelsOf(uint32_t width, uint32_t height)
        {
            return static_cast<uint32_t>(std::floor(std::log2(static_cast<double>(std::max(width, height))))) + 1;
        }

        std::shared_ptr<ComputeShader> LoadShader(const Filesystem::Path& root, const char* name)
        {
            std::shared_ptr<ComputeShader> shader = ComputeShader::Create(root / "shaders/compute/ssr" / name);
            if (!shader)
                DEBUG_ERROR(std::string("SSRManager : failed to load ") + name);
            return shader;
        }

        std::shared_ptr<ComputePipeline> MakePipeline(IRenderContext* renderer, const std::shared_ptr<ComputeShader>& shader, const char* debugName)
        {
            if (!shader)
                return nullptr;

            ComputePipelineSpecifications specs;
            specs.shader = shader;
            specs.debugName = debugName;
            return renderer->GetOrAddComputePipeline(specs);
        }

        std::shared_ptr<Texture2D> MakeTexture(uint32_t width, uint32_t height, TextureFormat format, TextureInternalFormat internalFormat,
                                               bool mips, TextureFilter minFilter, TextureFilter magFilter)
        {
            TextureSpecifications specs;
            specs.width = width;
            specs.height = height;
            specs.format = format;
            specs.internalFormat = internalFormat;
            specs.minFilter = minFilter;
            specs.magFilter = magFilter;
            specs.wrapS = TextureWrap::ClampEdge;
            specs.wrapT = TextureWrap::ClampEdge;
            specs.generateMips = mips;
            specs.immutableStorage = true;

            return Texture2D::Create(specs, static_cast<const void*>(nullptr));
        }
    }

    void SSRManager::Init(IRenderContext* renderer)
    {
        m_Renderer = renderer;

        if (RendererAPI::Current() && RendererAPI::Current()->GetAPI() == RendererAPI::API::Null)
            return;

        const Filesystem::Path root = Core::GetEngine().GetFileManager()->GetEngineResRoot();

        m_HiZInitShader = LoadShader(root, "ssr_hiz_init.comp");
        m_HiZReduceShader = LoadShader(root, "ssr_hiz_reduce.comp");
        m_ColorInitShader = LoadShader(root, "ssr_color_init.comp");
        m_ColorReduceShader = LoadShader(root, "ssr_color_reduce.comp");
        m_TraceShader = LoadShader(root, "ssr_trace.comp");
        m_ResolveShader = LoadShader(root, "ssr_resolve.comp");

        m_SurfaceShader = LoadShader(root, "ssr_surface.comp");
        m_SurfaceMsShader = LoadShader(root, "ssr_surface_ms.comp");
        m_ReflectShader = LoadShader(root, "ssr_reflect.comp");
        m_TemporalShader = LoadShader(root, "ssr_temporal.comp");

        m_SurfacePipeline = MakePipeline(renderer, m_SurfaceShader, "SSRSurface");
        m_SurfaceMsPipeline = MakePipeline(renderer, m_SurfaceMsShader, "SSRSurfaceMS");
        m_ReflectPipeline = MakePipeline(renderer, m_ReflectShader, "SSRReflect");
        m_TemporalPipeline = MakePipeline(renderer, m_TemporalShader, "SSRTemporal");

        m_HiZInitPipeline = MakePipeline(renderer, m_HiZInitShader, "SSRHiZInit");
        m_HiZReducePipeline = MakePipeline(renderer, m_HiZReduceShader, "SSRHiZReduce");
        m_ColorInitPipeline = MakePipeline(renderer, m_ColorInitShader, "SSRColorInit");
        m_ColorReducePipeline = MakePipeline(renderer, m_ColorReduceShader, "SSRColorReduce");
        m_TracePipeline = MakePipeline(renderer, m_TraceShader, "SSRTrace");
        m_ResolvePipeline = MakePipeline(renderer, m_ResolveShader, "SSRResolve");

        m_Ready = m_HiZInitPipeline && m_HiZReducePipeline && m_ColorInitPipeline && m_ColorReducePipeline && m_TracePipeline && m_ResolvePipeline
               && m_SurfacePipeline && m_SurfaceMsPipeline && m_ReflectPipeline && m_TemporalPipeline;
        if (!m_Ready)
        {
            DEBUG_ERROR("SSRManager : a shader is missing, the screen-space reflections stay off.");
            return;
        }

        std::shared_ptr<RenderPass> pass = std::make_shared<RenderPass>();
        pass->target = nullptr;
        pass->allowResize = false;
        pass->allowCulling = false;
        pass->graphSideEffects = true;
        pass->enabled = false;
        renderer->AddRenderPass(pass, kPassName, {"SSAODepthNormalPass"});
        renderer->AddDependencyToPass("ForwardPass", kPassName);
    }

    void SSRManager::Update()
    {
        m_Produced = false;

        if (!m_Ready)
            return;

        const RenderSnapshot& snapshot = m_Renderer->GetSnapshot();
        const SSRSettings& settings = snapshot.environment.ssr;
        const CameraProxy& camera = snapshot.camera;

        const bool active = settings.enabled && camera.valid && !camera.orthographic;

        if (auto pass = m_Renderer->GetRenderPass(kPassName))
            pass->enabled = active;

        if (!active)
            m_HistoryValid = false;

        UpdateGBufferDependency();

        if (!camera.valid)
            return;

        m_PrevViewProj = m_HaveCamera ? m_ViewProj : camera.viewProjection;
        m_ViewProj = camera.viewProjection;

        if (m_HaveCamera)
        {
            const float moved = glm::length(camera.position - m_PrevPosition);
            const float turned = 1.0f - glm::clamp(glm::dot(camera.forward, m_PrevForward), 0.0f, 1.0f);
            m_CameraStill = std::exp(-(moved * 20.0f + turned * 4000.0f));
        }
        else
        {
            m_CameraStill = 0.0f;
        }

        m_PrevPosition = camera.position;
        m_PrevForward = camera.forward;
        m_HaveCamera = true;
    }

    void SSRManager::UpdateGBufferDependency()
    {
        std::shared_ptr<RenderPass> gbuffer = m_Renderer->HasRenderPass(kGBufferPassName) ? m_Renderer->GetRenderPass(kGBufferPassName) : nullptr;
        if (gbuffer == m_GBufferPass.lock())
            return;

        m_GBufferPass = gbuffer;
        m_HistoryValid = false;

        if (gbuffer)
        {
            m_Renderer->RemoveDependencyFromPass(kPassName, kGBufferPassName);
            m_Renderer->AddDependencyToPass(kPassName, kGBufferPassName);
        }
    }

    bool SSRManager::EnsureResources(uint32_t width, uint32_t height, int divisor)
    {
        if (m_Result && m_Width == width && m_Height == height && m_Divisor == divisor)
            return true;

        m_Width = width;
        m_Height = height;
        m_Divisor = divisor;
        m_TraceWidth = std::max(1u, (width + divisor - 1) / divisor);
        m_TraceHeight = std::max(1u, (height + divisor - 1) / divisor);

        m_HiZLevels = std::min(MipLevelsOf(width, height), kMaxHiZLevels);
        m_PyramidLevels = std::min(MipLevelsOf(width, height), kMaxPyramidLevels);

        m_HiZ = MakeTexture(width, height, TextureFormat::RED, TextureInternalFormat::R32F, true, TextureFilter::NearestMipmapNearest, TextureFilter::Nearest);
        m_Pyramid = MakeTexture(width, height, TextureFormat::RGBA, TextureInternalFormat::RGBA16F, true, TextureFilter::LinearMipmapLinear, TextureFilter::Linear);
        m_Result = MakeTexture(width, height, TextureFormat::RGBA, TextureInternalFormat::RGBA16F, false, TextureFilter::Nearest, TextureFilter::Nearest);
        for (auto& history : m_History)
            history = MakeTexture(m_TraceWidth, m_TraceHeight, TextureFormat::RGBA, TextureInternalFormat::RGBA32F, false, TextureFilter::Nearest, TextureFilter::Nearest);

        m_Surface = MakeTexture(width, height, TextureFormat::RGBA, TextureInternalFormat::RGBA16F, false, TextureFilter::Nearest, TextureFilter::Nearest);
        m_Radiance = MakeTexture(width, height, TextureFormat::RGBA, TextureInternalFormat::RGBA16F, false, TextureFilter::Nearest, TextureFilter::Nearest);
        for (auto& accumulated : m_Accumulated)
            accumulated = MakeTexture(width, height, TextureFormat::RGBA, TextureInternalFormat::RGBA16F, false, TextureFilter::Linear, TextureFilter::Linear);

        m_HistoryValid = false;
        m_HistoryIndex = 0;

        if (!m_HiZ || !m_Pyramid || !m_Result || !m_History[0] || !m_History[1]
            || !m_Surface || !m_Radiance || !m_Accumulated[0] || !m_Accumulated[1])
        {
            m_Result.reset();
            DEBUG_ERROR("SSRManager : the textures could not be created.");
            return false;
        }

        m_ResultHandle = m_Result->GetBindlessHandle();
        m_PyramidHandle = m_Pyramid->GetBindlessHandle();
        for (int i = 0; i < 2; i++)
            m_AccumulatedHandle[i] = m_Accumulated[i]->GetBindlessHandle();
        return true;
    }

    void SSRManager::Dispatch(const std::shared_ptr<ComputePipeline>& pipeline, uint32_t width, uint32_t height)
    {
        m_Renderer->DispatchCompute(pipeline, (width + 7) / 8, (height + 7) / 8, 1, MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch);
    }

    void SSRManager::Execute(uint32_t sceneColor)
    {
        m_Produced = false;

        if (!m_Ready || sceneColor == 0)
            return;

        const RenderSnapshot& snapshot = m_Renderer->GetSnapshot();
        const SSRSettings& settings = snapshot.environment.ssr;
        const CameraProxy& camera = snapshot.camera;
        if (!settings.enabled || !camera.valid || camera.orthographic)
            return;

        const std::shared_ptr<SSAOManager> ssao = m_Renderer->GetSSAOManager();
        const std::shared_ptr<Framebuffer> prepass = ssao ? ssao->GetPrepassFramebuffer() : nullptr;
        if (!prepass || prepass->GetWidth() == 0 || prepass->GetHeight() == 0)
            return;

        const uint32_t width = prepass->GetWidth();
        const uint32_t height = prepass->GetHeight();
        if (!EnsureResources(width, height, settings.ClampedDivisor()))
            return;

        RendererAPI* api = m_Renderer->GetRendererAPI();
        GpuProfiler* profiler = api->GetGpuProfiler();

        const int hizTop = static_cast<int>(m_HiZLevels) - 1;

        {
            GpuScope scope(profiler, "SSR Hi-Z");

            m_HiZInitPipeline->Bind();
            api->BindTextureUnit(kUnitSource, prepass->GetDepthAttachment());
            m_HiZ->BindImage(0, TextureAccess::WriteOnly, 0);
            m_HiZInitShader->SetInt("uSizeX", static_cast<int>(width));
            m_HiZInitShader->SetInt("uSizeY", static_cast<int>(height));
            Dispatch(m_HiZInitPipeline, width, height);

            uint32_t srcWidth = width, srcHeight = height;
            for (uint32_t level = 1; level < m_HiZLevels; level++)
            {
                const uint32_t dstWidth = std::max(srcWidth / 2, 1u);
                const uint32_t dstHeight = std::max(srcHeight / 2, 1u);

                m_HiZReducePipeline->Bind();
                m_HiZ->BindImage(0, TextureAccess::ReadOnly, level - 1);
                m_HiZ->BindImage(1, TextureAccess::WriteOnly, level);
                m_HiZReduceShader->SetInt("uSrcSizeX", static_cast<int>(srcWidth));
                m_HiZReduceShader->SetInt("uSrcSizeY", static_cast<int>(srcHeight));
                m_HiZReduceShader->SetInt("uDstSizeX", static_cast<int>(dstWidth));
                m_HiZReduceShader->SetInt("uDstSizeY", static_cast<int>(dstHeight));
                Dispatch(m_HiZReducePipeline, dstWidth, dstHeight);

                srcWidth = dstWidth;
                srcHeight = dstHeight;
            }
        }

        {
            GpuScope scope(profiler, "SSR Colour");

            m_ColorInitPipeline->Bind();
            api->BindTextureUnit(kUnitSource, sceneColor);
            m_Pyramid->BindImage(0, TextureAccess::WriteOnly, 0);
            m_ColorInitShader->SetInt("uSizeX", static_cast<int>(width));
            m_ColorInitShader->SetInt("uSizeY", static_cast<int>(height));
            Dispatch(m_ColorInitPipeline, width, height);

            uint32_t srcWidth = width, srcHeight = height;
            for (uint32_t level = 1; level < m_PyramidLevels; level++)
            {
                const uint32_t dstWidth = std::max(srcWidth / 2, 1u);
                const uint32_t dstHeight = std::max(srcHeight / 2, 1u);

                m_ColorReducePipeline->Bind();
                m_Pyramid->BindImage(0, TextureAccess::ReadOnly, level - 1);
                m_Pyramid->BindImage(1, TextureAccess::WriteOnly, level);
                m_ColorReduceShader->SetInt("uSrcSizeX", static_cast<int>(srcWidth));
                m_ColorReduceShader->SetInt("uSrcSizeY", static_cast<int>(srcHeight));
                m_ColorReduceShader->SetInt("uDstSizeX", static_cast<int>(dstWidth));
                m_ColorReduceShader->SetInt("uDstSizeY", static_cast<int>(dstHeight));
                Dispatch(m_ColorReducePipeline, dstWidth, dstHeight);

                srcWidth = dstWidth;
                srcHeight = dstHeight;
            }
        }

        const glm::mat4 projection = m_Renderer->JitterProjection(camera.projection);
        const glm::mat4 invProjection = glm::inverse(projection);
        const glm::mat4 invView = glm::inverse(camera.view);
        const std::shared_ptr<RenderPass> gbufferPass = m_GBufferPass.lock();
        const std::shared_ptr<Framebuffer> gbuffer = gbufferPass ? gbufferPass->target : nullptr;
        const bool stochastic = settings.temporal && gbuffer && gbuffer->GetWidth() == width && gbuffer->GetHeight() == height;
        if (stochastic != m_Stochastic)
            m_HistoryValid = false;
        m_Stochastic = stochastic;
        m_Frame = (m_Frame + 1) % 64;

        const float maxRoughness = std::clamp(settings.maxRoughness, 0.01f, 1.0f);
        const bool temporal = settings.temporal && m_HistoryValid;
        const int writeIndex = m_HistoryIndex;
        const int readIndex = 1 - m_HistoryIndex;

        if (stochastic)
        {
            GpuScope scope(profiler, "SSR Surface");

            const bool multisampled = gbuffer->GetSpecifications().multisampled && gbuffer->GetSpecifications().samplesCount > 1;
            const std::shared_ptr<ComputePipeline>& pipeline = multisampled ? m_SurfaceMsPipeline : m_SurfacePipeline;
            const std::shared_ptr<ComputeShader>& shader = multisampled ? m_SurfaceMsShader : m_SurfaceShader;

            pipeline->Bind();
            api->BindTextureUnit(kUnitSource, gbuffer->GetColorAttachmentAt(1));
            api->BindTextureUnit(kUnitSurface, gbuffer->GetColorAttachmentAt(3));
            m_Surface->BindImage(0, TextureAccess::WriteOnly, 0);
            shader->SetMat4("uView", camera.view);
            shader->SetInt("uSizeX", static_cast<int>(width));
            shader->SetInt("uSizeY", static_cast<int>(height));
            Dispatch(pipeline, width, height);
        }

        {
            GpuScope scope(profiler, "SSR Trace");

            m_TracePipeline->Bind();
            api->BindTextureUnit(kUnitHiZ, m_HiZ->GetHandle());
            api->BindTextureUnit(kUnitNormal, prepass->GetColorAttachment());
            api->BindTextureUnit(kUnitHistory, m_History[readIndex]->GetHandle());
            api->BindTextureUnit(kUnitSurface, m_Surface->GetHandle());
            m_History[writeIndex]->BindImage(0, TextureAccess::WriteOnly, 0);
            m_TraceShader->SetBool("uStochastic", stochastic);
            m_TraceShader->SetFloat("uMaxRoughness", maxRoughness);
            m_TraceShader->SetInt("uFrame", static_cast<int>(m_Frame));

            m_TraceShader->SetMat4("uProjection", projection);
            m_TraceShader->SetMat4("uInvProjection", invProjection);
            m_TraceShader->SetMat4("uInvView", invView);
            m_TraceShader->SetMat4("uPrevViewProj", m_PrevViewProj);
            m_TraceShader->SetInt("uFullSizeX", static_cast<int>(width));
            m_TraceShader->SetInt("uFullSizeY", static_cast<int>(height));
            m_TraceShader->SetInt("uTraceSizeX", static_cast<int>(m_TraceWidth));
            m_TraceShader->SetInt("uTraceSizeY", static_cast<int>(m_TraceHeight));
            m_TraceShader->SetInt("uDivisor", m_Divisor);
            m_TraceShader->SetInt("uMaxSteps", std::clamp(settings.maxSteps, 4, 256));
            m_TraceShader->SetInt("uMaxLevel", hizTop);
            m_TraceShader->SetFloat("uMaxDistance", std::max(settings.maxDistance, 0.1f));
            m_TraceShader->SetFloat("uThickness", std::max(settings.thickness, 0.001f));
            m_TraceShader->SetFloat("uNear", std::max(camera.nearPlane, 0.001f));
            m_TraceShader->SetFloat("uEdgeFade", std::clamp(settings.edgeFade, 0.0f, 0.5f));
            m_TraceShader->SetBool("uTemporal", temporal && !stochastic);
            m_TraceShader->SetFloat("uTemporalBlend", std::clamp(settings.temporalBlend, 0.0f, 0.98f));
            m_TraceShader->SetFloat("uCameraStill", m_CameraStill);
            Dispatch(m_TracePipeline, m_TraceWidth, m_TraceHeight);
        }

        if (stochastic)
        {
            {
                GpuScope scope(profiler, "SSR Reuse");

                m_ReflectPipeline->Bind();
                api->BindTextureUnit(kUnitSource, m_Pyramid->GetHandle());
                api->BindTextureUnit(kUnitHiZ, m_HiZ->GetHandle());
                api->BindTextureUnit(kUnitNormal, prepass->GetColorAttachment());
                api->BindTextureUnit(kUnitHistory, m_History[writeIndex]->GetHandle());
                api->BindTextureUnit(kUnitSurface, m_Surface->GetHandle());
                m_Radiance->BindImage(0, TextureAccess::WriteOnly, 0);

                m_ReflectShader->SetMat4("uProjection", projection);
                m_ReflectShader->SetMat4("uInvProjection", invProjection);
                m_ReflectShader->SetMat4("uView", camera.view);
                m_ReflectShader->SetMat4("uPrevViewProj", m_PrevViewProj);
                m_ReflectShader->SetInt("uFullSizeX", static_cast<int>(width));
                m_ReflectShader->SetInt("uFullSizeY", static_cast<int>(height));
                m_ReflectShader->SetInt("uTraceSizeX", static_cast<int>(m_TraceWidth));
                m_ReflectShader->SetInt("uTraceSizeY", static_cast<int>(m_TraceHeight));
                m_ReflectShader->SetInt("uDivisor", m_Divisor);
                m_ReflectShader->SetInt("uFrame", static_cast<int>(m_Frame));
                m_ReflectShader->SetFloat("uMaxRoughness", maxRoughness);
                m_ReflectShader->SetFloat("uRoughnessBlur", std::max(settings.roughnessBlur, 0.0f));
                m_ReflectShader->SetFloat("uMaxLod", static_cast<float>(m_PyramidLevels - 1));
                Dispatch(m_ReflectPipeline, width, height);
            }

            {
                GpuScope scope(profiler, "SSR Temporal");

                m_TemporalPipeline->Bind();
                api->BindTextureUnit(kUnitSource, m_Radiance->GetHandle());
                api->BindTextureUnit(kUnitHiZ, m_HiZ->GetHandle());
                api->BindTextureUnit(kUnitNormal, m_History[writeIndex]->GetHandle());
                api->BindTextureUnit(kUnitHistory, m_Accumulated[readIndex]->GetHandle());
                api->BindTextureUnit(kUnitSurface, m_Surface->GetHandle());
                m_Accumulated[writeIndex]->BindImage(0, TextureAccess::WriteOnly, 0);

                m_TemporalShader->SetMat4("uInvProjection", invProjection);
                m_TemporalShader->SetMat4("uInvView", invView);
                m_TemporalShader->SetMat4("uView", camera.view);
                m_TemporalShader->SetMat4("uPrevViewProj", m_PrevViewProj);
                m_TemporalShader->SetInt("uFullSizeX", static_cast<int>(width));
                m_TemporalShader->SetInt("uFullSizeY", static_cast<int>(height));
                m_TemporalShader->SetInt("uTraceSizeX", static_cast<int>(m_TraceWidth));
                m_TemporalShader->SetInt("uTraceSizeY", static_cast<int>(m_TraceHeight));
                m_TemporalShader->SetInt("uDivisor", m_Divisor);
                m_TemporalShader->SetBool("uHistoryValid", m_HistoryValid);
                m_TemporalShader->SetFloat("uBlend", std::clamp(settings.temporalBlend, 0.0f, 0.97f));
                Dispatch(m_TemporalPipeline, width, height);
            }
        }
        else
        {
            GpuScope scope(profiler, "SSR Resolve");

            m_ResolvePipeline->Bind();
            api->BindTextureUnit(kUnitHiZ, m_HiZ->GetHandle());
            api->BindTextureUnit(kUnitNormal, prepass->GetColorAttachment());
            api->BindTextureUnit(kUnitHistory, m_History[writeIndex]->GetHandle());
            m_Result->BindImage(0, TextureAccess::WriteOnly, 0);

            m_ResolveShader->SetMat4("uProjection", projection);
            m_ResolveShader->SetMat4("uInvProjection", invProjection);
            m_ResolveShader->SetMat4("uView", camera.view);
            m_ResolveShader->SetMat4("uPrevViewProj", m_PrevViewProj);
            m_ResolveShader->SetInt("uFullSizeX", static_cast<int>(width));
            m_ResolveShader->SetInt("uFullSizeY", static_cast<int>(height));
            m_ResolveShader->SetInt("uTraceSizeX", static_cast<int>(m_TraceWidth));
            m_ResolveShader->SetInt("uTraceSizeY", static_cast<int>(m_TraceHeight));
            m_ResolveShader->SetInt("uDivisor", m_Divisor);
            Dispatch(m_ResolvePipeline, width, height);
        }

        m_HistoryIndex = readIndex;
        m_HistoryValid = true;
        m_Produced = true;
    }

    void SSRManager::BindSSR(const std::shared_ptr<Material>& material, bool allowed)
    {
        if (!material)
            return;

        std::shared_ptr<Shader> shader = material->GetShader();
        if (!shader)
            return;

        const SSRSettings& settings = m_Renderer->GetSnapshot().environment.ssr;
        const bool active = allowed && m_Produced && settings.enabled && m_ResultHandle != 0 && m_PyramidHandle != 0;

        shader->SetBool("ssrEnabled", active);
        if (!active)
            return;

        const uint64_t hitHandle = m_Stochastic ? m_AccumulatedHandle[1 - m_HistoryIndex] : m_ResultHandle;
        shader->SetBool("ssrResolved", m_Stochastic);

        shader->SetFloat("ssrIntensity", std::max(settings.intensity, 0.0f));
        shader->SetFloat("ssrMaxRoughness", std::clamp(settings.maxRoughness, 0.01f, 1.0f));
        shader->SetFloat("ssrRoughnessBlur", std::max(settings.roughnessBlur, 0.0f));
        shader->SetFloat("ssrMaxLod", static_cast<float>(m_PyramidLevels - 1));
        shader->SetUVec2("ssrHitHandle", static_cast<uint32_t>(hitHandle & 0xFFFFFFFFu), static_cast<uint32_t>(hitHandle >> 32));
        shader->SetUVec2("ssrColorHandle", static_cast<uint32_t>(m_PyramidHandle & 0xFFFFFFFFu), static_cast<uint32_t>(m_PyramidHandle >> 32));
    }

}
