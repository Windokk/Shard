#include "ssgi_manager.hpp"

#include <algorithm>
#include <cmath>

#include <glm/gtc/matrix_inverse.hpp>

#include "engine/core/config/cvar.hpp"
#include "engine/core/diagnostics/logger.hpp"
#include "engine/renderer/features/gi/gi_provider.hpp"
#include "engine/renderer/features/lighting/ssao_manager.hpp"
#include "engine/renderer/features/screenspace/screen_space_service.hpp"
#include "engine/renderer/rhi/gpu_profiler.hpp"
#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"
#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/render_pass.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/resources/framebuffer/framebuffer.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"
#include "engine/renderer/rhi/shader/compute_shader.hpp"
#include "engine/world/engine.hpp"

namespace Shard::Engine::Rendering {

    namespace {

        Core::CVar<bool> cvSsgiDiffuseSource("render.ssgi.diffuse_source", true,
            "SSGI : the rays read the diffuse part of the lit colour they hit (deferred : the specular and the flat ambient colour are left out), not the whole colour");

        // Texture units the SSGI shaders declare
        constexpr uint32_t kUnitSource = 49;
        constexpr uint32_t kUnitHiZ = 50;
        constexpr uint32_t kUnitNormal = 51;
        constexpr uint32_t kUnitHistory = 52;
        constexpr uint32_t kUnitHistoryDepth = 53;
        constexpr uint32_t kUnitSky = 54;
        constexpr uint32_t kUnitHistorySky = 55;

        // Weight of the accumulated history : about ten frames
        constexpr float kHistoryBlend = 0.9f;

        std::shared_ptr<ComputeShader> LoadShader(const Filesystem::Path& root, const char* name)
        {
            std::shared_ptr<ComputeShader> shader = ComputeShader::Create(root / "shaders/compute/ssgi" / name);
            if (!shader)
                DEBUG_ERROR(std::string("SSGIManager : failed to load ") + name);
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

        std::shared_ptr<Texture2D> MakeTexture(uint32_t width, uint32_t height, TextureInternalFormat internalFormat, TextureFilter filter)
        {
            TextureSpecifications specs;
            specs.width = width;
            specs.height = height;
            specs.format = internalFormat == TextureInternalFormat::R32F || internalFormat == TextureInternalFormat::R16F ? TextureFormat::RED : TextureFormat::RGBA;
            specs.internalFormat = internalFormat;
            specs.minFilter = filter;
            specs.magFilter = filter;
            specs.wrapS = TextureWrap::ClampEdge;
            specs.wrapT = TextureWrap::ClampEdge;
            specs.generateMips = false;
            specs.immutableStorage = true;

            return Texture2D::Create(specs, static_cast<const void*>(nullptr));
        }

        uint64_t BytesOf(const std::shared_ptr<Texture2D>& texture, uint32_t bytesPerTexel)
        {
            return texture ? uint64_t(texture->GetWidth()) * texture->GetHeight() * bytesPerTexel : 0;
        }
    }

    int SSGISettings::Divisor() const
    {
        switch (quality)
        {
            case SSGIQuality::Low: return 4;
            case SSGIQuality::Medium:
            case SSGIQuality::High: return 2;
            case SSGIQuality::Ultra: return 1;
        }
        return 2;
    }

    int SSGISettings::MaxSteps() const
    {
        switch (quality)
        {
            case SSGIQuality::Low: return 24;
            case SSGIQuality::Medium: return 40;
            case SSGIQuality::High: return 64;
            case SSGIQuality::Ultra: return 96;
        }
        return 64;
    }

    int SSGISettings::FilterPasses() const
    {
        switch (quality)
        {
            case SSGIQuality::Low: return 1;
            case SSGIQuality::Medium: return 2;
            case SSGIQuality::High:
            case SSGIQuality::Ultra: return 3;
        }
        return 3;
    }

    float SSGISettings::ColorLod() const
    {
        switch (quality)
        {
            case SSGIQuality::Low: return 2.0f;
            case SSGIQuality::Medium:
            case SSGIQuality::High: return 1.0f;
            case SSGIQuality::Ultra: return 0.0f;
        }
        return 1.0f;
    }

    const char* SSGIQualityName(SSGIQuality quality)
    {
        switch (quality)
        {
            case SSGIQuality::Low: return "low";
            case SSGIQuality::Medium: return "medium";
            case SSGIQuality::High: return "high";
            case SSGIQuality::Ultra: return "ultra";
        }
        return "high";
    }

    const char* SSGIFallbackName(SSGIFallback fallback)
    {
        return fallback == SSGIFallback::World ? "world" : "sky";
    }

    SSGISettings SSGISettings::FromJson(const nlohmann::json& json)
    {
        SSGISettings settings;
        if (!json.is_object())
            return settings;

        if (auto it = json.find("quality"); it != json.end() && it->is_string())
        {
            const std::string name = it->get<std::string>();
            for (SSGIQuality quality : {SSGIQuality::Low, SSGIQuality::Medium, SSGIQuality::High, SSGIQuality::Ultra})
            {
                if (name == SSGIQualityName(quality))
                    settings.quality = quality;
            }
        }

        if (auto it = json.find("fallback"); it != json.end() && it->is_string())
        {
            const std::string name = it->get<std::string>();
            for (SSGIFallback fallback : {SSGIFallback::World, SSGIFallback::Sky})
            {
                if (name == SSGIFallbackName(fallback))
                    settings.fallback = fallback;
            }
        }

        const auto number = [&json](const char* key, float fallback, float lo, float hi)
        {
            auto it = json.find(key);
            if (it == json.end() || !it->is_number())
                return fallback;
            const float value = it->get<float>();
            return std::isfinite(value) ? std::clamp(value, lo, hi) : fallback;
        };

        settings.intensity = number("intensity", settings.intensity, 0.0f, 8.0f);
        settings.maxDistance = number("maxDistance", settings.maxDistance, 0.5f, 200.0f);
        settings.thickness = number("thickness", settings.thickness, 0.01f, 10.0f);
        return settings;
    }

    nlohmann::json SSGISettings::ToJson() const
    {
        return nlohmann::json{
            {"quality", SSGIQualityName(quality)},
            {"fallback", SSGIFallbackName(fallback)},
            {"intensity", intensity},
            {"maxDistance", maxDistance},
            {"thickness", thickness},
        };
    }

    std::vector<GISettingDesc> SSGISettings::Describe()
    {
        const SSGISettings defaults;

        std::vector<GISettingDesc> list;

        GISettingDesc quality;
        quality.key = "quality";
        quality.label = "Quality";
        quality.type = GISettingDesc::Type::Enum;
        quality.defaultValue = SSGIQualityName(defaults.quality);
        quality.options = {"low", "medium", "high", "ultra"};
        list.push_back(quality);

        GISettingDesc fallback;
        fallback.key = "fallback";
        fallback.label = "Off-screen light";
        fallback.type = GISettingDesc::Type::Enum;
        fallback.defaultValue = SSGIFallbackName(defaults.fallback);
        fallback.options = {"world", "sky"};
        list.push_back(fallback);

        const auto slider = [&list](const char* key, const char* label, float value, double lo, double hi)
        {
            GISettingDesc desc;
            desc.key = key;
            desc.label = label;
            desc.type = GISettingDesc::Type::Float;
            desc.defaultValue = value;
            desc.min = lo;
            desc.max = hi;
            list.push_back(desc);
        };

        slider("intensity", "Intensity", defaults.intensity, 0.0, 8.0);
        slider("maxDistance", "Max distance (m)", defaults.maxDistance, 0.5, 200.0);
        slider("thickness", "Thickness (m)", defaults.thickness, 0.01, 10.0);
        return list;
    }

    void SSGIManager::Init(IRenderContext* renderer, ScreenSpaceService* screenSpace)
    {
        m_Renderer = renderer;
        m_ScreenSpace = screenSpace;
        m_Ready = false;

        if (RendererAPI::Current() && RendererAPI::Current()->GetAPI() == RendererAPI::API::Null)
            return;

        const Filesystem::Path root = Core::GetEngine().GetFileManager()->GetEngineResRoot();

        m_TraceShader = LoadShader(root, "ssgi_trace.comp");
        m_TemporalShader = LoadShader(root, "ssgi_temporal.comp");
        m_AtrousShader = LoadShader(root, "ssgi_atrous.comp");
        m_UpsampleShader = LoadShader(root, "ssgi_upsample.comp");

        m_TracePipeline = MakePipeline(renderer, m_TraceShader, "SSGITrace");
        m_TemporalPipeline = MakePipeline(renderer, m_TemporalShader, "SSGITemporal");
        m_AtrousPipeline = MakePipeline(renderer, m_AtrousShader, "SSGIAtrous");
        m_UpsamplePipeline = MakePipeline(renderer, m_UpsampleShader, "SSGIUpsample");

        m_Ready = m_ScreenSpace && m_ScreenSpace->IsReady() && m_TracePipeline && m_TemporalPipeline && m_AtrousPipeline && m_UpsamplePipeline;
        if (!m_Ready)
        {
            DEBUG_ERROR("SSGIManager : a shader is missing, the screen-space GI model is unavailable.");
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

    void SSGIManager::SetActive(bool active)
    {
        if (m_Active == active)
            return;

        m_Active = active;
        m_HistoryValid = false;
        m_Produced = false;
    }

    void SSGIManager::SetSettings(const SSGISettings& settings)
    {
        if (settings.quality != m_Settings.quality)
            m_HistoryValid = false;
        m_Settings = settings;
    }

    void SSGIManager::Update()
    {
        if (!m_Ready)
            return;

        const CameraProxy& camera = m_Renderer->GetSnapshot().camera;
        const bool active = m_Active && camera.valid && !camera.orthographic;

        if (auto pass = m_Renderer->GetRenderPass(kPassName))
            pass->enabled = active;

        // The result of the last frame that ran stays readable while the pass is skipped (partial lighting terms)
        if (!active)
        {
            m_HistoryValid = false;
            m_Produced = false;
        }

        if (!camera.valid)
            return;

        m_PrevViewProj = m_HaveCamera ? m_ViewProj : camera.viewProjection;
        m_ViewProj = camera.viewProjection;
        m_HaveCamera = true;
    }

    bool SSGIManager::EnsureResources(uint32_t width, uint32_t height, int divisor)
    {
        if (m_Result && m_Width == width && m_Height == height && m_Divisor == divisor)
            return true;

        m_Width = width;
        m_Height = height;
        m_Divisor = divisor;
        m_TraceWidth = std::max(1u, (width + divisor - 1) / divisor);
        m_TraceHeight = std::max(1u, (height + divisor - 1) / divisor);

        m_Trace = MakeTexture(m_TraceWidth, m_TraceHeight, TextureInternalFormat::RGBA16F, TextureFilter::Nearest);
        for (auto& history : m_History)
            history = MakeTexture(m_TraceWidth, m_TraceHeight, TextureInternalFormat::RGBA16F, TextureFilter::Nearest);
        for (auto& depth : m_HistoryDepth)
            depth = MakeTexture(m_TraceWidth, m_TraceHeight, TextureInternalFormat::R32F, TextureFilter::Nearest);
        for (auto& filter : m_Filter)
            filter = MakeTexture(m_TraceWidth, m_TraceHeight, TextureInternalFormat::RGBA16F, TextureFilter::Nearest);
        m_Result = MakeTexture(width, height, TextureInternalFormat::RGBA16F, TextureFilter::Nearest);
        m_TraceSky = MakeTexture(m_TraceWidth, m_TraceHeight, TextureInternalFormat::R16F, TextureFilter::Nearest);
        for (auto& sky : m_HistorySky)
            sky = MakeTexture(m_TraceWidth, m_TraceHeight, TextureInternalFormat::R16F, TextureFilter::Nearest);
        for (auto& sky : m_FilterSky)
            sky = MakeTexture(m_TraceWidth, m_TraceHeight, TextureInternalFormat::R16F, TextureFilter::Nearest);
        m_ResultSky = MakeTexture(width, height, TextureInternalFormat::R16F, TextureFilter::Nearest);

        m_HistoryValid = false;
        m_HistoryIndex = 0;
        m_ResultHandle = 0;
        m_SkyHandle = 0;

        if (!m_Trace || !m_History[0] || !m_History[1] || !m_HistoryDepth[0] || !m_HistoryDepth[1] || !m_Filter[0] || !m_Filter[1] || !m_Result
            || !m_TraceSky || !m_HistorySky[0] || !m_HistorySky[1] || !m_FilterSky[0] || !m_FilterSky[1] || !m_ResultSky)
        {
            m_Result.reset();
            m_VramBytes = 0;
            DEBUG_ERROR("SSGIManager : the textures could not be created.");
            return false;
        }

        m_ResultHandle = m_Result->GetBindlessHandle();
        m_SkyHandle = m_ResultSky->GetBindlessHandle();
        m_VramBytes = BytesOf(m_Trace, 8) + BytesOf(m_History[0], 8) * 2 + BytesOf(m_HistoryDepth[0], 4) * 2 + BytesOf(m_Filter[0], 8) * 2 + BytesOf(m_Result, 8)
                    + BytesOf(m_TraceSky, 2) * 5 + BytesOf(m_ResultSky, 2);
        return true;
    }

    void SSGIManager::Dispatch(const std::shared_ptr<ComputePipeline>& pipeline, uint32_t width, uint32_t height)
    {
        m_Renderer->DispatchCompute(pipeline, (width + 7) / 8, (height + 7) / 8, 1, MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch);
    }

    void SSGIManager::Execute(uint32_t sceneColor)
    {
        m_Produced = false;

        if (!m_Ready || !m_Active)
            return;

        const RenderSnapshot& snapshot = m_Renderer->GetSnapshot();
        const CameraProxy& camera = snapshot.camera;
        if (!camera.valid || camera.orthographic)
            return;

        const std::shared_ptr<SSAOManager> ssao = m_Renderer->GetSSAOManager();
        const std::shared_ptr<Framebuffer> prepass = ssao ? ssao->GetPrepassFramebuffer() : nullptr;
        if (!prepass || prepass->GetWidth() == 0 || prepass->GetHeight() == 0)
            return;

        const uint32_t width = prepass->GetWidth();
        const uint32_t height = prepass->GetHeight();
        if (!EnsureResources(width, height, m_Settings.Divisor()))
            return;

        RendererAPI* api = m_Renderer->GetRendererAPI();
        GpuProfiler* profiler = api->GetGpuProfiler();

        {
            GpuScope scope(profiler, "SSGI Pyramids");

            HiZSource source;
            source.depthTexture = prepass->GetDepthAttachment();
            if (!m_ScreenSpace->PrepareMainHiZ(width, height, source) || !m_ScreenSpace->PrepareMainColor(width, height, sceneColor))
                return;
        }

        const HiZPyramid& hiz = m_ScreenSpace->MainHiZ();
        const ColorPyramid& colorPyramid = m_ScreenSpace->MainColor();

        const glm::mat4 projection = m_Renderer->JitterProjection(camera.projection);
        const glm::mat4 invProjection = glm::inverse(projection);
        const glm::mat4 invView = glm::inverse(camera.view);
        const int readIndex = m_HistoryIndex;
        const int writeIndex = 1 - m_HistoryIndex;
        m_Frame = (m_Frame + 1) % 64;

        const auto setSizes = [&](const std::shared_ptr<ComputeShader>& shader)
        {
            shader->SetInt("uFullSizeX", static_cast<int>(width));
            shader->SetInt("uFullSizeY", static_cast<int>(height));
            shader->SetInt("uTraceSizeX", static_cast<int>(m_TraceWidth));
            shader->SetInt("uTraceSizeY", static_cast<int>(m_TraceHeight));
            shader->SetInt("uDivisor", m_Divisor);
        };

        {
            GpuScope scope(profiler, "SSGI Trace");

            m_TracePipeline->Bind();
            api->BindTextureUnit(kUnitSource, colorPyramid.texture->GetHandle());
            api->BindTextureUnit(kUnitHiZ, hiz.texture->GetHandle());
            api->BindTextureUnit(kUnitNormal, prepass->GetColorAttachment());
            m_Trace->BindImage(0, TextureAccess::WriteOnly, 0);
            m_TraceSky->BindImage(1, TextureAccess::WriteOnly, 0);

            m_TraceShader->SetMat4("uProjection", projection);
            m_TraceShader->SetMat4("uInvProjection", invProjection);
            m_TraceShader->SetMat4("uInvView", invView);
            m_TraceShader->SetMat4("uPrevViewProj", m_PrevViewProj);
            setSizes(m_TraceShader);
            m_TraceShader->SetInt("uMaxSteps", m_Settings.MaxSteps());
            m_TraceShader->SetInt("uMaxLevel", static_cast<int>(hiz.levels) - 1);
            m_TraceShader->SetFloat("uMaxDistance", m_Settings.maxDistance);
            m_TraceShader->SetFloat("uThickness", m_Settings.thickness);
            m_TraceShader->SetFloat("uNear", std::max(camera.nearPlane, 0.001f));
            m_TraceShader->SetBool("uDiffuseSource", cvSsgiDiffuseSource.Get());
            m_TraceShader->SetFloat("uColorLod", std::min(m_Settings.ColorLod(), static_cast<float>(colorPyramid.levels - 1)));
            m_TraceShader->SetInt("uFrame", static_cast<int>(m_Frame));
            Dispatch(m_TracePipeline, m_TraceWidth, m_TraceHeight);
        }

        {
            GpuScope scope(profiler, "SSGI Temporal");

            m_TemporalPipeline->Bind();
            api->BindTextureUnit(kUnitSource, m_Trace->GetHandle());
            api->BindTextureUnit(kUnitHiZ, hiz.texture->GetHandle());
            api->BindTextureUnit(kUnitHistory, m_History[readIndex]->GetHandle());
            api->BindTextureUnit(kUnitHistoryDepth, m_HistoryDepth[readIndex]->GetHandle());
            m_History[writeIndex]->BindImage(0, TextureAccess::WriteOnly, 0);
            m_HistoryDepth[writeIndex]->BindImage(1, TextureAccess::WriteOnly, 0);
            api->BindTextureUnit(kUnitSky, m_TraceSky->GetHandle());
            api->BindTextureUnit(kUnitHistorySky, m_HistorySky[readIndex]->GetHandle());
            m_HistorySky[writeIndex]->BindImage(2, TextureAccess::WriteOnly, 0);

            m_TemporalShader->SetMat4("uProjection", projection);
            m_TemporalShader->SetMat4("uInvProjection", invProjection);
            m_TemporalShader->SetMat4("uInvView", invView);
            m_TemporalShader->SetMat4("uPrevViewProj", m_PrevViewProj);
            setSizes(m_TemporalShader);
            m_TemporalShader->SetBool("uHistoryValid", m_HistoryValid);
            m_TemporalShader->SetFloat("uBlend", kHistoryBlend);
            Dispatch(m_TemporalPipeline, m_TraceWidth, m_TraceHeight);
        }

        std::shared_ptr<Texture2D> filtered = m_History[writeIndex];
        std::shared_ptr<Texture2D> filteredSky = m_HistorySky[writeIndex];
        {
            GpuScope scope(profiler, "SSGI Filter");

            // The history itself stays unfiltered : the filter only serves what is shown
            const int passes = m_Settings.FilterPasses();
            for (int i = 0; i < passes; i++)
            {
                const std::shared_ptr<Texture2D>& target = m_Filter[i % 2];

                m_AtrousPipeline->Bind();
                api->BindTextureUnit(kUnitSource, filtered->GetHandle());
                api->BindTextureUnit(kUnitHiZ, hiz.texture->GetHandle());
                api->BindTextureUnit(kUnitNormal, prepass->GetColorAttachment());
                const std::shared_ptr<Texture2D>& targetSky = m_FilterSky[i % 2];
                api->BindTextureUnit(kUnitSky, filteredSky->GetHandle());
                target->BindImage(0, TextureAccess::WriteOnly, 0);
                targetSky->BindImage(1, TextureAccess::WriteOnly, 0);

                m_AtrousShader->SetMat4("uInvProjection", invProjection);
                setSizes(m_AtrousShader);
                m_AtrousShader->SetInt("uStep", 1 << i);
                Dispatch(m_AtrousPipeline, m_TraceWidth, m_TraceHeight);

                filtered = target;
                filteredSky = targetSky;
            }
        }

        {
            GpuScope scope(profiler, "SSGI Upsample");

            m_UpsamplePipeline->Bind();
            api->BindTextureUnit(kUnitSource, filtered->GetHandle());
            api->BindTextureUnit(kUnitHiZ, hiz.texture->GetHandle());
            api->BindTextureUnit(kUnitNormal, prepass->GetColorAttachment());
            api->BindTextureUnit(kUnitSky, filteredSky->GetHandle());
            m_Result->BindImage(0, TextureAccess::WriteOnly, 0);
            m_ResultSky->BindImage(1, TextureAccess::WriteOnly, 0);

            m_UpsampleShader->SetMat4("uInvProjection", invProjection);
            setSizes(m_UpsampleShader);
            Dispatch(m_UpsamplePipeline, width, height);
        }

        m_HistoryIndex = writeIndex;
        m_HistoryValid = true;
        m_Produced = true;
    }

}
