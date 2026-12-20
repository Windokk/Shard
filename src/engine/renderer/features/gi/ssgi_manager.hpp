#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

namespace Shard::Engine::Rendering {

    class IRenderContext;
    class Texture2D;
    class ComputeShader;
    class ComputePipeline;
    class ScreenSpaceService;
    struct RenderPass;
    struct GISettingDesc;

    enum class SSGIQuality { Low, Medium, High, Ultra };

    // What lights the part of the hemisphere the screen knows nothing about : the world's own GI (lightmaps and probe volumes, the sky where the scene has none), or the sky alone.
    enum class SSGIFallback { World, Sky };

    // The "ssgi" model's settings (GIProvider::GetSettings / SetSettings, stored as settings.gi.settings of the world).
    struct SSGISettings
    {
        SSGIQuality quality = SSGIQuality::High;
        SSGIFallback fallback = SSGIFallback::World;
        float intensity = 1.0f;          // scales the light the screen gives to a surface
        float maxDistance = 20.0f;       // metres : a ray that finds nothing before is a miss, the sky lights it
        float thickness = 0.5f;          // metres : the depth of a surface, for the march to go behind it or not

        // What the quality means : the trace resolution (1 / divisor of the screen), the march steps, the a-trous passes, the colour pyramid level read.
        int Divisor() const;
        int MaxSteps() const;
        int FilterPasses() const;
        float ColorLod() const;

        static SSGISettings FromJson(const nlohmann::json& json);
        nlohmann::json ToJson() const;
        static std::vector<GISettingDesc> Describe();
    };

    const char* SSGIQualityName(SSGIQuality quality);
    const char* SSGIFallbackName(SSGIFallback fallback);

    // Screen-space GI (docs/design/realtime-gi-roadmap.md, phase 2). Before the forward pass, from this frame's prepass depth and normals and the previous frame's colour :
    // one cosine ray per texel (a fraction of the screen's pixels) marched in the Hi-Z, temporal accumulation, a-trous filter, bilateral upsample to a full-resolution texture of
    // (light, share of rays that found some) that the surface shader reads through GI_Evaluate. Only runs while the "ssgi" model is active.
    class SSGIManager
    {
        public:
            static constexpr const char* kPassName = "SSGIPass";

            void Init(IRenderContext* renderer, ScreenSpaceService* screenSpace);

            bool IsReady() const { return m_Ready; }

            // The "ssgi" provider turns it on and off.
            void SetActive(bool active);

            void SetSettings(const SSGISettings& settings);
            const SSGISettings& GetSettings() const { return m_Settings; }

            void InvalidateHistory() { m_HistoryValid = false; }

            // Once per frame, with the camera : enables the pass, remembers the camera of the frame before.
            void Update();

            void Execute(uint32_t sceneColor);

            // A result of this frame exists : the surface shader may read it.
            bool HasResult() const { return m_Produced && m_ResultHandle != 0; }
            uint64_t GetResultHandle() const { return m_ResultHandle; }
            uint64_t GetSkyHandle() const { return m_SkyHandle; }

            uint64_t GetVramBytes() const { return m_VramBytes; }

        private:
            bool EnsureResources(uint32_t width, uint32_t height, int divisor);
            void Dispatch(const std::shared_ptr<ComputePipeline>& pipeline, uint32_t width, uint32_t height);

            IRenderContext* m_Renderer = nullptr;
            ScreenSpaceService* m_ScreenSpace = nullptr;
            bool m_Ready = false;
            bool m_Active = false;
            bool m_Produced = false;

            SSGISettings m_Settings;

            std::shared_ptr<ComputeShader> m_TraceShader, m_TemporalShader, m_AtrousShader, m_UpsampleShader;
            std::shared_ptr<ComputePipeline> m_TracePipeline, m_TemporalPipeline, m_AtrousPipeline, m_UpsamplePipeline;

            uint32_t m_Width = 0, m_Height = 0;
            uint32_t m_TraceWidth = 0, m_TraceHeight = 0;
            int m_Divisor = 0;

            std::shared_ptr<Texture2D> m_Trace;
            std::shared_ptr<Texture2D> m_History[2];
            std::shared_ptr<Texture2D> m_HistoryDepth[2];
            std::shared_ptr<Texture2D> m_Filter[2];
            std::shared_ptr<Texture2D> m_Result;
            // The share of the rays that ended in the sky the screen shows, beside each of the textures above
            std::shared_ptr<Texture2D> m_TraceSky;
            std::shared_ptr<Texture2D> m_HistorySky[2];
            std::shared_ptr<Texture2D> m_FilterSky[2];
            std::shared_ptr<Texture2D> m_ResultSky;
            uint64_t m_SkyHandle = 0;
            uint64_t m_ResultHandle = 0;
            uint64_t m_VramBytes = 0;

            int m_HistoryIndex = 0;
            bool m_HistoryValid = false;
            uint32_t m_Frame = 0;

            glm::mat4 m_ViewProj = glm::mat4(1.0f);
            glm::mat4 m_PrevViewProj = glm::mat4(1.0f);
            bool m_HaveCamera = false;
    };

}
