#pragma once

#include <cstdint>
#include <memory>

#include <glm/glm.hpp>

#include "engine/core/math/large_world.hpp"

namespace Shard::Engine::Rendering {

    class IRenderContext;
    class Framebuffer;
    class Shader;
    class Pipeline;
    class Material;

    // RG16F, uv(current) - uv(previous rendered frame), without projection jitter : history is read at uv - velocity.
    class VelocityManager
    {
        public:
            static constexpr const char* kCameraPassName = "VelocityCameraPass";
            static constexpr const char* kPassName = "VelocityPass";

            void Init(IRenderContext* renderer, int width, int height);

            // Call again after Renderer::ClearPassesContent().
            void SubmitFullscreenCommands(IRenderContext* renderer);

            void Update(bool enabled);

            uint32_t GetTexture() const;

            bool IsHistoryValid() const { return m_HistoryValid; }

            std::shared_ptr<Framebuffer> GetFramebuffer() const { return m_Framebuffer; }

        private:
            IRenderContext* m_Renderer = nullptr;
            bool m_Ready = false;
            bool m_Enabled = false;

            std::shared_ptr<Framebuffer> m_Framebuffer;
            std::shared_ptr<Shader> m_Shader;
            std::shared_ptr<Shader> m_CameraShader;
            std::shared_ptr<Pipeline> m_Pipeline;
            std::shared_ptr<Pipeline> m_CameraPipeline;
            std::shared_ptr<Material> m_CameraMaterial;

            bool m_HaveHistory = false;
            bool m_HistoryValid = false;
            glm::mat4 m_ViewProjection = glm::mat4(1.0f);
            Core::WorldPosition m_Origin;
            uint64_t m_CameraKey = 0;
            uint32_t m_Width = 0;
            uint32_t m_Height = 0;
    };

}
