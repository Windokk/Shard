#pragma once

#include <cstdint>
#include <memory>

#include <glm/glm.hpp>

namespace Shard::Engine::Rendering {

    class IRenderContext;
    class Framebuffer;
    class Shader;
    class Material;

    class TaaManager
    {
        public:
            void Init(IRenderContext* renderer, int width, int height);

            void Update(bool active, uint32_t width, uint32_t height);

            glm::mat4 JitterProjection(const glm::mat4& projection) const;

            uint32_t Resolve(uint32_t color, uint32_t velocity, uint32_t depth, bool historyValid, float exposure, uint32_t width, uint32_t height);

            bool IsActive() const { return m_Active; }

            int GetNoiseFrame() const { return m_Active ? int(m_Frame % 24) : 0; }

            std::shared_ptr<Framebuffer> GetOutput() const;

        private:
            IRenderContext* m_Renderer = nullptr;
            std::shared_ptr<Shader> m_Shader;
            std::shared_ptr<Material> m_Material;
            std::shared_ptr<Framebuffer> m_History[2];

            bool m_Active = false;
            bool m_HaveHistory = false;
            uint32_t m_Index = 0;
            uint32_t m_Frame = 0;
            glm::vec2 m_Jitter = glm::vec2(0.0f);
    };

}
