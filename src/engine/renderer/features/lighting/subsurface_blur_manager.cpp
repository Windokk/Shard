#include "subsurface_blur_manager.hpp"

#include "engine/world/engine.hpp"
#include "engine/core/config/cvar.hpp"
#include "engine/core/diagnostics/logger.hpp"

#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/material/material.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/renderer/rhi/resources/framebuffer/framebuffer.hpp"

#include <algorithm>

namespace Shard::Engine::Rendering {

    namespace {

        Core::CVar<float> cvSssBlur("render.sss.blur", 1.0f,
            "Screen-space blur of the subsurface materials (deferred pipeline) : 0 off, 1 the full blur the material asks for");

        std::shared_ptr<Framebuffer> MakeTarget(uint32_t width, uint32_t height)
        {
            FramebufferSpecifications specs;
            specs.width = width;
            specs.height = height;
            specs.hasColor = true;
            specs.hasDepth = false;
            specs.colorSpecs.internalFormat = TextureInternalFormat::RGBA16F;
            specs.colorSpecs.minFilter = TextureFilter::Nearest;
            specs.colorSpecs.magFilter = TextureFilter::Nearest;
            specs.colorSpecs.wrapS = TextureWrap::ClampEdge;
            specs.colorSpecs.wrapT = TextureWrap::ClampEdge;
            specs.colorSpecs.generateMips = false;
            return Framebuffer::Create(specs);
        }
    }

    void SubsurfaceBlurManager::Init(IRenderContext* renderer, int width, int height)
    {
        m_Renderer = renderer;
        m_InitWidth = std::max(width, 1);
        m_InitHeight = std::max(height, 1);
    }

    void SubsurfaceBlurManager::SetSource(const std::shared_ptr<Framebuffer>& gbuffer, bool multisampled)
    {
        m_GBuffer = gbuffer;
        m_Produced = false;
        m_Material.reset();
        m_Shader.reset();

        if (!gbuffer || !m_Renderer)
            return;

        m_Multisampled = multisampled;
        const Filesystem::Path directory = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders/sss";
        std::vector<std::string> defines;
        if (multisampled)
            defines.push_back("SHARD_GBUFFER_MS");
        m_Shader = Shader::Create(directory / "sss.vert", directory / "sss_blur.frag", Filesystem::Path(""), defines);
        if (!m_Shader)
        {
            DEBUG_ERROR("SubsurfaceBlurManager : the shader is missing, the subsurface blur stays off.");
            return;
        }

        PipelineSpecifications specs;
        specs.shader = m_Shader;
        specs.topology = PrimitiveTopology::Triangles;
        specs.cullMode = CullMode::None;
        specs.depthTest = false;
        specs.depthWrite = false;
        specs.blending = false;
        specs.debugName = "SubsurfaceBlurPipeline";
        m_Material = Material::Create(m_Shader, m_Renderer->GetOrAddPipeline(specs), false, Opacity::Opaque);

        if (!m_Horizontal)
        {
            m_Prepared = MakeTarget(m_InitWidth, m_InitHeight);
            m_Horizontal = MakeTarget(m_InitWidth, m_InitHeight);
            m_Output = MakeTarget(m_InitWidth, m_InitHeight);
        }
    }

    bool SubsurfaceBlurManager::IsReady() const
    {
        return m_Material && m_GBuffer && cvSssBlur.Get() > 0.0f;
    }

    uint32_t SubsurfaceBlurManager::Apply(uint32_t color, uint32_t width, uint32_t height, int temporalFrame)
    {
        m_Produced = false;

        const CameraProxy& camera = m_Renderer->GetSnapshot().camera;
        if (!IsReady() || !camera.valid || !color || width == 0 || height == 0)
            return 0;

        for (const std::shared_ptr<Framebuffer>& target : {m_Prepared, m_Horizontal, m_Output})
            if (target->GetWidth() != width || target->GetHeight() != height)
                target->Resize(width, height);

        m_Material->SetTextureParameter("gSubsurfaceTex", m_GBuffer->GetColorAttachmentAt(5));
        m_Material->SetTextureParameter("gAlbedoTex", m_GBuffer->GetColorAttachmentAt(0));
        m_Material->SetTextureParameter("gDepthTex", m_GBuffer->GetDepthAttachment());
        m_Material->SetScalarParameter("projection", m_Renderer->JitterProjection(camera.projection));
        m_Material->SetScalarParameter("blurStrength", std::clamp(cvSssBlur.Get(), 0.0f, 1.0f));

        m_Material->SetTextureParameter("sceneTexture", color);
        m_Material->SetScalarParameter("sssFrame", temporalFrame);

        // The diffuse light alone, then blurred along x, then along y and put back. The first step reads no light : the scene colour stands in.
        const std::shared_ptr<Framebuffer> targets[] = {m_Prepared, m_Horizontal, m_Output};
        uint32_t light = color;
        for (int step = 0; step < 3; step++)
        {
            m_Material->SetScalarParameter("sssStep", step);
            m_Material->SetTextureParameter("lightTexture", light);
            m_Renderer->DrawFullscreen(m_Material, targets[step]);
            light = targets[step]->GetColorAttachment();
        }

        m_Produced = true;
        return m_Output->GetColorAttachment();
    }

}
