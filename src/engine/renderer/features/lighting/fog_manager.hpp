#pragma once

#include <cstdint>
#include <memory>

namespace Shard::Engine::Rendering {

    class IRenderContext;
    class Framebuffer;
    class Shader;
    class Material;
    class ShadowManager;
    class LightCullingManager;

    // Half resolution ray march of the sun and local lights through a height fog, composited over the HDR scene before the anti-aliasing.
    class FogManager
    {
        public:
            void Init(IRenderContext* renderer, int width, int height);

            uint32_t Apply(uint32_t color, uint32_t depth, ShadowManager& shadows, int lightCount, uint32_t width, uint32_t height);

            void Invalidate() { m_Produced = false; }

            std::shared_ptr<Framebuffer> GetOutput() const { return m_Produced ? m_Composite : nullptr; }

        private:
            IRenderContext* m_Renderer = nullptr;
            std::shared_ptr<Shader> m_MarchShader, m_CompositeShader;
            std::shared_ptr<Material> m_MarchMaterial, m_CompositeMaterial;
            std::shared_ptr<Framebuffer> m_March, m_Composite;
            bool m_Produced = false;
    };

}
