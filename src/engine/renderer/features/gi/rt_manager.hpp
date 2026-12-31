#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <glm/glm.hpp>

#include <nlohmann/json.hpp>

#include "engine/core/math/large_world.hpp"
#include "engine/renderer/features/gi/gi_provider.hpp"

namespace Shard::Engine::Rendering {

    class ComputePipeline;
    class ComputeShader;
    class Cubemap;
    class Framebuffer;
    class IRenderContext;
    class ProbeManager;
    class RaytracingScene;
    class StorageBuffer;
    class Texture2D;
    class VelocityManager;
    struct RenderPass;

    enum class RTDebug
    {
        Off,
        Irradiance,     // the indirect light alone, without the surfaces' colour
        Noisy           // the same before the denoiser
    };

    // The "rt" model's settings (GIProvider::GetSettings / SetSettings, stored as settings.gi.settings of the world).
    struct RTSettings
    {
        int samples = 1;            // paths per pixel and per frame
        int bounces = 2;            // surfaces a path goes through
        float intensity = 1.0f;
        int history = 32;           // frames the temporal accumulation averages at most
        int filterPasses = 4;       // spatial passes, the step doubles on each ; 0 : none
        bool feedback = true;       // a path ends with the last frame's light of the surface it reached, where that was on screen
        bool cache = true;          // the light is also accumulated in cells of the world : what comes into view starts from there, not from one ray
        RTDebug debug = RTDebug::Off;

        static RTSettings FromJson(const nlohmann::json& json);
        nlohmann::json ToJson() const;
        static std::vector<GISettingDesc> Describe();

        // What runs under a quality preset's cap (RenderingSettings::giQuality : 0 off, 1 low ... 4 no cap) ; false : no ray traced GI at all
        bool Capped(uint32_t maxQuality, RTSettings& out) const;
    };

    const char* RTDebugName(RTDebug debug);

    // Hardware ray traced GI, per pixel (docs/design/realtime-gi.md). From every visible pixel of the G-buffer, paths are traced with ray queries in acceleration structures built
    // over the scene's triangles ; what comes back is averaged over the frames (reprojected with the velocity) then filtered across neighbours of the same surface. The deferred
    // lighting reads it as the pixel's indirect diffuse light. Vulkan, on a GPU with VK_KHR_ray_query. Runs while the "rt" model is active, between the G-buffer and the lighting.
    class RTManager
    {
        public:
            static constexpr const char* kPassName = "RTGIPass";
            static constexpr uint32_t kCacheCells = 1u << 18;      // of the accumulation in the world (CACHE_SLOTS in common/rt_cache.glsl)

            void Init(IRenderContext* renderer, std::shared_ptr<ProbeManager> probes, std::shared_ptr<VelocityManager> velocity);

            // The backend and the GPU trace rays from shaders
            bool IsSupported() const { return m_Ready; }
            // ... the active pipeline writes a G-buffer and the quality preset allows it : the model can light the picture
            bool IsUsable() const;

            // The "rt" provider turns it on and off.
            void SetActive(bool active);

            void SetSettings(const RTSettings& settings) { m_Requested = settings; }     // Update applies the preset's cap
            const RTSettings& GetSettings() const { return m_Settings; }

            void InvalidateHistory() { m_Reset = true; }

            void Update();
            void Execute();

            // The bindless handle of the result (rgb the indirect light, a how much of the sky is seen), 0 while there is none
            uint64_t GetResultHandle() const;

            float GetGpuMs() const;
            uint64_t GetVramBytes() const;

        private:

            void ReleaseResources();
            void StopRequestingScene();
            bool EnsureResources(const Framebuffer& gbuffer);
            void TrackMovingModels(const RenderSnapshot& snapshot);
            void UploadLights();
            std::shared_ptr<ComputePipeline> Pipeline(const std::shared_ptr<ComputeShader>& shader, const char* name);
            void Dispatch(const std::shared_ptr<ComputePipeline>& pipeline);
            void Filter(const std::shared_ptr<Texture2D>& source, const std::shared_ptr<Texture2D>& target, int step, const Framebuffer& gbuffer, const glm::mat4& invViewProjection);

            void UpdateGBufferDependency();

            IRenderContext* m_Renderer = nullptr;
            std::shared_ptr<ProbeManager> m_Probes;
            std::shared_ptr<VelocityManager> m_Velocity;
            std::shared_ptr<RaytracingScene> m_Scene;
            std::weak_ptr<RenderPass> m_GBufferPass;

            bool m_Ready = false;
            bool m_Active = false;
            bool m_Produced = false;
            bool m_Reset = true;
            bool m_Requesting = false;      // the scene is asked for
            RTSettings m_Requested, m_Settings;

            // [0] single sample, [1] multisampled G-buffer
            std::array<std::shared_ptr<ComputeShader>, 2> m_TraceShader, m_TemporalShader, m_FilterShader, m_CacheShader;
            std::array<std::shared_ptr<ComputePipeline>, 2> m_TracePipeline, m_TemporalPipeline, m_FilterPipeline, m_CachePipeline;
            int m_Variant = 0;

            uint32_t m_Width = 0, m_Height = 0;
            std::shared_ptr<Texture2D> m_Noisy, m_Output;
            std::array<std::shared_ptr<Texture2D>, 2> m_History, m_Moments, m_Surface;     // this frame's and the last one's
            std::array<std::shared_ptr<Texture2D>, 3> m_Work;                             // the accumulation, then two the filter goes back and forth between
            int m_Index = 0;
            bool m_HaveHistory = false;
            uint64_t m_CameraKey = 0;
            glm::vec3 m_CameraPosition = glm::vec3(0.0f);
            glm::mat4 m_ViewProjection = glm::mat4(1.0f);      // of the frame the history comes from
            Core::WorldPosition m_Origin;
            uint32_t m_Frame = 0;

            std::shared_ptr<StorageBuffer> m_CacheBuffer;
            Core::WorldPosition m_CacheAnchor;      // the cells are laid from here : the render origin moves, they do not
            uint32_t m_CacheFrame = 0;

            std::shared_ptr<StorageBuffer> m_LightBuffer;
            int m_LightCount = 0;
            std::shared_ptr<Cubemap> m_Sky;

            std::unordered_map<uint64_t, glm::mat4> m_LastMatrix;
            std::unordered_set<uint64_t> m_Dynamic, m_Excluded;
            int m_DynamicStable = 0;
    };

}
