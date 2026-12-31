#pragma once

#include <cstdint>
#include <memory>

namespace Shard::Engine::Rendering {

    class IRenderContext;
    class Framebuffer;
    class Shader;
    class Material;

    // Screen-space blur of the diffuse light of the subsurface pixels (skin, wax, marble) : a separable diffusion profile whose width per channel comes from the material
    // (subsurfaceRadius and the tint of subsurfaceColor), weighed by the distance in the scene (depth) and kept inside the subsurface mask of the G-buffer.
    // The highlights are not blurred. Deferred pipeline only.
    class SubsurfaceBlurManager
    {
        public:
            void Init(IRenderContext* renderer, int width, int height);

            // The G-buffer to read the subsurface mask, the radius and the depth from. Null when the pipeline is not deferred.
            void SetSource(const std::shared_ptr<Framebuffer>& gbuffer, bool multisampled);

            // temporalFrame : the noise frame of the temporal anti-aliasing, below 0 without one
            uint32_t Apply(uint32_t color, uint32_t width, uint32_t height, int temporalFrame);

            // Apply can run : the shader is there and render.sss.blur is not 0
            bool IsReady() const;

            void Invalidate() { m_Produced = false; }

            std::shared_ptr<Framebuffer> GetOutput() const { return m_Produced ? m_Output : nullptr; }

        private:
            IRenderContext* m_Renderer = nullptr;
            std::shared_ptr<Framebuffer> m_GBuffer;
            std::shared_ptr<Shader> m_Shader;
            std::shared_ptr<Material> m_Material;
            std::shared_ptr<Framebuffer> m_Prepared, m_Horizontal, m_Output;
            bool m_Multisampled = false;
            bool m_Produced = false;
            int m_InitWidth = 1, m_InitHeight = 1;
    };

}
