#pragma once

#include <cstdint>
#include <memory>

namespace Shard::Engine::Rendering {

    class IRenderContext;
    class Texture2D;
    class ComputeShader;
    class ComputePipeline;

    // Mip pyramid of the scene colour taken before the transmissive surfaces are drawn, which they refract.
    class TransmissionManager
    {
        public:
            void Init(IRenderContext* renderer);

            bool IsReady() const { return m_InitPipeline && m_ReducePipeline; }

            bool Capture(uint32_t sceneColor, uint32_t width, uint32_t height);

            uint64_t GetHandle() const { return m_Handle; }
            float GetMaxLod() const { return m_Levels > 0 ? static_cast<float>(m_Levels - 1) : 0.0f; }

        private:
            IRenderContext* m_Renderer = nullptr;
            std::shared_ptr<ComputeShader> m_InitShader, m_ReduceShader;
            std::shared_ptr<ComputePipeline> m_InitPipeline, m_ReducePipeline;
            std::shared_ptr<Texture2D> m_Pyramid;
            uint32_t m_Width = 0, m_Height = 0;
            uint32_t m_Levels = 0;
            uint64_t m_Handle = 0;
    };
}
