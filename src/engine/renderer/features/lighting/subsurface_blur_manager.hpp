#pragma once

#include <cstdint>
#include <memory>

namespace Shard::Engine::Rendering {

    class IRenderContext;
    class Framebuffer;
    class Shader;
    class Material;

    // Screen-space blur of the lit colour of the subsurface pixels (skin, wax, marble) : a separable Gaussian whose width per channel comes from the material
    // (subsurfaceRadius and the tint of subsurfaceColor), kept inside the surface by the depth and the subsurface mask of the G-buffer. Deferred pipeline only.
    class SubsurfaceBlurManager
    {
        public:
            void Init(IRenderContext* renderer, int width, int height);

            // The G-buffer to read the subsurface mask, the radius and the depth from. Null when the pipeline is not deferred.
            void SetSource(const std::shared_ptr<Framebuffer>& gbuffer, bool multisampled);

            uint32_t Apply(uint32_t color, uint32_t width, uint32_t height);

            void Invalidate() { m_Produced = false; }

            std::shared_ptr<Framebuffer> GetOutput() const { return m_Produced ? m_Output : nullptr; }

        private:
            IRenderContext* m_Renderer = nullptr;
            std::shared_ptr<Framebuffer> m_GBuffer;
            std::shared_ptr<Shader> m_Shader;
            std::shared_ptr<Material> m_Material;
            std::shared_ptr<Framebuffer> m_Horizontal, m_Output;
            bool m_Multisampled = false;
            bool m_Produced = false;
            int m_InitWidth = 1, m_InitHeight = 1;
    };

}
