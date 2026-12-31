#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include <nlohmann/json.hpp>

#include "engine/renderer/features/gi/gi_baker.hpp"
#include "engine/renderer/rhi/render_snapshot.hpp"

// Switchable global illumination (docs/design/realtime-gi.md). One model = one GIProvider behind this interface ; the surface shader only sees the result.
namespace Shard::Engine::Rendering {

    class Renderer;
    class StorageBuffer;
    class Shader;

    // Same value as kMaxProbeVolumes, and MAX_PROBE_VOLUMES in lit.frag.
    constexpr int kGIMaxVolumes = 2;

    // What the active backend and pipeline can do : Supports() tells the editor which models to grey out.
    struct GIRendererCaps
    {
        bool bindlessTextures = false;
        bool compute = false;
        bool raytracing = false;     // persistent BVH available
        bool rayQuery = false;       // hardware ray tracing from shaders (RendererAPI::SupportsRayQuery)
        bool deferred = false;       // the active pipeline writes a G-buffer
        bool headless = false;       // null RHI : no model runs
    };

    // What a model needs from the frame, so the renderer can schedule the shared services (depth/normals, velocity, colour history, G-buffer, BVH).
    struct GICapabilities
    {
        bool needsDepthNormals = false;
        bool needsGBuffer = false;
        bool needsVelocity = false;
        bool needsColorHistory = false;
        bool needsRaytraceScene = false;

        bool usesBakedData = false;
        bool providesOcclusion = false;     // SSAO is skipped when the model already accounts for it
        bool providesSpecular = false;
    };

    // Identifies the view a frame pass is built for : histories are indexed by `viewId`.
    struct GIViewContext
    {
        uint32_t viewId = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        bool deferred = false;
        uint32_t msaaSamples = 1;
        bool studio = false;          // a studio view (thumbnails, material preview) : no world GI
    };

    // One probe volume as the shader reads it (the ddgi_* uniforms).
    struct GIVolumeParams
    {
        // A volume of the scene. A slot after the last one is `padding` : the shader never reads it as a volume, but its unit must hold valid handles and a state buffer.
        bool full = false;
        bool padding = false;

        uint64_t irradianceHandle = 0;      // bindless
        uint64_t distanceHandle = 0;
        std::shared_ptr<StorageBuffer> probeState;     // bound at SSBO 14 + slot

        glm::vec3 origin = glm::vec3(0.0f);
        glm::vec3 spacing = glm::vec3(1.0f);
        glm::vec3 probeCounts = glm::vec3(0.0f);
        int tileSize = 0;
        int atlasProbesPerRow = 0;
        int atlasSize = 0;
    };

    // What GI_Evaluate (shaders/common/gi.glsl) reads, filled by GIProvider::Bind and written to the shader by ApplyGIParams. Handles are bindless : lit.frag has no sampler unit left.
    struct GIParams
    {
        bool valid = false;

        bool probes = false;                // ddgi_enabled : the probe volumes may be read
        bool disableLightmap = false;       // gi_disableLightmap : the lightmaps are ignored

        int volumeCount = 0;                // volumes[0 .. volumeCount) are full, the next ones padding
        std::array<GIVolumeParams, kGIMaxVolumes> volumes;

        // Radiance cascades : cascade 0 as SH probes (bindless), see shaders/common/rc_common.glsl
        bool rc = false;                    // rc_enabled
        uint64_t rcSHHandle = 0;
        uint64_t rcDistHandle = 0;
        int rcGrid = 0;
        int rcTile = 0;
        float rcSpacing = 0.0f;
        glm::ivec3 rcBase = glm::ivec3(0);
        float rcIntensity = 1.0f;
        int rcDebug = 0;                    // RCDebug
        int rcFarGrid = 0;                  // the far field, 0 : none
        float rcFarSpacing = 0.0f;
        glm::ivec3 rcFarBase = glm::ivec3(0);

        // Hardware ray traced GI : the indirect light of each pixel (bindless), read by the deferred lighting only, see compute/rt/
        bool rt = false;                    // rt_enabled
        uint64_t rtHandle = 0;
        float rtIntensity = 1.0f;
        int rtDebug = 0;                    // 1 : the indirect light alone
    };

    // Sets the GI uniforms of `shader` and binds the probe state buffers. Same effect as the ddgi_* block scene_binding.cpp had.
    void ApplyGIParams(Shader& shader, const GIParams& params);

    // Per-view passes are added through the render graph ; the models schedule their passes themselves for now (RCManager).
    class GIPassBuilder
    {
        public:
            virtual ~GIPassBuilder() = default;
    };

    // One editable setting of a model : the editor generates its UI from the list.
    struct GISettingDesc
    {
        enum class Type { Bool, Int, Float, Enum };

        std::string key;
        std::string label;
        Type type = Type::Float;
        nlohmann::json defaultValue;
        double min = 0.0;
        double max = 0.0;
        std::vector<std::string> options;     // Type::Enum
    };

    struct GIStats
    {
        float gpuMs = 0.0f;
        uint64_t vramBytes = 0;
        std::string note;               // one line the editor shows under the figures (a cap, a fallback), usually empty
    };

    // Which data the surface shaders may read under a model : the lightmaps of the static models, the probe volumes. (Driven on the CPU : the shader keeps one code path.)
    struct GIUsage
    {
        bool lightmaps = true;
        bool probes = true;
    };

    // The model in use, as the render thread last published it (Renderer::GetGIStatus). The other threads read this copy, never the GIProvider : a switch destroys it.
    struct GIStatus
    {
        std::string requested;      // what the world asks for, "auto" included
        std::string id;             // the model in use, empty before the first frame
        std::string displayName;
        GIStats stats;
        GIUsage usage;
    };

    class GIProvider
    {
        public:

            virtual ~GIProvider() = default;

            // "off", "baked", "ddgi", "rc"
            virtual const char* GetId() const = 0;

            virtual const char* GetDisplayName() const { return GetId(); }

            virtual GICapabilities GetCapabilities() const { return {}; }

            virtual GIUsage GetUsage() const { return {}; }

            virtual bool Supports(const GIRendererCaps& caps) const { return !caps.headless; }

            // Allocates the model's GPU state / Frees VRAM and histories.
            virtual void Activate(Renderer& renderer) { (void)renderer; }
            virtual void Deactivate(Renderer& renderer) { (void)renderer; }

            // CPU state, view independent. The split of the current ProbeManager / LightmapManager calls in renderer.cpp is kept.
            virtual void Sync(const RenderSnapshot& snapshot) { (void)snapshot; }
            virtual void Update(Renderer& renderer) { (void)renderer; }

            virtual void BuildPasses(const GIViewContext& view, GIPassBuilder& builder) { (void)view; (void)builder; }

            // Fills what GI_Evaluate reads for this view.
            // The default fills what every model has : whether the lightmaps are read.
            virtual void Bind(const GIViewContext& view, GIParams& params)
            {
                (void)view;
                params = GIParams{};
                params.valid = true;
                params.disableLightmap = !GetUsage().lightmaps;
            }

            virtual void InvalidateHistory() {}

            virtual IGIBaker* GetBaker() { return nullptr; }

            // Preprocessor define of the shader permutation : "SHARD_GI_MODEL_DDGI"...
            virtual const char* GetShaderDefine() const = 0;

            virtual nlohmann::json GetSettings() const { return nlohmann::json::object(); }
            virtual void SetSettings(const nlohmann::json& settings) { (void)settings; }
            virtual std::vector<GISettingDesc> DescribeSettings() const { return {}; }

            virtual GIStats GetStats() const { return {}; }
    };

}
