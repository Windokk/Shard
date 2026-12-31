#include "taa_manager.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include "engine/world/engine.hpp"

#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/renderer/rhi/material/material.hpp"
#include "engine/renderer/rhi/pipelines/pipeline.hpp"
#include "engine/renderer/rhi/resources/framebuffer/framebuffer.hpp"

namespace Shard::Engine::Rendering {

    namespace {

        constexpr uint32_t kJitterSamples = 8;
        constexpr float kBlendFactor = 0.1f;

        float Halton(uint32_t index, uint32_t base)
        {
            float result = 0.0f;
            float fraction = 1.0f;
            while (index > 0)
            {
                fraction /= float(base);
                result += fraction * float(index % base);
                index /= base;
            }
            return result;
        }
    }

    void TaaManager::Init(IRenderContext* renderer, int width, int height)
    {
        m_Renderer = renderer;

        const Filesystem::Path directory = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders/temporal";
        m_Shader = Shader::Create(directory / "taa.vert", directory / "taa.frag", Filesystem::Path(""));
        if (!m_Shader)
        {
            DEBUG_ERROR("TaaManager : a shader is missing, temporal anti-aliasing is off.");
            return;
        }

        PipelineSpecifications specs;
        specs.shader = m_Shader;
        specs.topology = PrimitiveTopology::Triangles;
        specs.cullMode = CullMode::None;
        specs.depthTest = false;
        specs.depthWrite = false;
        specs.blending = false;
        specs.debugName = "TaaPipeline";
        m_Material = Material::Create(m_Shader, renderer->GetOrAddPipeline(specs), false, Opacity::Opaque);

        FramebufferSpecifications target;
        target.width = width;
        target.height = height;
        target.hasColor = true;
        target.hasDepth = false;
        target.colorSpecs.internalFormat = TextureInternalFormat::RGBA16F;
        target.colorSpecs.minFilter = TextureFilter::Linear;
        target.colorSpecs.magFilter = TextureFilter::Linear;
        target.colorSpecs.wrapS = TextureWrap::ClampEdge;
        target.colorSpecs.wrapT = TextureWrap::ClampEdge;
        target.colorSpecs.generateMips = false;
        for (std::shared_ptr<Framebuffer>& buffer : m_History)
            buffer = Framebuffer::Create(target);
    }

    void TaaManager::Update(bool active, uint32_t width, uint32_t height, uint32_t upscalerPhases)
    {
        const bool sized = width > 0 && height > 0;
        m_Active = active && upscalerPhases == 0 && m_Material && sized;
        m_Jittered = m_Active || (upscalerPhases > 0 && sized);
        m_Jitter = glm::vec2(0.0f);

        if (!m_Active)
            m_HaveHistory = false;
        if (!m_Jittered)
            return;

        const uint32_t sample = m_Frame++ % (upscalerPhases > 0 ? upscalerPhases : kJitterSamples) + 1;
        m_Jitter = glm::vec2((Halton(sample, 2) - 0.5f) * 2.0f / float(width), (Halton(sample, 3) - 0.5f) * 2.0f / float(height));
    }

    glm::mat4 TaaManager::JitterProjection(const glm::mat4& projection) const
    {
        return m_Jittered ? glm::translate(glm::mat4(1.0f), glm::vec3(m_Jitter, 0.0f)) * projection : projection;
    }

    uint32_t TaaManager::Resolve(uint32_t color, uint32_t velocity, uint32_t depth, bool historyValid, float exposure, uint32_t width, uint32_t height)
    {
        for (const std::shared_ptr<Framebuffer>& buffer : m_History)
        {
            if (buffer->GetWidth() != width || buffer->GetHeight() != height)
            {
                buffer->Resize(width, height);
                m_HaveHistory = false;
            }
        }

        const uint32_t write = m_Index ^ 1;
        const bool usable = historyValid && m_HaveHistory;

        m_Material->SetTextureParameter("currentTexture", color);
        m_Material->SetTextureParameter("historyTexture", usable ? m_History[m_Index]->GetColorAttachment() : color);
        m_Material->SetTextureParameter("velocityTexture", velocity);
        m_Material->SetTextureParameter("depthTexture", depth);
        m_Material->SetScalarParameter("historyValid", usable ? 1 : 0);
        m_Material->SetScalarParameter("exposure", exposure);
        m_Material->SetScalarParameter("blendFactor", kBlendFactor);
        m_Renderer->DrawFullscreen(m_Material, m_History[write]);

        m_Index = write;
        m_HaveHistory = true;
        return m_History[write]->GetColorAttachment();
    }

    std::shared_ptr<Framebuffer> TaaManager::GetOutput() const
    {
        return m_Active && m_HaveHistory ? m_History[m_Index] : nullptr;
    }

}
