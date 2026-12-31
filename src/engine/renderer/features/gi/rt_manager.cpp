#include "rt_manager.hpp"

#include <algorithm>
#include <cmath>
#include <functional>

#include <glm/gtc/matrix_transform.hpp>

#include "engine/assets/project/quality.hpp"
#include "engine/core/diagnostics/logger.hpp"
#include "engine/renderer/features/lighting/light_manager.hpp"
#include "engine/renderer/features/lighting/probe_manager.hpp"
#include "engine/renderer/features/temporal/velocity_manager.hpp"
#include "engine/renderer/rhi/gpu_profiler.hpp"
#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"
#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/render_pass.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/resources/acceleration/raytracing_scene.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/resources/framebuffer/framebuffer.hpp"
#include "engine/renderer/rhi/resources/texture/cubemap/cubemap.hpp"
#include "engine/renderer/rhi/resources/texture/cubemap/envmap.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"
#include "engine/renderer/rhi/shader/compute_shader.hpp"
#include "engine/world/engine.hpp"

namespace Shard::Engine::Rendering {

    namespace {

        constexpr const char* kGBufferPassName = "GBufferPass";

        // A model that stops moving stays with the moving ones : the static structure is only rebuilt once the set of movers has not grown for that long
        constexpr int kDynamicSettleFrames = 90;

        // Images of one pixel per texel the model keeps (rt_manager.hpp)
        constexpr uint64_t kImageCount = 11;

        // The accumulation in the world (common/rt_cache.glsl) : the size of a cell of its table, the pixels a cell is wide, and how far from where the cells are
        // laid from the render origin may go
        constexpr uint32_t kCacheCellBytes = 64;
        constexpr float kCachePixels = 20.0f;
        constexpr float kCacheRange = 16384.0f;

        std::shared_ptr<Texture2D> MakeTexture(uint32_t width, uint32_t height)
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

            return Texture2D::Create(specs, static_cast<const void*>(nullptr));
        }

        // The set of models in the world, and where the render origin is : the triangles are relative to it
        uint64_t SceneSignature(const RenderSnapshot& snapshot)
        {
            uint64_t hash = 1469598103934665603ull ^ snapshot.meshes.size();
            for (const MeshProxy& mesh : snapshot.meshes)
                hash = (hash ^ std::hash<uint64_t>{}(uint64_t(mesh.key))) * 1099511628211ull;

            const Core::DVec3 origin = snapshot.renderOrigin.ToDVec3();
            for (const double axis : {double(origin.x), double(origin.y), double(origin.z)})
                hash = (hash ^ std::hash<double>{}(axis)) * 1099511628211ull;
            return hash;
        }
    }

    const char* RTDebugName(RTDebug debug)
    {
        switch (debug)
        {
            case RTDebug::Off: return "off";
            case RTDebug::Irradiance: return "irradiance";
            case RTDebug::Noisy: return "noisy";
        }
        return "off";
    }

    RTSettings RTSettings::FromJson(const nlohmann::json& json)
    {
        RTSettings settings;
        if (!json.is_object())
            return settings;

        const auto number = [&json](const char* key, float fallback, float lo, float hi)
        {
            auto it = json.find(key);
            if (it == json.end() || !it->is_number())
                return fallback;
            const float value = it->get<float>();
            return std::isfinite(value) ? std::clamp(value, lo, hi) : fallback;
        };

        settings.samples = int(number("samples", float(settings.samples), 1.0f, 8.0f));
        settings.bounces = int(number("bounces", float(settings.bounces), 1.0f, 4.0f));
        settings.intensity = number("intensity", settings.intensity, 0.0f, 8.0f);
        settings.history = int(number("history", float(settings.history), 1.0f, 128.0f));
        settings.filterPasses = int(number("filterPasses", float(settings.filterPasses), 0.0f, 5.0f));
        if (auto it = json.find("feedback"); it != json.end() && it->is_boolean())
            settings.feedback = it->get<bool>();
        if (auto it = json.find("cache"); it != json.end() && it->is_boolean())
            settings.cache = it->get<bool>();

        if (auto it = json.find("debug"); it != json.end() && it->is_string())
        {
            const std::string name = it->get<std::string>();
            for (RTDebug debug : {RTDebug::Off, RTDebug::Irradiance, RTDebug::Noisy})
                if (name == RTDebugName(debug))
                    settings.debug = debug;
        }
        return settings;
    }

    nlohmann::json RTSettings::ToJson() const
    {
        return nlohmann::json{
            {"samples", samples},
            {"bounces", bounces},
            {"intensity", intensity},
            {"history", history},
            {"filterPasses", filterPasses},
            {"feedback", feedback},
            {"cache", cache},
            {"debug", RTDebugName(debug)},
        };
    }

    std::vector<GISettingDesc> RTSettings::Describe()
    {
        const RTSettings defaults;
        std::vector<GISettingDesc> list;

        const auto add = [&list](const char* key, const char* label, GISettingDesc::Type type, nlohmann::json value, double min, double max)
        {
            GISettingDesc desc;
            desc.key = key;
            desc.label = label;
            desc.type = type;
            desc.defaultValue = std::move(value);
            desc.min = min;
            desc.max = max;
            list.push_back(std::move(desc));
        };

        add("samples", "Paths per pixel", GISettingDesc::Type::Int, defaults.samples, 1, 8);
        add("bounces", "Bounces", GISettingDesc::Type::Int, defaults.bounces, 1, 4);
        add("intensity", "Intensity", GISettingDesc::Type::Float, defaults.intensity, 0, 8);
        add("history", "Frames averaged", GISettingDesc::Type::Int, defaults.history, 1, 128);
        add("filterPasses", "Filter passes", GISettingDesc::Type::Int, defaults.filterPasses, 0, 5);
        add("feedback", "Reuse last frame's light", GISettingDesc::Type::Bool, defaults.feedback, 0, 1);
        add("cache", "World accumulation", GISettingDesc::Type::Bool, defaults.cache, 0, 1);

        add("debug", "Debug", GISettingDesc::Type::Enum, RTDebugName(defaults.debug), 0, 0);
        list.back().options = {"off", "irradiance", "noisy"};
        return list;
    }

    bool RTSettings::Capped(uint32_t maxQuality, RTSettings& out) const
    {
        out = *this;
        if (maxQuality == 0)
            return false;

        if (maxQuality == 1)
        {
            out.samples = 1;
            out.bounces = 1;
            out.filterPasses = std::min(filterPasses, 3);
        }
        else if (maxQuality == 2)
        {
            out.samples = 1;
            out.bounces = std::min(bounces, 2);
        }
        else if (maxQuality == 3)
            out.samples = std::min(samples, 2);
        return true;
    }

    std::shared_ptr<ComputePipeline> RTManager::Pipeline(const std::shared_ptr<ComputeShader>& shader, const char* name)
    {
        if (!shader || !shader->IsValid())
            return nullptr;

        ComputePipelineSpecifications specs;
        specs.shader = shader;
        specs.debugName = name;
        return m_Renderer->GetOrAddComputePipeline(specs);
    }

    void RTManager::Init(IRenderContext* renderer, std::shared_ptr<ProbeManager> probes, std::shared_ptr<VelocityManager> velocity)
    {
        m_Renderer = renderer;
        m_Probes = std::move(probes);
        m_Velocity = std::move(velocity);
        m_Ready = false;

        // The shaders use GL_EXT_ray_query : they are not even loaded elsewhere
        RendererAPI* api = RendererAPI::Current();
        if (!api || api->GetAPI() != RendererAPI::API::Vulkan || !api->SupportsRayQuery())
            return;

        const Filesystem::Path root = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders/compute/rt";
        const auto load = [&](const char* name, bool multisampled)
        {
            const std::vector<std::string> defines = multisampled ? std::vector<std::string>{"SHARD_GBUFFER_MS"} : std::vector<std::string>{};
            std::shared_ptr<ComputeShader> shader = ComputeShader::Create(root / name, defines);
            if (!shader || !shader->IsValid())
                DEBUG_ERROR(std::string("RTManager : failed to load ") + name);
            return shader;
        };

        bool loaded = true;
        for (int variant = 0; variant < 2; variant++)
        {
            m_TraceShader[variant] = load("rt_trace.comp", variant == 1);
            m_TemporalShader[variant] = load("rt_temporal.comp", variant == 1);
            m_FilterShader[variant] = load("rt_atrous.comp", variant == 1);
            m_CacheShader[variant] = load("rt_cache.comp", variant == 1);

            m_TracePipeline[variant] = Pipeline(m_TraceShader[variant], variant ? "RTTraceMS" : "RTTrace");
            m_TemporalPipeline[variant] = Pipeline(m_TemporalShader[variant], variant ? "RTTemporalMS" : "RTTemporal");
            m_FilterPipeline[variant] = Pipeline(m_FilterShader[variant], variant ? "RTFilterMS" : "RTFilter");
            m_CachePipeline[variant] = Pipeline(m_CacheShader[variant], variant ? "RTCacheMS" : "RTCache");
            loaded = loaded && m_TracePipeline[variant] && m_TemporalPipeline[variant] && m_FilterPipeline[variant] && m_CachePipeline[variant];
        }

        m_Ready = loaded && m_Probes && m_Velocity;
        if (!m_Ready)
        {
            DEBUG_ERROR("RTManager : a shader is missing, the hardware ray traced GI model is unavailable.");
            return;
        }

        std::shared_ptr<RenderPass> pass = std::make_shared<RenderPass>();
        pass->target = nullptr;
        pass->allowResize = false;
        pass->allowCulling = false;
        pass->graphSideEffects = true;
        pass->enabled = false;
        renderer->AddRenderPass(pass, kPassName, {});
        // Reads the G-buffer (UpdateGBufferDependency) and the velocity ; the lighting waits for what the forward pass waits for
        renderer->AddDependencyToPass(kPassName, VelocityManager::kPassName);
        renderer->AddDependencyToPass("ForwardPass", kPassName);
    }

    // Switching pipelines removes the G-buffer pass, and the dependency on it with it
    void RTManager::UpdateGBufferDependency()
    {
        const std::shared_ptr<RenderPass> gbuffer = m_Renderer->HasRenderPass(kGBufferPassName) ? m_Renderer->GetRenderPass(kGBufferPassName) : nullptr;
        if (gbuffer == m_GBufferPass.lock())
            return;

        m_GBufferPass = gbuffer;
        m_HaveHistory = false;
        if (gbuffer)
        {
            m_Renderer->RemoveDependencyFromPass(kPassName, kGBufferPassName);
            m_Renderer->AddDependencyToPass(kPassName, kGBufferPassName);
        }
    }

    bool RTManager::IsUsable() const
    {
        return m_Ready && Projects::QualityMaxGI() > 0 && m_Renderer->HasRenderPass(kGBufferPassName);
    }

    void RTManager::SetActive(bool active)
    {
        if (m_Active == active)
            return;

        m_Active = active;
        m_Reset = true;
        m_Produced = false;
        m_HaveHistory = false;

        if (!active)
            ReleaseResources();
    }

    void RTManager::StopRequestingScene()
    {
        if (m_Requesting && m_Probes)
            m_Probes->SetSceneRequested(false);
        m_Requesting = false;
    }

    void RTManager::ReleaseResources()
    {
        StopRequestingScene();
        m_Noisy.reset();
        m_Output.reset();
        for (auto& texture : m_History) texture.reset();
        for (auto& texture : m_Moments) texture.reset();
        for (auto& texture : m_Surface) texture.reset();
        for (auto& texture : m_Work) texture.reset();
        m_Width = m_Height = 0;
        m_Scene.reset();
        m_LightBuffer.reset();
        m_CacheBuffer.reset();
        m_Sky.reset();
        m_LastMatrix.clear();
        m_Dynamic.clear();
        m_Excluded.clear();
        m_DynamicStable = 0;
        m_HaveHistory = false;
    }

    void RTManager::Update()
    {
        if (!m_Ready)
            return;

        UpdateGBufferDependency();

        const RenderSnapshot& snapshot = m_Renderer->GetSnapshot();

        // The preset may change while the engine runs
        const bool allowed = m_Requested.Capped(Projects::QualityMaxGI(), m_Settings);
        const bool active = m_Active && allowed && snapshot.camera.valid && IsUsable();

        if (auto pass = m_Renderer->GetRenderPass(kPassName))
            pass->enabled = active;

        if (!active)
        {
            m_Produced = false;
            m_HaveHistory = false;
            // The model falls back to the probe volumes : nothing of this one is needed meanwhile
            if (m_Active && !IsUsable() && (m_Output || m_Requesting))
                ReleaseResources();
            return;
        }

        TrackMovingModels(snapshot);

        uint64_t signature = SceneSignature(snapshot);
        for (uint64_t key : m_Excluded)
            signature += std::hash<uint64_t>{}(key) * 0x9E3779B97F4A7C15ull;    // a sum : the order of the set does not matter
        m_Probes->SetSceneRequested(true, signature, m_Excluded);
        m_Probes->UpdateDynamicScene(snapshot, m_Dynamic);
        m_Requesting = true;
    }

    // As RCManager::TrackMovingModels : what moves, or says it may, goes in the small structure that is rebuilt each time it does
    void RTManager::TrackMovingModels(const RenderSnapshot& snapshot)
    {
        // The render origin follows the camera : when it moves every matrix changes, which is not a model moving
        const bool shifted = snapshot.originShift != glm::dvec3(0.0);

        bool added = false;
        std::unordered_set<uint64_t> present;
        present.reserve(snapshot.meshes.size());
        for (const MeshProxy& proxy : snapshot.meshes)
        {
            // Instance batches stay in the static scene ; a skinned mesh is traced in its bind pose
            if (!proxy.mesh || proxy.instances)
                continue;

            present.insert(proxy.key);
            auto it = m_LastMatrix.find(proxy.key);
            const bool moved = it != m_LastMatrix.end() && !shifted && it->second != proxy.worldMatrix;
            if (moved && m_Dynamic.insert(proxy.key).second)
                added = true;
            // A model that says it is not static is moving, or will : it never goes in the static structure
            if (!proxy.staticLighting && m_Dynamic.insert(proxy.key).second)
                m_Excluded.insert(proxy.key);

            if (it == m_LastMatrix.end())
                m_LastMatrix.emplace(proxy.key, proxy.worldMatrix);
            else
                it->second = proxy.worldMatrix;
        }

        // What left the world is forgotten
        if (m_LastMatrix.size() > present.size())
        {
            for (auto it = m_LastMatrix.begin(); it != m_LastMatrix.end();)
                it = present.count(it->first) ? std::next(it) : m_LastMatrix.erase(it);
            for (auto it = m_Dynamic.begin(); it != m_Dynamic.end();)
                it = present.count(*it) ? std::next(it) : m_Dynamic.erase(it);
        }

        if (m_Excluded == m_Dynamic)
        {
            m_DynamicStable = 0;
            return;
        }
        m_DynamicStable = added ? 0 : m_DynamicStable + 1;
        if (m_DynamicStable >= kDynamicSettleFrames)
        {
            DEBUG_INFO("RTManager : ", m_Dynamic.size(), " model(s) move, the static acceleration structure is rebuilt without them.");
            m_Excluded = m_Dynamic;
            m_DynamicStable = 0;
        }
    }

    bool RTManager::EnsureResources(const Framebuffer& gbuffer)
    {
        const uint32_t width = gbuffer.GetWidth();
        const uint32_t height = gbuffer.GetHeight();
        if (width == 0 || height == 0)
            return false;
        if (m_Output && width == m_Width && height == m_Height)
            return true;

        m_Width = width;
        m_Height = height;
        m_Noisy = MakeTexture(width, height);
        m_Output = MakeTexture(width, height);
        for (auto& texture : m_History) texture = MakeTexture(width, height);
        for (auto& texture : m_Moments) texture = MakeTexture(width, height);
        for (auto& texture : m_Surface) texture = MakeTexture(width, height);
        for (auto& texture : m_Work) texture = MakeTexture(width, height);
        m_HaveHistory = false;
        return m_Noisy && m_Output;
    }

    void RTManager::UploadLights()
    {
        std::vector<LightData> flat;
        for (const auto& light : m_Renderer->GetLightManager()->GetLights())
            if (light)
                flat.push_back(*light);

        m_LightCount = int(flat.size());
        if (flat.empty())
            flat.emplace_back();        // the binding is never left empty

        const uint32_t size = uint32_t(flat.size() * sizeof(LightData));
        if (!m_LightBuffer || m_LightBuffer->GetSize() != size)
            m_LightBuffer = StorageBuffer::Create(size);
        m_LightBuffer->SetData(flat.data(), size);
    }

    void RTManager::Dispatch(const std::shared_ptr<ComputePipeline>& pipeline)
    {
        m_Renderer->DispatchCompute(pipeline, (m_Width + 7) / 8, (m_Height + 7) / 8, 1, MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch);
    }

    void RTManager::Filter(const std::shared_ptr<Texture2D>& source, const std::shared_ptr<Texture2D>& target, int step, const Framebuffer& gbuffer, const glm::mat4& invViewProjection)
    {
        RendererAPI* api = m_Renderer->GetRendererAPI();
        const std::shared_ptr<ComputeShader>& shader = m_FilterShader[m_Variant];

        m_FilterPipeline[m_Variant]->Bind();
        api->BindTextureUnit(40, gbuffer.GetDepthAttachment());
        api->BindTextureUnit(41, gbuffer.GetColorAttachmentAt(1));
        api->BindTextureUnit(42, source->GetHandle());
        api->BindTextureUnit(43, m_Moments[m_Index]->GetHandle());
        target->BindImage(0, TextureAccess::WriteOnly, 0);
        shader->SetMat4("uInvViewProjection", invViewProjection);
        shader->SetVec3("uCameraPosition", m_Renderer->GetSnapshot().camera.position);
        shader->SetInt("uStep", step);
        Dispatch(m_FilterPipeline[m_Variant]);
    }

    void RTManager::Execute()
    {
        m_Produced = false;
        const bool hadHistory = m_HaveHistory;
        m_HaveHistory = false;      // a frame that returns early leaves nothing to reproject

        if (!m_Ready || !m_Active || !m_Probes->IsSceneBuilt())
            return;

        const RenderSnapshot& snapshot = m_Renderer->GetSnapshot();
        const CameraProxy& camera = snapshot.camera;
        const std::shared_ptr<RenderPass> gbufferPass = m_Renderer->GetRenderPass(kGBufferPassName);
        const std::shared_ptr<Framebuffer> gbuffer = gbufferPass ? gbufferPass->target : nullptr;
        if (!camera.valid || !gbuffer)
            return;

        const ProbeManager::SceneBuffers scene = m_Probes->GetSceneBuffers();
        if (!scene.bvh || !scene.positions || !scene.attribs || !scene.materials)
            return;

        if (!m_Scene)
            m_Scene = RaytracingScene::Create();
        if (!m_Scene)
            return;

        RendererAPI* api = m_Renderer->GetRendererAPI();
        GpuProfiler* profiler = api->GetGpuProfiler();

        {
            GpuScope scope(profiler, "RT Structures");
            RaytracingScene::Triangles triangles;
            triangles.buffer = scene.positions;
            triangles.staticCount = scene.staticTriangles;
            triangles.dynamicCount = scene.dynamicTriangles;
            triangles.staticRevision = scene.staticRevision;
            triangles.dynamicRevision = scene.revision;
            triangles.opaque = !scene.needsCandidates;
            if (!m_Scene->Update(triangles))
                return;
        }

        const bool resized = !m_Output || gbuffer->GetWidth() != m_Width || gbuffer->GetHeight() != m_Height;
        if (!EnsureResources(*gbuffer))
            return;

        m_Variant = gbuffer->GetSpecifications().multisampled && gbuffer->GetSpecifications().samplesCount > 1 ? 1 : 0;

        UploadLights();
        m_Sky = nullptr;
        if (const auto& sky = snapshot.environment.skybox)
            m_Sky = sky->GetPrefilter();

        // The same matrix the lighting rebuilds its positions with (DeferredPipeline)
        const glm::mat4 viewProjection = m_Renderer->JitterProjection(camera.projection) * camera.view;
        const glm::mat4 invViewProjection = glm::inverse(viewProjection);
        const uint32_t velocity = m_Velocity->GetTexture();
        const bool historyValid = hadHistory && !resized && !m_Reset && m_CameraKey == camera.key && velocity != 0 && m_Velocity->IsHistoryValid();
        // How far the positions have moved since the history : the render origin follows the camera
        const glm::vec3 originShift = historyValid ? glm::vec3(Core::WorldPosition::Offset(m_Origin, snapshot.renderOrigin)) : glm::vec3(0.0f);
        const glm::vec3 previousCamera = historyValid ? m_CameraPosition + originShift : camera.position;
        m_Frame = (m_Frame + 1) % 1024;

        const int write = m_Index, read = 1 - m_Index;
        const bool noisy = m_Settings.debug == RTDebug::Noisy;

        // The accumulation in the world. Its cells stay where they are while the render origin moves ; far enough from where they are laid from, float positions would
        // no longer tell them apart, and it starts over.
        const bool cache = m_Settings.cache && !noisy;
        glm::vec3 cacheOrigin(0.0f);
        float cacheCellScale = 0.0f;
        if (cache)
        {
            bool clear = false;
            if (!m_CacheBuffer)
            {
                m_CacheBuffer = StorageBuffer::Create(kCacheCells * kCacheCellBytes);
                clear = true;
            }
            cacheOrigin = glm::vec3(Core::WorldPosition::Offset(snapshot.renderOrigin, m_CacheAnchor));
            if (clear || glm::length(cacheOrigin) > kCacheRange)
            {
                m_CacheAnchor = snapshot.renderOrigin;
                cacheOrigin = glm::vec3(0.0f);
                m_CacheBuffer->Fill(0u);
                api->MemoryBarrier(MemoryBarrierBit::ShaderStorage);
            }
            // The height of a pixel for each unit of distance, from the vertical field of view (a cell of an orthographic view has no use for the distance)
            const float pixel = 2.0f / (std::max(std::abs(camera.projection[1][1]), 1e-3f) * float(m_Height));
            cacheCellScale = pixel * kCachePixels;
            m_CacheFrame++;
        }
        else
        {
            m_CacheBuffer.reset();
        }

        {
            GpuScope scope(profiler, "RT Trace");
            const std::shared_ptr<ComputeShader>& shader = m_TraceShader[m_Variant];

            m_TracePipeline[m_Variant]->Bind();
            scene.bvh->Bind(8);
            scene.positions->Bind(9);
            scene.attribs->Bind(10);
            scene.materials->Bind(11);
            m_LightBuffer->Bind(12);
            m_Scene->Bind(13);
            if (m_Sky)
                m_Sky->Bind(46);
            api->BindTextureUnit(40, gbuffer->GetDepthAttachment());
            api->BindTextureUnit(41, gbuffer->GetColorAttachmentAt(1));
            api->BindTextureUnit(44, m_History[read]->GetHandle());
            api->BindTextureUnit(47, m_Surface[read]->GetHandle());
            m_Noisy->BindImage(0, TextureAccess::WriteOnly, 0);

            shader->SetMat4("uInvViewProjection", invViewProjection);
            shader->SetVec3("uCameraPosition", camera.position);
            shader->SetInt("uFrame", static_cast<int>(m_Frame));
            shader->SetInt("uSamples", m_Settings.samples);
            shader->SetInt("uBounces", m_Settings.bounces);
            shader->SetInt("uLightCount", m_LightCount);
            shader->SetBool("uHasSky", m_Sky != nullptr);
            shader->SetFloat("uSkyIntensity", snapshot.environment.skyIntensity);
            shader->SetBool("uFeedback", m_Settings.feedback && historyValid);
            shader->SetBool("uHistoryValid", historyValid);
            shader->SetMat4("uPreviousViewProjection", m_ViewProjection * glm::translate(glm::mat4(1.0f), -originShift));
            shader->SetVec3("uPreviousCameraPosition", previousCamera);
            Dispatch(m_TracePipeline[m_Variant]);
        }

        GpuScope scope(profiler, "RT Denoise");

        if (noisy)
        {
            Filter(m_Noisy, m_Output, 0, *gbuffer, invViewProjection);
            m_Produced = true;
            return;
        }

        if (cache)
        {
            const std::shared_ptr<ComputeShader>& shader = m_CacheShader[m_Variant];
            const auto set = [&](int mode)
            {
                m_CachePipeline[m_Variant]->Bind();
                m_CacheBuffer->Bind(14);
                api->BindTextureUnit(40, gbuffer->GetDepthAttachment());
                api->BindTextureUnit(41, gbuffer->GetColorAttachmentAt(1));
                api->BindTextureUnit(42, m_Noisy->GetHandle());
                shader->SetMat4("uInvViewProjection", invViewProjection);
                shader->SetVec3("uCameraPosition", camera.position);
                shader->SetVec3("uCacheOrigin", cacheOrigin);
                shader->SetFloat("uCacheCellScale", cacheCellScale);
                shader->SetInt("uCacheFrame", static_cast<int>(m_CacheFrame));
                shader->SetInt("uMode", mode);
            };

            set(0);
            m_Renderer->DispatchCompute(m_CachePipeline[m_Variant], (m_Width + 7) / 8, (m_Height + 7) / 8, 1, MemoryBarrierBit::ShaderStorage);
            set(1);
            m_Renderer->DispatchCompute(m_CachePipeline[m_Variant], 512 / 8, (kCacheCells / 512) / 8, 1, MemoryBarrierBit::ShaderStorage);
        }

        {
            const std::shared_ptr<ComputeShader>& shader = m_TemporalShader[m_Variant];
            m_TemporalPipeline[m_Variant]->Bind();
            if (cache)
                m_CacheBuffer->Bind(14);
            else
                m_LightBuffer->Bind(14);      // the binding is never left empty : not read
            shader->SetBool("uUseCache", cache);
            shader->SetVec3("uCacheOrigin", cacheOrigin);
            shader->SetFloat("uCacheCellScale", cacheCellScale);
            api->BindTextureUnit(40, gbuffer->GetDepthAttachment());
            api->BindTextureUnit(41, gbuffer->GetColorAttachmentAt(1));
            api->BindTextureUnit(42, m_Noisy->GetHandle());
            api->BindTextureUnit(43, velocity != 0 ? velocity : m_Noisy->GetHandle());    // never read without a history
            api->BindTextureUnit(44, m_History[read]->GetHandle());
            api->BindTextureUnit(45, m_Moments[read]->GetHandle());
            api->BindTextureUnit(47, m_Surface[read]->GetHandle());
            m_Work[0]->BindImage(0, TextureAccess::WriteOnly, 0);
            m_Moments[write]->BindImage(1, TextureAccess::WriteOnly, 0);
            m_Surface[write]->BindImage(2, TextureAccess::WriteOnly, 0);
            shader->SetMat4("uInvViewProjection", invViewProjection);
            shader->SetVec3("uCameraPosition", camera.position);
            shader->SetVec3("uPreviousCameraPosition", previousCamera);
            shader->SetBool("uHistoryValid", historyValid);
            shader->SetFloat("uMaxHistory", float(m_Settings.history));
            Dispatch(m_TemporalPipeline[m_Variant]);
        }

        // What the next frame accumulates into is the output of the first filter pass : less noise to start from, and no more blur than that one adds
        const int passes = m_Settings.filterPasses;
        std::shared_ptr<Texture2D> source = m_Work[0];
        for (int pass = 0; pass < passes; pass++)
        {
            const std::shared_ptr<Texture2D>& target = pass == 0 ? m_History[write] : (pass == passes - 1 ? m_Output : m_Work[size_t(1 + (pass - 1) % 2)]);
            Filter(source, target, 1 << pass, *gbuffer, invViewProjection);
            source = target;
        }
        if (passes == 0)
            Filter(m_Work[0], m_History[write], 0, *gbuffer, invViewProjection);
        if (passes <= 1)
            Filter(m_History[write], m_Output, 0, *gbuffer, invViewProjection);

        m_Index = read;
        m_Reset = false;
        m_HaveHistory = true;
        m_CameraKey = camera.key;
        m_CameraPosition = camera.position;
        m_ViewProjection = viewProjection;
        m_Origin = snapshot.renderOrigin;
        m_Produced = true;
    }

    uint64_t RTManager::GetResultHandle() const
    {
        return m_Active && m_Produced && m_Output ? m_Output->GetBindlessHandle() : 0;
    }

    float RTManager::GetGpuMs() const
    {
        RendererAPI* api = m_Renderer ? m_Renderer->GetRendererAPI() : nullptr;
        GpuProfiler* profiler = api ? api->GetGpuProfiler() : nullptr;
        if (!profiler || !profiler->IsEnabled())
            return 0.0f;

        for (const GpuProfiler::Timing& timing : profiler->Latest())
            if (timing.name == kPassName)
                return timing.ms;
        return 0.0f;
    }

    uint64_t RTManager::GetVramBytes() const
    {
        const uint64_t images = m_Output ? uint64_t(m_Width) * m_Height * 8 * kImageCount : 0;
        return images + (m_Scene ? m_Scene->GetMemoryBytes() : 0) + (m_CacheBuffer ? m_CacheBuffer->GetSize() : 0);
    }

}
