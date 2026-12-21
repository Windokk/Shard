#include "rc_manager.hpp"

#include <algorithm>
#include <cmath>
#include <functional>

#include "engine/core/config/cvar.hpp"
#include "engine/core/diagnostics/logger.hpp"
#include "engine/renderer/features/gi/gi_provider.hpp"
#include "engine/renderer/features/lighting/probe_manager.hpp"
#include "engine/renderer/rhi/gpu_profiler.hpp"
#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"
#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/render_pass.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/resources/texture/cubemap/cubemap.hpp"
#include "engine/renderer/rhi/resources/texture/cubemap/envmap.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"
#include "engine/renderer/rhi/shader/compute_shader.hpp"
#include "engine/world/engine.hpp"

namespace Shard::Engine::Rendering {

    namespace {

        // Weight of a new ray in the history of its texel
        constexpr float kRayBlend = 0.25f;

        // Cascade n+1 rays are this many times longer than cascade n's
        constexpr float kIntervalGrowth = 4.0f;

        std::shared_ptr<Texture2D> MakeTexture(uint32_t width, uint32_t height, TextureInternalFormat internalFormat)
        {
            TextureSpecifications specs;
            specs.width = width;
            specs.height = height;
            specs.format = internalFormat == TextureInternalFormat::R16F ? TextureFormat::RED : TextureFormat::RGBA;
            specs.internalFormat = internalFormat;
            specs.minFilter = TextureFilter::Nearest;
            specs.magFilter = TextureFilter::Nearest;
            specs.wrapS = TextureWrap::ClampEdge;
            specs.wrapT = TextureWrap::ClampEdge;
            specs.generateMips = false;
            specs.immutableStorage = true;

            return Texture2D::Create(specs, static_cast<const void*>(nullptr));
        }

        glm::ivec3 FloorDiv(const glm::vec3& position, float spacing)
        {
            return glm::ivec3(glm::floor(position / spacing));
        }

        constexpr int kDynamicSettleFrames = 90;

        // A hash of the models of the snapshot, to notice that the world's geometry changed (not that something moved).
        uint64_t SceneSignature(const RenderSnapshot& snapshot)
        {
            uint64_t hash = 1469598103934665603ull ^ snapshot.meshes.size();
            for (const MeshProxy& mesh : snapshot.meshes)
                hash = (hash ^ std::hash<uint64_t>{}(uint64_t(mesh.key))) * 1099511628211ull;
            return hash;
        }
    }

    int RCSettings::Grid() const
    {
        switch (quality)
        {
            case RCQuality::Low: return 16;
            case RCQuality::Medium: return 24;
            case RCQuality::High: return 32;
            case RCQuality::Ultra: return 48;
        }
        return 32;
    }

    float RCSettings::EffectiveSpacing() const
    {
        return spacing > 0.0f ? spacing : 16.0f / float(Grid());
    }

    float RCSettings::EffectiveFirstInterval() const
    {
        // At least a cell's diagonal (1.73 spacings) : the probe must reach the surface next to it
        return firstInterval > 0.0f ? firstInterval : 2.0f * EffectiveSpacing();
    }

    int RCSettings::MaxCascades() const
    {
        // 16 : 16 8 4 2 ; 24 : 24 12 6 3 ; 32 : 32 16 8 4 2 ; 48 : 48 24 12 6 3
        int count = 1;
        for (int grid = Grid(); grid % 2 == 0 && grid / 2 >= 2 && count < RCManager::kMaxCascades; grid /= 2)
            count++;
        return count;
    }

    int RCSettings::EffectiveCascades() const
    {
        return std::clamp(cascades, 2, std::max(MaxCascades(), 2));
    }

    int RCSettings::EffectiveDirections() const
    {
        // The widest atlas, (grid^2 * tile) texels, must stay inside the 16384 of the smallest GPU limits
        int tile = std::clamp(directions, 2, 8);
        while (tile > 2 && Grid() * Grid() * tile > 16384)
            tile--;
        return tile;
    }

    bool RCSettings::SameLayout(const RCSettings& other) const
    {
        return quality == other.quality && EffectiveCascades() == other.EffectiveCascades() && EffectiveDirections() == other.EffectiveDirections()
            && EffectiveSpacing() == other.EffectiveSpacing() && EffectiveFirstInterval() == other.EffectiveFirstInterval() && farInterval == other.farInterval;
    }

    const char* RCQualityName(RCQuality quality)
    {
        switch (quality)
        {
            case RCQuality::Low: return "low";
            case RCQuality::Medium: return "medium";
            case RCQuality::High: return "high";
            case RCQuality::Ultra: return "ultra";
        }
        return "high";
    }

    const char* RCDebugName(RCDebug debug)
    {
        switch (debug)
        {
            case RCDebug::Off: return "off";
            case RCDebug::Irradiance: return "irradiance";
            case RCDebug::Confidence: return "confidence";
            case RCDebug::Weight: return "weight";
        }
        return "off";
    }

    RCSettings RCSettings::FromJson(const nlohmann::json& json)
    {
        RCSettings settings;
        if (!json.is_object())
            return settings;

        if (auto it = json.find("quality"); it != json.end() && it->is_string())
        {
            const std::string name = it->get<std::string>();
            for (RCQuality quality : {RCQuality::Low, RCQuality::Medium, RCQuality::High, RCQuality::Ultra})
                if (name == RCQualityName(quality))
                    settings.quality = quality;
        }

        if (auto it = json.find("debug"); it != json.end() && it->is_string())
        {
            const std::string name = it->get<std::string>();
            for (RCDebug debug : {RCDebug::Off, RCDebug::Irradiance, RCDebug::Confidence, RCDebug::Weight})
                if (name == RCDebugName(debug))
                    settings.debug = debug;
        }

        const auto number = [&json](const char* key, float fallback, float lo, float hi)
        {
            auto it = json.find(key);
            if (it == json.end() || !it->is_number())
                return fallback;
            const float value = it->get<float>();
            return std::isfinite(value) ? std::clamp(value, lo, hi) : fallback;
        };

        settings.cascades = int(number("cascades", float(settings.cascades), 2.0f, float(RCManager::kMaxCascades)));
        settings.spacing = number("spacing", settings.spacing, 0.0f, 4.0f);
        settings.directions = int(number("directions", float(settings.directions), 2.0f, 8.0f));
        settings.firstInterval = number("firstInterval", settings.firstInterval, 0.0f, 16.0f);
        settings.bounce = number("bounce", settings.bounce, 0.0f, 0.95f);
        settings.intensity = number("intensity", settings.intensity, 0.0f, 8.0f);
        settings.farInterval = int(number("farInterval", float(settings.farInterval), 1.0f, 8.0f));
        settings.mergeVisibility = int(number("mergeVisibility", float(settings.mergeVisibility), 0.0f, 2.0f));
        return settings;
    }

    nlohmann::json RCSettings::ToJson() const
    {
        return nlohmann::json{
            {"quality", RCQualityName(quality)},
            {"cascades", cascades},
            {"spacing", spacing},
            {"directions", directions},
            {"firstInterval", firstInterval},
            {"bounce", bounce},
            {"intensity", intensity},
            {"farInterval", farInterval},
            {"mergeVisibility", mergeVisibility},
            {"debug", RCDebugName(debug)},
        };
    }

    std::vector<GISettingDesc> RCSettings::Describe()
    {
        const RCSettings defaults;
        std::vector<GISettingDesc> list;

        GISettingDesc quality;
        quality.key = "quality";
        quality.label = "Quality (probes of cascade 0)";
        quality.type = GISettingDesc::Type::Enum;
        quality.defaultValue = RCQualityName(defaults.quality);
        quality.options = {"low", "medium", "high", "ultra"};
        list.push_back(quality);

        const auto number = [&list](const char* key, const char* label, GISettingDesc::Type type, double value, double lo, double hi)
        {
            GISettingDesc desc;
            desc.key = key;
            desc.label = label;
            desc.type = type;
            desc.defaultValue = value;
            desc.min = lo;
            desc.max = hi;
            list.push_back(desc);
        };

        number("cascades", "Cascades", GISettingDesc::Type::Int, defaults.cascades, 2, RCManager::kMaxCascades);
        number("spacing", "Cascade 0 spacing (m, 0 : auto)", GISettingDesc::Type::Float, defaults.spacing, 0.0, 4.0);
        number("directions", "Cascade 0 directions (per side)", GISettingDesc::Type::Int, defaults.directions, 2, 8);
        number("firstInterval", "First interval (m, 0 : auto)", GISettingDesc::Type::Float, defaults.firstInterval, 0.0, 16.0);
        number("bounce", "Bounce gain", GISettingDesc::Type::Float, defaults.bounce, 0.0, 0.95);
        number("intensity", "Intensity", GISettingDesc::Type::Float, defaults.intensity, 0.0, 8.0);
        number("farInterval", "Far cascades : trace 1 frame in", GISettingDesc::Type::Int, defaults.farInterval, 1, 8);
        number("mergeVisibility", "Merge wall rays (0 off, 1 cone, 2 full)", GISettingDesc::Type::Int, defaults.mergeVisibility, 0, 2);

        GISettingDesc debug;
        debug.key = "debug";
        debug.label = "Debug view";
        debug.type = GISettingDesc::Type::Enum;
        debug.defaultValue = RCDebugName(defaults.debug);
        debug.options = {"off", "irradiance", "confidence", "weight"};
        list.push_back(debug);
        return list;
    }

    std::shared_ptr<ComputePipeline> RCManager::Pipeline(const std::shared_ptr<ComputeShader>& shader, const char* name)
    {
        if (!shader)
            return nullptr;

        ComputePipelineSpecifications specs;
        specs.shader = shader;
        specs.debugName = name;
        return m_Renderer->GetOrAddComputePipeline(specs);
    }

    void RCManager::Init(IRenderContext* renderer, std::shared_ptr<ProbeManager> probes)
    {
        m_Renderer = renderer;
        m_Probes = std::move(probes);
        m_Ready = false;

        if (RendererAPI::Current() && RendererAPI::Current()->GetAPI() == RendererAPI::API::Null)
            return;

        const Filesystem::Path root = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders/compute/rc";
        const auto load = [&](const char* name)
        {
            std::shared_ptr<ComputeShader> shader = ComputeShader::Create(root / name);
            if (!shader)
                DEBUG_ERROR(std::string("RCManager : failed to load ") + name);
            return shader;
        };

        m_TraceShader = load("rc_trace.comp");
        m_VisibilityShader = load("rc_visibility.comp");
        m_MergeVisShader = load("rc_mergevis.comp");
        m_MergeShader = load("rc_merge.comp");
        m_SHShader = load("rc_sh.comp");

        m_TracePipeline = Pipeline(m_TraceShader, "RCTrace");
        m_VisibilityPipeline = Pipeline(m_VisibilityShader, "RCVisibility");
        m_MergeVisPipeline = Pipeline(m_MergeVisShader, "RCMergeVis");
        m_MergePipeline = Pipeline(m_MergeShader, "RCMerge");
        m_SHPipeline = Pipeline(m_SHShader, "RCSH");

        m_Ready = m_Probes && m_TracePipeline && m_VisibilityPipeline && m_MergeVisPipeline && m_MergePipeline && m_SHPipeline;
        if (!m_Ready)
        {
            DEBUG_ERROR("RCManager : a shader is missing, the radiance cascades model is unavailable.");
            return;
        }

        std::shared_ptr<RenderPass> pass = std::make_shared<RenderPass>();
        pass->target = nullptr;
        pass->allowResize = false;
        pass->allowCulling = false;
        pass->graphSideEffects = true;
        pass->enabled = false;
        renderer->AddRenderPass(pass, kPassName, {});
        renderer->AddDependencyToPass("ForwardPass", kPassName);
    }

    void RCManager::SetActive(bool active)
    {
        if (m_Active == active)
            return;

        m_Active = active;
        m_Reset = true;
        m_Produced = false;

        if (!active)
        {
            if (m_Probes)
                m_Probes->SetSceneRequested(false);
            for (Cascade& cascade : m_Cascade)
                cascade = Cascade{};
            m_Dist.reset();
            m_Neighbors.reset();
            m_SH.reset();
            m_LightBuffer.reset();
            m_LastMatrix.clear();
            m_Dynamic.clear();
            m_Excluded.clear();
            m_DynamicStable = 0;
            m_Cascades = 0;
            m_VramBytes = 0;
            m_HaveBases = false;
            m_HaveBounce = false;
        }
    }

    void RCManager::SetSettings(const RCSettings& settings)
    {
        if (!m_Settings.SameLayout(settings))
            m_Reset = true;
        m_Settings = settings;
    }

    void RCManager::Update()
    {
        if (!m_Ready)
            return;

        const RenderSnapshot& snapshot = m_Renderer->GetSnapshot();
        const bool active = m_Active && snapshot.camera.valid;

        if (auto pass = m_Renderer->GetRenderPass(kPassName))
            pass->enabled = active;

        if (!active)
        {
            m_Produced = false;
            return;
        }

        TrackMovingModels(snapshot);

        m_SceneSignature = SceneSignature(snapshot);
        for (uint64_t key : m_Excluded)
            m_SceneSignature += std::hash<uint64_t>{}(key) * 0x9E3779B97F4A7C15ull;    // a sum : the order of the set does not matter
        m_Probes->SetSceneRequested(true, m_SceneSignature, m_Excluded);
        m_Probes->UpdateDynamicScene(snapshot, m_Dynamic);
    }

    void RCManager::TrackMovingModels(const RenderSnapshot& snapshot)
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
            // A model that says it is not static is moving, or will : it never goes in the static BVH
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
            DEBUG_INFO("RCManager : ", m_Dynamic.size(), " model(s) move, the static BVH is rebuilt without them.");
            m_Excluded = m_Dynamic;
            m_DynamicStable = 0;
        }
    }

    bool RCManager::EnsureResources()
    {
        const int cascades = m_Settings.EffectiveCascades();
        const int tile0 = m_Settings.EffectiveDirections();
        const int grid0 = m_Settings.Grid();

        if (m_SH && m_Cascades == cascades && m_Directions == tile0 && m_Grid == grid0 && !m_Reset)
            return true;

        // A settings change that does not change the layout (the ray lengths, the spacing, the far interval) only needs the textures to be started again
        const bool sameTextures = m_SH && m_Cascades == cascades && m_Directions == tile0 && m_Grid == grid0;

        m_Cascades = cascades;
        m_Directions = tile0;
        m_Grid = grid0;
        m_HaveBases = false;
        m_HaveBounce = false;

        if (!sameTextures)
        {
            m_VramBytes = 0;
            for (Cascade& cascade : m_Cascade)
                cascade = Cascade{};
            m_Dist.reset();
            m_Neighbors.reset();
            m_SH.reset();
        }

        bool ok = true;
        for (int n = 0; n < cascades; n++)
        {
            Cascade& c = m_Cascade[n];
            c.grid = grid0 >> n;
            c.tile = tile0 << n;
            c.spacing = m_Settings.EffectiveSpacing() * float(1 << n);
            c.tMin = n == 0 ? 0.0f : m_Settings.EffectiveFirstInterval() * std::pow(kIntervalGrowth, float(n - 1));
            c.tMax = m_Settings.EffectiveFirstInterval() * std::pow(kIntervalGrowth, float(n));
            // The cascades from the third on change slowly : traced in turns
            c.stride = n >= 2 ? m_Settings.farInterval : 1;

            if (sameTextures)
                continue;

            const uint32_t width = uint32_t(c.grid * c.grid * c.tile);
            const uint32_t height = uint32_t(c.grid * c.tile);

            c.raw = MakeTexture(width, height, TextureInternalFormat::RGBA16F);
            ok = ok && c.raw;
            m_VramBytes += uint64_t(width) * height * 8;

            if (n < cascades - 1)
            {
                c.merged = MakeTexture(width, height, TextureInternalFormat::RGBA16F);
                c.visibility = MakeTexture(uint32_t(c.grid * c.grid), uint32_t(c.grid), TextureInternalFormat::R16F);
                c.mergeVis = MakeTexture(width, height, TextureInternalFormat::RGBA16F);
                ok = ok && c.merged && c.visibility && c.mergeVis;
                m_VramBytes += uint64_t(width) * height * 16 + uint64_t(c.grid) * c.grid * 2;
            }
            else
                c.merged = c.raw;
        }

        if (!sameTextures)
        {
            const Cascade& c0 = m_Cascade[0];
            m_Dist = MakeTexture(uint32_t(c0.grid * c0.grid * c0.tile), uint32_t(c0.grid * c0.tile), TextureInternalFormat::R16F);
            m_SH = MakeTexture(uint32_t(c0.grid * c0.grid), uint32_t(c0.grid * 9), TextureInternalFormat::RGBA16F);
            m_Neighbors = MakeTexture(uint32_t(c0.grid * c0.grid), uint32_t(c0.grid), TextureInternalFormat::RGBA16F);
            ok = ok && m_Dist && m_SH && m_Neighbors;
            m_VramBytes += uint64_t(c0.grid * c0.grid * c0.tile) * (c0.grid * c0.tile) * 2 + uint64_t(c0.grid) * c0.grid * c0.grid * 9 * 8;
        }

        if (!ok)
        {
            DEBUG_ERROR("RCManager : the textures could not be created.");
            m_SH.reset();
            m_Cascades = 0;
            m_VramBytes = 0;
            return false;
        }
        return true;
    }

    void RCManager::UploadLights()
    {
        std::vector<LightData> flat;
        for (const auto& light : m_Renderer->GetLightManager()->GetLights())
            if (light)
                flat.push_back(*light);

        m_LightCount = int(flat.size());
        if (flat.empty())
            return;

        const uint32_t size = uint32_t(flat.size() * sizeof(LightData));
        if (!m_LightBuffer || m_LightBuffer->GetSize() != size)
            m_LightBuffer = StorageBuffer::Create(size);
        m_LightBuffer->SetData(flat.data(), size);
    }

    RCReadParams RCManager::GetReadParams() const
    {
        RCReadParams params;
        if (!m_SH || !m_Dist || m_Cascades == 0)
            return params;

        params.shHandle = m_SH->GetBindlessHandle();
        params.distHandle = m_Dist->GetBindlessHandle();
        params.grid = m_Cascade[0].grid;
        params.tile = m_Cascade[0].tile;
        params.spacing = m_Cascade[0].spacing;
        params.base = m_Cascade[0].base;
        return params;
    }

    void RCManager::Execute()
    {
        m_Produced = false;

        if (!m_Ready || !m_Active || !m_Probes->IsSceneBuilt())
            return;

        const ProbeManager::SceneBuffers scene = m_Probes->GetSceneBuffers();
        if (!scene.bvh || !scene.positions || !scene.attribs || !scene.materials)
            return;

        const RenderSnapshot& snapshot = m_Renderer->GetSnapshot();
        if (!snapshot.camera.valid)
            return;

        const bool reset = m_Reset || !m_HaveBases;
        if (!EnsureResources())
            return;

        RendererAPI* api = m_Renderer->GetRendererAPI();
        GpuProfiler* profiler = api->GetGpuProfiler();

        UploadLights();
        m_Sky = nullptr;
        m_SkyIntensity = snapshot.environment.skyIntensity;
        if (const auto& sky = snapshot.environment.skybox)
            m_Sky = sky->GetPrefilter();

        // The windows follow the camera in whole cells of their own cascade
        for (int n = 0; n < m_Cascades; n++)
        {
            Cascade& c = m_Cascade[n];
            c.oldBase = c.base;
            c.base = FloorDiv(snapshot.camera.position, c.spacing) - glm::ivec3(c.grid / 2);
        }

        const Cascade& c0 = m_Cascade[0];

        scene.bvh->Bind(8);
        scene.positions->Bind(9);
        scene.attribs->Bind(10);
        scene.materials->Bind(11);
        if (m_LightBuffer && m_LightCount > 0)
            m_LightBuffer->Bind(12);

        {
            GpuScope scope(profiler, "RC Trace");

            m_TracePipeline->Bind();
            if (m_Sky)
                m_Sky->Bind(46);

            m_TraceShader->SetBool("uHasSky", m_Sky != nullptr);
            m_TraceShader->SetFloat("uSkyIntensity", m_SkyIntensity);
            m_TraceShader->SetInt("uCascadeCount", m_Cascades);
            m_TraceShader->SetInt("uLightCount", m_LightCount);
            m_TraceShader->SetBool("uReset", reset);
            m_TraceShader->SetInt("uFrame", int(m_Frame));
            m_TraceShader->SetFloat("uBlend", kRayBlend);
            m_TraceShader->SetBool("uUseBounce", m_HaveBounce && m_Settings.bounce > 0.0f);
            m_TraceShader->SetFloat("uBounceGain", m_Settings.bounce);
            m_TraceShader->SetInt("uGrid0", c0.grid);
            m_TraceShader->SetInt("uTile0", c0.tile);
            m_TraceShader->SetFloat("uSpacing0", c0.spacing);
            m_TraceShader->SetInt("uBase0X", c0.base.x);
            m_TraceShader->SetInt("uBase0Y", c0.base.y);
            m_TraceShader->SetInt("uBase0Z", c0.base.z);

            for (int n = 0; n < m_Cascades; n++)
            {
                const Cascade& c = m_Cascade[n];

                c.raw->BindImage(0, TextureAccess::ReadWrite, 0);
                m_Dist->BindImage(1, TextureAccess::ReadWrite, 0);
                m_SH->BindImage(2, TextureAccess::ReadOnly, 0);
                m_Dist->BindImage(3, TextureAccess::ReadOnly, 0);

                m_TraceShader->SetInt("uCascade", n);
                m_TraceShader->SetInt("uGrid", c.grid);
                m_TraceShader->SetInt("uTile", c.tile);
                m_TraceShader->SetFloat("uSpacing", c.spacing);
                m_TraceShader->SetInt("uBaseX", c.base.x);
                m_TraceShader->SetInt("uBaseY", c.base.y);
                m_TraceShader->SetInt("uBaseZ", c.base.z);
                m_TraceShader->SetInt("uOldBaseX", c.oldBase.x);
                m_TraceShader->SetInt("uOldBaseY", c.oldBase.y);
                m_TraceShader->SetInt("uOldBaseZ", c.oldBase.z);
                m_TraceShader->SetFloat("uTMin", c.tMin);
                m_TraceShader->SetFloat("uTMax", c.tMax);
                m_TraceShader->SetInt("uStride", c.stride);
                m_TraceShader->SetInt("uPhase", int(m_Frame % uint32_t(c.stride)));
                m_TraceShader->SetBool("uWriteDist", n == 0);

                const uint32_t rays = uint32_t(c.grid * c.grid * c.grid * c.tile * c.tile);
                m_Renderer->DispatchCompute(m_TracePipeline, (rays + 63) / 64, 1, 1, MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch);
            }
        }

        {
            GpuScope scope(profiler, "RC Visibility");

            m_VisibilityPipeline->Bind();
            m_VisibilityShader->SetBool("uReset", reset);
            m_VisibilityShader->SetInt("uFrame", int(m_Frame));

            for (int n = 0; n + 1 < m_Cascades; n++)
            {
                const Cascade& c = m_Cascade[n];
                const Cascade& parent = m_Cascade[n + 1];

                c.visibility->BindImage(0, TextureAccess::ReadWrite, 0);
                m_Neighbors->BindImage(1, TextureAccess::WriteOnly, 0);
                m_VisibilityShader->SetBool("uWriteNeighbors", n == 0);

                m_VisibilityShader->SetInt("uGrid", c.grid);
                m_VisibilityShader->SetFloat("uSpacing", c.spacing);
                m_VisibilityShader->SetInt("uBaseX", c.base.x);
                m_VisibilityShader->SetInt("uBaseY", c.base.y);
                m_VisibilityShader->SetInt("uBaseZ", c.base.z);
                m_VisibilityShader->SetInt("uOldBaseX", c.oldBase.x);
                m_VisibilityShader->SetInt("uOldBaseY", c.oldBase.y);
                m_VisibilityShader->SetInt("uOldBaseZ", c.oldBase.z);
                m_VisibilityShader->SetInt("uParentGrid", parent.grid);
                m_VisibilityShader->SetFloat("uParentSpacing", parent.spacing);
                m_VisibilityShader->SetInt("uParentBaseX", parent.base.x);
                m_VisibilityShader->SetInt("uParentBaseY", parent.base.y);
                m_VisibilityShader->SetInt("uParentBaseZ", parent.base.z);

                const uint32_t probes = uint32_t(c.grid * c.grid * c.grid);
                m_Renderer->DispatchCompute(m_VisibilityPipeline, (probes + 63) / 64, 1, 1, MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch);
            }

            if (m_Settings.mergeVisibility > 0)
            {
                m_MergeVisPipeline->Bind();
                m_MergeVisShader->SetBool("uReset", reset);
                m_MergeVisShader->SetInt("uFrame", int(m_Frame));
                m_MergeVisShader->SetInt("uPeriod", 32);

                for (int n = 0; n + 1 < m_Cascades; n++)
                {
                    const Cascade& c = m_Cascade[n];
                    const Cascade& parent = m_Cascade[n + 1];

                    c.mergeVis->BindImage(0, TextureAccess::WriteOnly, 0);
                    c.visibility->BindImage(1, TextureAccess::ReadOnly, 0);

                    m_MergeVisShader->SetInt("uGrid", c.grid);
                    m_MergeVisShader->SetInt("uTile", c.tile);
                    m_MergeVisShader->SetFloat("uSpacing", c.spacing);
                    m_MergeVisShader->SetFloat("uTMin", c.tMin);
                    m_MergeVisShader->SetFloat("uTMax", c.tMax);
                    m_MergeVisShader->SetInt("uBaseX", c.base.x);
                    m_MergeVisShader->SetInt("uBaseY", c.base.y);
                    m_MergeVisShader->SetInt("uBaseZ", c.base.z);
                    m_MergeVisShader->SetInt("uOldBaseX", c.oldBase.x);
                    m_MergeVisShader->SetInt("uOldBaseY", c.oldBase.y);
                    m_MergeVisShader->SetInt("uOldBaseZ", c.oldBase.z);
                    m_MergeVisShader->SetInt("uParentGrid", parent.grid);
                    m_MergeVisShader->SetInt("uParentTile", parent.tile);
                    m_MergeVisShader->SetFloat("uParentSpacing", parent.spacing);
                    m_MergeVisShader->SetInt("uParentBaseX", parent.base.x);
                    m_MergeVisShader->SetInt("uParentBaseY", parent.base.y);
                    m_MergeVisShader->SetInt("uParentBaseZ", parent.base.z);

                    const uint32_t items = uint32_t(c.grid * c.grid * c.grid) * uint32_t(c.tile * c.tile);
                    m_Renderer->DispatchCompute(m_MergeVisPipeline, (items + 63) / 64, 1, 1, MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch);
                }
            }
        }

        {
            GpuScope scope(profiler, "RC Merge");

            m_MergePipeline->Bind();

            for (int n = m_Cascades - 2; n >= 0; n--)
            {
                const Cascade& c = m_Cascade[n];
                const Cascade& parent = m_Cascade[n + 1];

                c.raw->BindImage(0, TextureAccess::ReadOnly, 0);
                c.visibility->BindImage(1, TextureAccess::ReadOnly, 0);
                parent.merged->BindImage(2, TextureAccess::ReadOnly, 0);
                c.merged->BindImage(3, TextureAccess::WriteOnly, 0);
                c.mergeVis->BindImage(4, TextureAccess::ReadOnly, 0);

                m_MergeShader->SetInt("uGrid", c.grid);
                m_MergeShader->SetInt("uTile", c.tile);
                m_MergeShader->SetFloat("uSpacing", c.spacing);
                m_MergeShader->SetInt("uVisibilityMode", m_Settings.mergeVisibility);
                m_MergeShader->SetInt("uBaseX", c.base.x);
                m_MergeShader->SetInt("uBaseY", c.base.y);
                m_MergeShader->SetInt("uBaseZ", c.base.z);
                m_MergeShader->SetInt("uParentGrid", parent.grid);
                m_MergeShader->SetInt("uParentTile", parent.tile);
                m_MergeShader->SetFloat("uParentSpacing", parent.spacing);
                m_MergeShader->SetInt("uParentBaseX", parent.base.x);
                m_MergeShader->SetInt("uParentBaseY", parent.base.y);
                m_MergeShader->SetInt("uParentBaseZ", parent.base.z);

                const uint32_t texels = uint32_t(c.grid * c.grid * c.grid * c.tile * c.tile);
                m_Renderer->DispatchCompute(m_MergePipeline, (texels + 63) / 64, 1, 1, MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch);
            }
        }

        {
            GpuScope scope(profiler, "RC SH");

            m_SHPipeline->Bind();
            c0.merged->BindImage(0, TextureAccess::ReadOnly, 0);
            m_Dist->BindImage(1, TextureAccess::ReadOnly, 0);
            m_SH->BindImage(2, TextureAccess::WriteOnly, 0);
            m_Neighbors->BindImage(3, TextureAccess::ReadOnly, 0);

            m_SHShader->SetInt("uGrid", c0.grid);
            m_SHShader->SetInt("uTile", c0.tile);

            const uint32_t probes = uint32_t(c0.grid * c0.grid * c0.grid);
            m_Renderer->DispatchCompute(m_SHPipeline, (probes + 63) / 64, 1, 1, MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch);
        }

        m_Reset = false;
        m_HaveBases = true;
        m_HaveBounce = true;
        m_Produced = true;
        m_Frame++;
    }

}
