#pragma once

#include <cstdint>
#include <memory>

#include <glm/glm.hpp>

namespace Shard::Engine::Rendering {

    class IRenderContext;
    class Material;
    class Shader;
    class Texture2D;
    class ComputeShader;
    class ComputePipeline;
    class ScreenSpaceService;
    class RCManager;
    struct RenderPass;

    // Screen-space reflections: Hi-Z, colour pyramid of last frame, hierarchical march. Deferred with temporal filtering traces GGX rays from the G-buffer normals and roughness, then reuses and accumulates them; otherwise mirror rays, and lit.frag picks the pyramid level by roughness.
    class SSRManager
    {
        public:
            static constexpr const char* kPassName = "SSRPass";

            // `screenSpace` builds the Hi-Z and the colour pyramid (shared with the other screen-space features).
            void Init(IRenderContext* renderer, ScreenSpaceService* screenSpace);

            bool IsReady() const { return m_Ready; }

            // Who traces the rays the screen cannot answer (stochastic reflections only) ; it decides itself whether it can
            void SetMissTracer(RCManager* tracer) { m_MissTracer = tracer; }

            void Update();

            void Execute(uint32_t sceneColor);

            void BindSSR(const std::shared_ptr<Shader>& shader, bool allowed);

        private:
            bool EnsureResources(uint32_t width, uint32_t height, int divisor);

            void UpdateGBufferDependency();

            void Dispatch(const std::shared_ptr<ComputePipeline>& pipeline, uint32_t width, uint32_t height);

            IRenderContext* m_Renderer = nullptr;
            bool m_Ready = false;

            ScreenSpaceService* m_ScreenSpace = nullptr;
            RCManager* m_MissTracer = nullptr;

            std::shared_ptr<ComputeShader> m_TraceShader, m_ResolveShader;
            std::shared_ptr<ComputePipeline> m_TracePipeline, m_ResolvePipeline;

            std::shared_ptr<ComputeShader> m_SurfaceShader, m_SurfaceMsShader, m_ReflectShader, m_TemporalShader;
            std::shared_ptr<ComputePipeline> m_SurfacePipeline, m_SurfaceMsPipeline, m_ReflectPipeline, m_TemporalPipeline;

            std::weak_ptr<RenderPass> m_GBufferPass;
            std::shared_ptr<Texture2D> m_Surface;
            std::shared_ptr<Texture2D> m_Radiance;
            std::shared_ptr<Texture2D> m_Traced;        // trace size : the light of the misses traced by m_MissTracer
            std::shared_ptr<Texture2D> m_Accumulated[2];
            uint64_t m_AccumulatedHandle[2] = {0, 0};
            uint32_t m_Frame = 0;
            bool m_Stochastic = false;

            std::shared_ptr<Texture2D> m_Result;
            std::shared_ptr<Texture2D> m_History[2];
            uint32_t m_Width = 0, m_Height = 0;
            uint32_t m_TraceWidth = 0, m_TraceHeight = 0;
            int m_Divisor = 0;
            uint64_t m_ResultHandle = 0;

            int m_HistoryIndex = 0;
            bool m_HistoryValid = false;

            glm::mat4 m_ViewProj = glm::mat4(1.0f);
            glm::mat4 m_PrevViewProj = glm::mat4(1.0f);
            glm::vec3 m_PrevPosition = glm::vec3(0.0f);
            glm::vec3 m_PrevForward = glm::vec3(0.0f, 0.0f, -1.0f);
            bool m_HaveCamera = false;
            float m_CameraStill = 1.0f;

            bool m_Produced = false;
    };
}
