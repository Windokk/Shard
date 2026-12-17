#pragma once

#include <memory>

#include <glm/glm.hpp>

namespace Shard::Engine::Rendering {

    class IRenderContext;
    class Framebuffer;
    class Shader;
    class Pipeline;
    class Material;

    // Depth + view-normal prepass, ground-truth AO and sun contact shadows, box blur. Passes always run, only the multiply in lit.frag is gated.
    // Init creates them all up front so the prepass exists before any world loads.
    class SSAOManager
    {
        public:
            void Init(IRenderContext* renderer, int width, int height);

            // Call again after Renderer::ClearPassesContent(), or AO stays 0 and lit.frag zeroes every ambient term.
            void SubmitFullscreenCommands(IRenderContext* renderer);

            // `keepDepthPrepass` : something else needs the opaque scene depth (a render feature, RenderFeature::NeedsSceneDepth)
            void Update(bool keepDepthPrepass = false);

            void BindSSAOTexture(const std::shared_ptr<Shader>& shader);

            void RefreshSamplers(IRenderContext* renderer);

            std::shared_ptr<Framebuffer> GetPrepassFramebuffer() const { return m_PrepassFramebuffer; }

            // World direction towards the sun whose contact shadows are in the AO texture, zero when there are none.
            glm::vec3 GetContactDirection() const { return m_ContactDirection; }

        private:

            std::shared_ptr<Framebuffer> m_PrepassFramebuffer;
            std::shared_ptr<Framebuffer> m_RawAOFramebuffer;
            std::shared_ptr<Framebuffer> m_BlurFramebuffer;

            std::shared_ptr<Shader> m_PrepassShader;
            std::shared_ptr<Pipeline> m_PrepassPipeline;

            std::shared_ptr<Shader> m_SSAOShader;
            std::shared_ptr<Pipeline> m_SSAOPipeline;
            std::shared_ptr<Material> m_SSAOMaterial;

            std::shared_ptr<Shader> m_BlurShader;
            std::shared_ptr<Pipeline> m_BlurPipeline;
            std::shared_ptr<Material> m_BlurMaterial;

            glm::vec3 m_ContactDirection = glm::vec3(0.0f);
    };
}
