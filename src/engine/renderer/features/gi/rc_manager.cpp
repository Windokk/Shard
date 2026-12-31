#include "rc_manager.hpp"

#include <algorithm>
#include <cmath>
#include <functional>

#include "engine/assets/project/quality.hpp"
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

        // The cells whose tests stand, for rc_visibility.comp and rc_mergevis.comp (there is no integer vector uniform setter)
        template<typename Cascade>
        void SetValidity(ComputeShader& shader, const Cascade& c)
        {
            shader.SetInt("uValidLoX", c.validLo.x);
            shader.SetInt("uValidLoY", c.validLo.y);
            shader.SetInt("uValidLoZ", c.validLo.z);
            shader.SetInt("uValidHiX", c.validHi.x);
            shader.SetInt("uValidHiY", c.validHi.y);
            shader.SetInt("uValidHiZ", c.validHi.z);
            shader.SetInt("uValidParentX", c.validParent.x);
            shader.SetInt("uValidParentY", c.validParent.y);
            shader.SetInt("uValidParentZ", c.validParent.z);
        }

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

        constexpr int kDynamicSettleFrames = 90;

        // The visibility tests (probe to probe, and the merge's against the walls) only change with the geometry. While it does, one work group in that many is traced again each frame ;
        // once it has settled, only the probes a camera move brings in are.
        constexpr int kVisibilityPeriod = 8, kMergeVisPeriod = 32;
        constexpr int kSettled = 1 << 24;             // a period that never comes round
        constexpr int kFreshGeometryFrames = 48;      // past a whole merge period after the last change
        // The probes a camera move brings in are tested over this many frames : they enter at the edge of the window, where the surfaces give them no weight yet
        constexpr int kEntrySlices = 8;

        // The far field : 64 rays per probe, one probe in eight traced each frame, at most 24 probes per axis
        constexpr int kFarTile = 8;
        constexpr int kFarStride = 8;
        constexpr int kFarMaxGrid = 24;
        constexpr float kFarRayLength = 10000.0f;
        // The budget's measures : this many are averaged, and this many are skipped after a change (the timers report a few frames late)
        constexpr int kBudgetSamples = 30;
        constexpr int kBudgetSkip = 8;
        constexpr int kBudgetWarmup = 64;            // after a reset : everything is traced at once, then the visibility for a while
        // A texel's history takes kRayBlend of a new ray for that many updates after a change, then less and less, down to kMinRayBlend
        constexpr uint32_t kSteadyUpdates = 16;
        constexpr float kMinRayBlend = 0.02f;
        // While models move, the histories are kept and this is the least they take of a new ray : what moves casts its light with little delay, without the noise of a reset
        constexpr float kMovingRayBlend = 0.05f;
        constexpr int kMovingFrames = 30;             // after the last change of the BVH : the moving models' own is rebuilt every few frames
        // Share of a frame's projection in the SH that the surfaces and the bounce read : what hides the changes that the rays' history does not cover (the merge's tests, the upper windows'
        // scrolls, the probes' validity). Larger for a while after the lighting changed.
        constexpr float kShBlend = 0.1f, kShBlendChanging = 0.3f;
        // How far past the window's centre cell the camera goes before the window follows, in cells
        constexpr float kWindowSlack = 0.25f;
        constexpr uint32_t kRecheckFrames = 2048;     // and once in a long while anyway : a texture streamed in late changes what an alpha test lets through

        // A hash of the models of the snapshot, to notice that the world's geometry changed (not that something moved).
        uint64_t SceneSignature(const RenderSnapshot& snapshot)
        {
            uint64_t hash = 1469598103934665603ull ^ snapshot.meshes.size();
            for (const MeshProxy& mesh : snapshot.meshes)
                hash = (hash ^ std::hash<uint64_t>{}(uint64_t(mesh.key))) * 1099511628211ull;
            return hash;
        }
    }

    glm::ivec3 RCManager::WindowBase(const glm::vec3& camera, float spacing, int grid, const glm::ivec3& previous, bool reset)
    {
        const glm::vec3 cell = camera / spacing;
        glm::ivec3 base = glm::ivec3(glm::floor(cell)) - glm::ivec3(grid / 2);
        for (int axis = 0; axis < 3 && !reset; axis++)
        {
            // Within the centre cell : [0, 1)
            const float offset = cell[axis] - float(previous[axis] + grid / 2);
            if (offset >= -kWindowSlack && offset <= 1.0f + kWindowSlack)
                base[axis] = previous[axis];
        }
        return base;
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

    int RCSettings::FarGrid() const
    {
        return farExtent > float(Grid()) * EffectiveSpacing() ? std::min(Grid(), kFarMaxGrid) : 0;
    }

    float RCSettings::FarSpacing() const
    {
        const int grid = FarGrid();
        return grid > 0 ? farExtent / float(grid) : 0.0f;
    }

    int RCSettings::Stride(int cascade, int level) const
    {
        // The cascades from the third on change slowly : traced in turns even without a budget
        const int stride = cascade >= 2 ? farInterval : 1;
        const bool halved = (cascade >= 2 && level >= 1) || (cascade == 1 && level >= 2) || (cascade == 0 && level >= 3);
        return halved ? stride * 2 : stride;
    }

    int RCSettings::FarStride(int level) const
    {
        return level >= 1 ? kFarStride * 2 : kFarStride;
    }

    double RCSettings::RaysPerFrame(int level) const
    {
        double rays = 0.0;
        for (int n = 0; n < EffectiveCascades(); n++)
        {
            const double grid = Grid() >> n, tile = EffectiveDirections() << n;
            rays += grid * grid * grid * tile * tile / Stride(n, level);
        }
        const double farGrid = FarGrid();
        return rays + farGrid * farGrid * farGrid * kFarTile * kFarTile / FarStride(level);
    }

    int RCSettings::NextThrottle(int level, float gpuMs) const
    {
        if (gpuBudget <= 0.0f)
            return 0;

        level = std::clamp(level, 0, kMaxThrottle);
        if (gpuMs <= 0.0f)
            return level;

        if (gpuMs > gpuBudget * 1.05f)
            return std::min(level + 1, kMaxThrottle);
        // The rays are most of the cost, not all of it : what they predict for the level below errs on the high side
        if (level > 0 && gpuMs * RaysPerFrame(level - 1) / RaysPerFrame(level) < gpuBudget * 0.9)
            return level - 1;
        return level;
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
            && EffectiveSpacing() == other.EffectiveSpacing() && EffectiveFirstInterval() == other.EffectiveFirstInterval() && farInterval == other.farInterval
            && FarGrid() == other.FarGrid() && FarSpacing() == other.FarSpacing();
    }

    bool RCSettings::Capped(uint32_t maxQuality, RCSettings& out) const
    {
        out = *this;
        if (maxQuality == 0)
            return false;

        out.quality = RCQuality(std::min(int(quality), int(std::min<uint32_t>(maxQuality, 4)) - 1));
        // A ray per pixel : not on a machine capped to the lowest quality
        out.reflections = reflections && maxQuality > 1;
        return true;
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
        settings.farExtent = number("farExtent", settings.farExtent, 0.0f, 256.0f);
        settings.gpuBudget = number("gpuBudget", settings.gpuBudget, 0.0f, 32.0f);
        if (auto it = json.find("reflections"); it != json.end() && it->is_boolean())
            settings.reflections = it->get<bool>();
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
            {"farExtent", farExtent},
            {"gpuBudget", gpuBudget},
            {"reflections", reflections},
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
        number("farExtent", "Far field size (m, 0 : none)", GISettingDesc::Type::Float, defaults.farExtent, 0.0, 256.0);

        number("gpuBudget", "GPU budget (ms, 0 : none)", GISettingDesc::Type::Float, defaults.gpuBudget, 0.0, 32.0);

        GISettingDesc reflections;
        reflections.key = "reflections";
        reflections.label = "Traced reflections (where SSR misses)";
        reflections.type = GISettingDesc::Type::Bool;
        reflections.defaultValue = defaults.reflections;
        reflections.max = 1.0;
        list.push_back(reflections);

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
        m_ReflectShader = load("rc_reflect.comp");

        m_TracePipeline = Pipeline(m_TraceShader, "RCTrace");
        m_VisibilityPipeline = Pipeline(m_VisibilityShader, "RCVisibility");
        m_MergeVisPipeline = Pipeline(m_MergeVisShader, "RCMergeVis");
        m_MergePipeline = Pipeline(m_MergeShader, "RCMerge");
        m_SHPipeline = Pipeline(m_SHShader, "RCSH");
        m_ReflectPipeline = Pipeline(m_ReflectShader, "RCReflect");

        m_Ready = m_Probes && m_TracePipeline && m_VisibilityPipeline && m_MergeVisPipeline && m_MergePipeline && m_SHPipeline && m_ReflectPipeline;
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
            ReleaseResources();
    }

    void RCManager::ReleaseResources()
    {
        if (m_Probes)
            m_Probes->SetSceneRequested(false);
        for (Cascade& cascade : m_Cascade)
            cascade = Cascade{};
        m_Dist.reset();
        m_Neighbors.reset();
        m_SH.reset();
        m_Far = Cascade{};
        m_FarNeighbors.reset();
        m_LightBuffer.reset();
        m_LastMatrix.clear();
        m_Dynamic.clear();
        m_Excluded.clear();
        m_DynamicStable = 0;
        m_Cascades = 0;
        m_VramBytes = 0;
        m_HaveBases = false;
        m_HaveBounce = false;
        m_Throttle = 0;
        m_TimingSum = 0.0f;
        m_TimingCount = m_TimingSkip = 0;
    }

    float RCManager::GetGpuMs() const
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

    void RCManager::SetSettings(const RCSettings& settings)
    {
        m_Requested = settings;      // Update applies the preset's cap
    }

    void RCManager::Update()
    {
        if (!m_Ready)
            return;

        const RenderSnapshot& snapshot = m_Renderer->GetSnapshot();

        // The preset may change while the engine runs
        RCSettings effective;
        const bool allowed = m_Requested.Capped(Projects::QualityMaxGI(), effective);
        if (!m_Settings.SameLayout(effective))
            m_Reset = true;
        // The wall tests of a mode that was off were never traced
        if (effective.mergeVisibility != m_Settings.mergeVisibility)
            m_FreshGeometry = kFreshGeometryFrames;
        m_Settings = effective;
        if (m_Active && !allowed && (m_SH || m_LightBuffer))
        {
            ReleaseResources();
            m_Reset = true;
        }

        const bool active = m_Active && allowed && snapshot.camera.valid;

        if (auto pass = m_Renderer->GetRenderPass(kPassName))
            pass->enabled = active;

        if (!active)
        {
            m_Produced = false;
            return;
        }

        TrackMovingModels(snapshot);
        UpdateThrottle();

        m_SceneSignature = SceneSignature(snapshot);
        for (uint64_t key : m_Excluded)
            m_SceneSignature += std::hash<uint64_t>{}(key) * 0x9E3779B97F4A7C15ull;    // a sum : the order of the set does not matter
        m_Probes->SetSceneRequested(true, m_SceneSignature, m_Excluded);
        m_Probes->UpdateDynamicScene(snapshot, m_Dynamic);
    }

    void RCManager::UpdateThrottle()
    {
        RendererAPI* api = m_Renderer->GetRendererAPI();
        GpuProfiler* profiler = api ? api->GetGpuProfiler() : nullptr;
        if (m_Settings.gpuBudget <= 0.0f || !profiler || !profiler->IsEnabled())
        {
            m_Throttle = 0;
            m_TimingSum = 0.0f;
            m_TimingCount = m_TimingSkip = 0;
            return;
        }

        if (m_Reset)
        {
            m_TimingSum = 0.0f;
            m_TimingCount = 0;
            m_TimingSkip = kBudgetWarmup;
            return;
        }

        const uint64_t sequence = profiler->LatestSequence();
        if (sequence == m_TimingSequence)
            return;
        m_TimingSequence = sequence;

        const float ms = GetGpuMs();
        if (ms <= 0.0f)
            return;
        if (m_TimingSkip > 0)
        {
            m_TimingSkip--;
            return;
        }

        m_TimingSum += ms;
        if (++m_TimingCount < kBudgetSamples)
            return;

        const float average = m_TimingSum / float(m_TimingCount);
        const int next = m_Settings.NextThrottle(m_Throttle, average);
        m_TimingSum = 0.0f;
        m_TimingCount = 0;
        if (next != m_Throttle)
        {
            DEBUG_INFO("RCManager : ", average, " ms for a budget of ", m_Settings.gpuBudget, " ms, level ", next, " of ", RCSettings::kMaxThrottle, ".");
            m_Throttle = next;
            m_TimingSkip = kBudgetSkip;
        }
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

        const int farGrid = m_Settings.FarGrid();

        if (m_SH && m_Cascades == cascades && m_Directions == tile0 && m_Grid == grid0 && m_Far.grid == farGrid && !m_Reset)
            return true;

        // A settings change that does not change the layout (the ray lengths, the spacing, the far interval) only needs the textures to be started again
        const bool sameTextures = m_SH && m_Cascades == cascades && m_Directions == tile0 && m_Grid == grid0 && m_Far.grid == farGrid;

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
            m_Far = Cascade{};
            m_FarNeighbors.reset();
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
            c.age = MakeTexture(uint32_t(c.grid * c.grid), uint32_t(c.grid), TextureInternalFormat::R16F);
            ok = ok && c.raw && c.age;
            m_VramBytes += uint64_t(width) * height * 8 + uint64_t(c.grid) * c.grid * c.grid * 2;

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

        m_Far.grid = farGrid;
        m_Far.tile = kFarTile;
        m_Far.spacing = m_Settings.FarSpacing();
        m_Far.tMin = 0.0f;
        m_Far.tMax = kFarRayLength;
        m_Far.stride = kFarStride;

        if (!sameTextures)
        {
            // The SH and distance atlases hold cascade 0, then the far field under it (never wider : it has no more probes per axis than cascade 0)
            const Cascade& c0 = m_Cascade[0];
            const uint32_t farTiles = uint32_t(farGrid * farGrid * kFarTile);
            const uint32_t distWidth = std::max(uint32_t(c0.grid * c0.grid * c0.tile), farTiles);
            const uint32_t distHeight = uint32_t(c0.grid * c0.tile + farGrid * kFarTile);
            const uint32_t shWidth = uint32_t(c0.grid * c0.grid);
            const uint32_t shHeight = uint32_t((c0.grid + farGrid) * 9);

            m_Dist = MakeTexture(distWidth, distHeight, TextureInternalFormat::R16F);
            m_SH = MakeTexture(shWidth, shHeight, TextureInternalFormat::RGBA16F);
            m_Neighbors = MakeTexture(uint32_t(c0.grid * c0.grid), uint32_t(c0.grid), TextureInternalFormat::RGBA16F);
            ok = ok && m_Dist && m_SH && m_Neighbors;
            m_VramBytes += uint64_t(distWidth) * distHeight * 2 + uint64_t(shWidth) * shHeight * 8 + uint64_t(c0.grid) * c0.grid * c0.grid * 8;

            if (farGrid > 0)
            {
                m_Far.raw = MakeTexture(farTiles, uint32_t(farGrid * kFarTile), TextureInternalFormat::RGBA16F);
                m_Far.merged = m_Far.raw;
                m_Far.age = MakeTexture(uint32_t(farGrid * farGrid), uint32_t(farGrid), TextureInternalFormat::R16F);
                m_Far.visibility = MakeTexture(uint32_t(farGrid * farGrid), uint32_t(farGrid), TextureInternalFormat::R16F);
                m_FarNeighbors = MakeTexture(uint32_t(farGrid * farGrid), uint32_t(farGrid), TextureInternalFormat::RGBA16F);
                ok = ok && m_Far.raw && m_Far.age && m_Far.visibility && m_FarNeighbors;
                m_VramBytes += uint64_t(farTiles) * uint32_t(farGrid * kFarTile) * 8 + uint64_t(farGrid) * farGrid * farGrid * 10;
            }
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
        m_LightHash = 1469598103934665603ull ^ flat.size();
        const uint8_t* bytes = reinterpret_cast<const uint8_t*>(flat.data());
        for (size_t i = 0; i < flat.size() * sizeof(LightData); i++)
            m_LightHash = (m_LightHash ^ bytes[i]) * 1099511628211ull;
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
        params.farGrid = m_Far.grid;
        params.farSpacing = m_Far.spacing;
        params.farBase = m_Far.base;
        return params;
    }

    void RCManager::BindHitInputs(ComputeShader& shader)
    {
        const ProbeManager::SceneBuffers scene = m_Probes->GetSceneBuffers();
        scene.bvh->Bind(8);
        scene.positions->Bind(9);
        scene.attribs->Bind(10);
        scene.materials->Bind(11);
        if (m_LightBuffer && m_LightCount > 0)
            m_LightBuffer->Bind(12);
        if (m_Sky)
            m_Sky->Bind(46);

        const Cascade& c0 = m_Cascade[0];
        shader.SetBool("uHasSky", m_Sky != nullptr);
        shader.SetFloat("uSkyIntensity", m_SkyIntensity);
        shader.SetInt("uLightCount", m_LightCount);
        shader.SetBool("uUseBounce", m_HaveBounce && m_Settings.bounce > 0.0f);
        shader.SetFloat("uBounceGain", m_Settings.bounce);
        shader.SetInt("uGrid0", c0.grid);
        shader.SetInt("uTile0", c0.tile);
        shader.SetFloat("uSpacing0", c0.spacing);
        shader.SetInt("uBase0X", c0.base.x);
        shader.SetInt("uBase0Y", c0.base.y);
        shader.SetInt("uBase0Z", c0.base.z);
        shader.SetInt("uShRow0", 0);
        shader.SetInt("uDistRow0", 0);
        shader.SetInt("uFarGrid", m_Far.grid);
        shader.SetFloat("uFarSpacing", m_Far.spacing);
        shader.SetInt("uFarBaseX", m_Far.base.x);
        shader.SetInt("uFarBaseY", m_Far.base.y);
        shader.SetInt("uFarBaseZ", m_Far.base.z);
        shader.SetInt("uFarShRow", c0.grid * 9);
        shader.SetInt("uFarDistRow", c0.grid * c0.tile);
    }

    bool RCManager::TraceReflections(const RCReflectTargets& targets)
    {
        // m_HaveBounce : the probes hold a result, from this frame or the last one (the reflections may run before or after the cascades)
        if (!m_Ready || !m_Active || !m_Settings.reflections || !m_HaveBounce || !m_SH || !m_Probes->IsSceneBuilt())
            return false;

        const ProbeManager::SceneBuffers scene = m_Probes->GetSceneBuffers();
        if (!scene.bvh || !scene.positions || !scene.attribs || !scene.materials || !targets.trace || !targets.traced || !targets.surface)
            return false;

        RendererAPI* api = m_Renderer->GetRendererAPI();
        GpuScope scope(api->GetGpuProfiler(), "RC Reflections");

        m_ReflectPipeline->Bind();
        BindHitInputs(*m_ReflectShader);

        api->BindTextureUnit(50, targets.hiz);
        api->BindTextureUnit(51, targets.normal);
        api->BindTextureUnit(53, targets.surface->GetHandle());
        targets.trace->BindImage(0, TextureAccess::ReadWrite, 0);
        targets.traced->BindImage(1, TextureAccess::WriteOnly, 0);
        m_SH->BindImage(2, TextureAccess::ReadOnly, 0);
        m_Dist->BindImage(3, TextureAccess::ReadOnly, 0);

        m_ReflectShader->SetMat4("uInvProjection", targets.invProjection);
        m_ReflectShader->SetMat4("uInvView", targets.invView);
        m_ReflectShader->SetInt("uFullSizeX", int(targets.width));
        m_ReflectShader->SetInt("uFullSizeY", int(targets.height));
        m_ReflectShader->SetInt("uTraceSizeX", int(targets.traceWidth));
        m_ReflectShader->SetInt("uTraceSizeY", int(targets.traceHeight));
        m_ReflectShader->SetInt("uDivisor", targets.divisor);
        m_ReflectShader->SetInt("uFrame", int(targets.frame));
        m_ReflectShader->SetFloat("uMaxRoughness", targets.maxRoughness);

        m_Renderer->DispatchCompute(m_ReflectPipeline, (targets.traceWidth + 7) / 8, (targets.traceHeight + 7) / 8, 1, MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch);
        return true;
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

        if (!reset && scene.revision != m_SceneRevision)
            m_Moving = kMovingFrames;
        else if (m_Moving > 0)
            m_Moving--;

        if (reset || scene.revision != m_SceneRevision || m_Frame % kRecheckFrames == 0)
        {
            m_SceneRevision = scene.revision;
            m_FreshGeometry = kFreshGeometryFrames;
        }
        const bool settled = m_FreshGeometry == 0;
        if (!settled)
            m_FreshGeometry--;

        // How often each level of probes is traced, under the budget
        for (int n = 0; n < m_Cascades; n++)
            m_Cascade[n].stride = m_Settings.Stride(n, m_Throttle);
        m_Far.stride = m_Settings.FarStride(m_Throttle);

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
            c.base = WindowBase(snapshot.camera.position, c.spacing, c.grid, c.base, reset);
        }
        if (m_Far.grid > 0)
        {
            m_Far.oldBase = m_Far.base;
            m_Far.base = WindowBase(snapshot.camera.position, m_Far.spacing, m_Far.grid, m_Far.base, reset);
        }

        // How long the light has been the same : with the age of each probe, what the histories' blend goes by (rc_trace.comp). A model that moves does not count (m_Moving) : it would restart
        // every history, everywhere, for as long as it moves. Only the set of models does.
        uint64_t lighting = m_LightHash;
        for (uint64_t part : {scene.contentRevision,uint64_t(std::hash<const void*>{}(m_Sky.get())), uint64_t(std::hash<float>{}(m_SkyIntensity)), uint64_t(std::hash<float>{}(m_Settings.bounce))})
            lighting = (lighting ^ part) * 1099511628211ull;
        m_Still = reset || lighting != m_LightingHash ? 0 : m_Still + 1;
        m_LightingHash = lighting;

        const Cascade& c0 = m_Cascade[0];

        {
            GpuScope scope(profiler, "RC Trace");

            m_TracePipeline->Bind();
            BindHitInputs(*m_TraceShader);

            m_TraceShader->SetInt("uCascadeCount", m_Cascades);
            m_TraceShader->SetBool("uReset", reset);
            m_TraceShader->SetInt("uFrame", int(m_Frame));
            m_TraceShader->SetInt("uDistRow", 0);
            m_TraceShader->SetFloat("uSteady", float(kSteadyUpdates));
            m_TraceShader->SetFloat("uMaxBlend", kRayBlend);
            m_TraceShader->SetFloat("uMinBlend", m_Moving > 0 ? kMovingRayBlend : kMinRayBlend);

            for (int n = 0; n < m_Cascades; n++)
            {
                const Cascade& c = m_Cascade[n];

                c.raw->BindImage(0, TextureAccess::ReadWrite, 0);
                m_Dist->BindImage(1, TextureAccess::ReadWrite, 0);
                m_SH->BindImage(2, TextureAccess::ReadOnly, 0);
                m_Dist->BindImage(3, TextureAccess::ReadOnly, 0);

                c.age->BindImage(4, TextureAccess::ReadWrite, 0);
                m_TraceShader->SetInt("uStill", int(std::min(m_Still / uint32_t(c.stride), 1u << 20)));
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

            // The far field : a last cascade of its own (its misses see the sky), lit by itself where its rays hit
            if (m_Far.grid > 0)
            {
                const int farShRow = c0.grid * 9, farDistRow = c0.grid * c0.tile;
                m_Far.raw->BindImage(0, TextureAccess::ReadWrite, 0);
                m_Dist->BindImage(1, TextureAccess::ReadWrite, 0);
                m_SH->BindImage(2, TextureAccess::ReadOnly, 0);
                m_Dist->BindImage(3, TextureAccess::ReadOnly, 0);

                m_Far.age->BindImage(4, TextureAccess::ReadWrite, 0);
                m_TraceShader->SetInt("uStill", int(std::min(m_Still / uint32_t(m_Far.stride), 1u << 20)));
                m_TraceShader->SetInt("uCascade", m_Cascades);
                m_TraceShader->SetInt("uCascadeCount", m_Cascades + 1);
                m_TraceShader->SetInt("uGrid", m_Far.grid);
                m_TraceShader->SetInt("uTile", m_Far.tile);
                m_TraceShader->SetFloat("uSpacing", m_Far.spacing);
                m_TraceShader->SetInt("uBaseX", m_Far.base.x);
                m_TraceShader->SetInt("uBaseY", m_Far.base.y);
                m_TraceShader->SetInt("uBaseZ", m_Far.base.z);
                m_TraceShader->SetInt("uOldBaseX", m_Far.oldBase.x);
                m_TraceShader->SetInt("uOldBaseY", m_Far.oldBase.y);
                m_TraceShader->SetInt("uOldBaseZ", m_Far.oldBase.z);
                m_TraceShader->SetFloat("uTMin", m_Far.tMin);
                m_TraceShader->SetFloat("uTMax", m_Far.tMax);
                m_TraceShader->SetInt("uStride", m_Far.stride);
                m_TraceShader->SetInt("uPhase", int(m_Frame % uint32_t(m_Far.stride)));
                m_TraceShader->SetBool("uWriteDist", true);
                m_TraceShader->SetInt("uDistRow", farDistRow);
                m_TraceShader->SetInt("uGrid0", m_Far.grid);
                m_TraceShader->SetInt("uTile0", m_Far.tile);
                m_TraceShader->SetFloat("uSpacing0", m_Far.spacing);
                m_TraceShader->SetInt("uBase0X", m_Far.base.x);
                m_TraceShader->SetInt("uBase0Y", m_Far.base.y);
                m_TraceShader->SetInt("uBase0Z", m_Far.base.z);
                m_TraceShader->SetInt("uShRow0", farShRow);
                m_TraceShader->SetInt("uDistRow0", farDistRow);
                m_TraceShader->SetInt("uFarGrid", 0);

                const uint32_t rays = uint32_t(m_Far.grid * m_Far.grid * m_Far.grid * m_Far.tile * m_Far.tile);
                m_Renderer->DispatchCompute(m_TracePipeline, (rays + 63) / 64, 1, 1, MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch);
            }
        }

        // Which tests are still to make : the cells a window brought in, and the ones whose upper probes the upper window's move changed
        if (reset)
            m_Slice = 0;
        bool pending = false;
        for (int n = 0; n < m_Cascades + (m_Far.grid > 0 ? 1 : 0); n++)
        {
            Cascade& c = n < m_Cascades ? m_Cascade[n] : m_Far;
            const glm::ivec3 lo = c.base, hi = c.base + glm::ivec3(c.grid);
            const glm::ivec3 parent = n + 1 < m_Cascades ? m_Cascade[n + 1].base : glm::ivec3(0);
            if (reset)
            {
                c.validLo = lo;
                c.validHi = hi;
                c.validParent = parent;
            }
            // A slot that left the window is taken by another cell
            c.validLo = glm::max(c.validLo, lo);
            c.validHi = glm::min(c.validHi, hi);
            if (m_Slice == 0)
            {
                c.cycleLo = lo;
                c.cycleHi = hi;
                c.cycleParent = parent;
            }
            else
            {
                c.cycleLo = glm::max(c.cycleLo, lo);
                c.cycleHi = glm::min(c.cycleHi, hi);
            }
            pending = pending || c.validLo != lo || c.validHi != hi || c.validParent != parent;
        }

        // Nothing to look at again : the passes would only find that out one thread at a time
        const bool traceVisibility = reset || !settled || pending || m_Slice != 0;
        if (traceVisibility)
        {
            GpuScope scope(profiler, "RC Visibility");

            m_VisibilityPipeline->Bind();
            m_VisibilityShader->SetBool("uReset", reset);
            m_VisibilityShader->SetInt("uFrame", int(m_Frame));
            m_VisibilityShader->SetInt("uPeriod", settled ? kSettled : kVisibilityPeriod);
            m_VisibilityShader->SetInt("uSlice", m_Slice);
            m_VisibilityShader->SetInt("uSlices", kEntrySlices);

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
                SetValidity(*m_VisibilityShader, c);
                m_VisibilityShader->SetInt("uParentGrid", parent.grid);
                m_VisibilityShader->SetFloat("uParentSpacing", parent.spacing);
                m_VisibilityShader->SetInt("uParentBaseX", parent.base.x);
                m_VisibilityShader->SetInt("uParentBaseY", parent.base.y);
                m_VisibilityShader->SetInt("uParentBaseZ", parent.base.z);

                const uint32_t probes = uint32_t(c.grid * c.grid * c.grid);
                m_Renderer->DispatchCompute(m_VisibilityPipeline, (probes + 63) / 64, 1, 1, MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch);
            }

            // The far field : only which of its neighbours each probe sees
            if (m_Far.grid > 0)
            {
                m_Far.visibility->BindImage(0, TextureAccess::ReadWrite, 0);
                m_FarNeighbors->BindImage(1, TextureAccess::WriteOnly, 0);
                m_VisibilityShader->SetBool("uWriteNeighbors", true);
                m_VisibilityShader->SetInt("uGrid", m_Far.grid);
                m_VisibilityShader->SetFloat("uSpacing", m_Far.spacing);
                m_VisibilityShader->SetInt("uBaseX", m_Far.base.x);
                m_VisibilityShader->SetInt("uBaseY", m_Far.base.y);
                m_VisibilityShader->SetInt("uBaseZ", m_Far.base.z);
                SetValidity(*m_VisibilityShader, m_Far);
                m_VisibilityShader->SetInt("uParentGrid", 0);
                m_VisibilityShader->SetFloat("uParentSpacing", m_Far.spacing);

                const uint32_t probes = uint32_t(m_Far.grid * m_Far.grid * m_Far.grid);
                m_Renderer->DispatchCompute(m_VisibilityPipeline, (probes + 63) / 64, 1, 1, MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch);
            }

            if (m_Settings.mergeVisibility > 0)
            {
                m_MergeVisPipeline->Bind();
                m_MergeVisShader->SetBool("uReset", reset);
                m_MergeVisShader->SetInt("uFrame", int(m_Frame));
                m_MergeVisShader->SetInt("uPeriod", settled ? kSettled : kMergeVisPeriod);
                m_MergeVisShader->SetInt("uSlice", m_Slice);
                m_MergeVisShader->SetInt("uSlices", kEntrySlices);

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
                    SetValidity(*m_MergeVisShader, c);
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

        // A reset traced everything at once ; otherwise a round of slices makes the tested cells valid
        if (traceVisibility && !reset && ++m_Slice == kEntrySlices)
        {
            m_Slice = 0;
            const auto commit = [](Cascade& c)
            {
                c.validLo = c.cycleLo;
                c.validHi = c.cycleHi;
                c.validParent = c.cycleParent;
            };
            for (Cascade& c : m_Cascade)
                commit(c);
            commit(m_Far);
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
            m_SH->BindImage(2, TextureAccess::ReadWrite, 0);
            m_Neighbors->BindImage(3, TextureAccess::ReadOnly, 0);
            c0.age->BindImage(4, TextureAccess::ReadOnly, 0);

            m_SHShader->SetFloat("uBlend", m_Still < kSteadyUpdates ? kShBlendChanging : kShBlend);
            m_SHShader->SetInt("uGrid", c0.grid);
            m_SHShader->SetInt("uTile", c0.tile);
            m_SHShader->SetInt("uShRow", 0);
            m_SHShader->SetInt("uDistRow", 0);

            const uint32_t probes = uint32_t(c0.grid * c0.grid * c0.grid);
            m_Renderer->DispatchCompute(m_SHPipeline, (probes + 63) / 64, 1, 1, MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch);

            if (m_Far.grid > 0)
            {
                m_Far.merged->BindImage(0, TextureAccess::ReadOnly, 0);
                m_Dist->BindImage(1, TextureAccess::ReadOnly, 0);
                m_SH->BindImage(2, TextureAccess::ReadWrite, 0);
                m_FarNeighbors->BindImage(3, TextureAccess::ReadOnly, 0);
                m_Far.age->BindImage(4, TextureAccess::ReadOnly, 0);
                m_SHShader->SetInt("uGrid", m_Far.grid);
                m_SHShader->SetInt("uTile", m_Far.tile);
                m_SHShader->SetInt("uShRow", c0.grid * 9);
                m_SHShader->SetInt("uDistRow", c0.grid * c0.tile);

                const uint32_t farProbes = uint32_t(m_Far.grid * m_Far.grid * m_Far.grid);
                m_Renderer->DispatchCompute(m_SHPipeline, (farProbes + 63) / 64, 1, 1, MemoryBarrierBit::ImageAccess | MemoryBarrierBit::TextureFetch);
            }
        }

        m_Reset = false;
        m_HaveBases = true;
        m_HaveBounce = true;
        m_Produced = true;
        m_Frame++;
    }

}
