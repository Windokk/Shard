#include "fog_manager.hpp"

#include "engine/world/engine.hpp"
#include "engine/core/diagnostics/logger.hpp"

#include "engine/renderer/features/lighting/shadow_manager.hpp"
#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/material/material.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/renderer/rhi/resources/framebuffer/framebuffer.hpp"

#include <glm/gtc/matrix_inverse.hpp>

#include <algorithm>

namespace Shard::Engine::Rendering {

    namespace {

        std::shared_ptr<Framebuffer> MakeTarget(uint32_t width, uint32_t height)
        {
            FramebufferSpecifications specs;
            specs.width = width;
            specs.height = height;
            specs.hasColor = true;
            specs.hasDepth = false;
            specs.colorSpecs.internalFormat = TextureInternalFormat::RGBA16F;
            specs.colorSpecs.minFilter = TextureFilter::Linear;
            specs.colorSpecs.magFilter = TextureFilter::Linear;
            specs.colorSpecs.wrapS = TextureWrap::ClampEdge;
            specs.colorSpecs.wrapT = TextureWrap::ClampEdge;
            specs.colorSpecs.generateMips = false;
            return Framebuffer::Create(specs);
        }
    }

    void FogManager::Init(IRenderContext* renderer, int width, int height)
    {
        m_Renderer = renderer;

        const Filesystem::Path directory = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders/fog";
        m_MarchShader = Shader::Create(directory / "fog.vert", directory / "fog_march.frag", Filesystem::Path(""));
        m_CompositeShader = Shader::Create(directory / "fog.vert", directory / "fog_composite.frag", Filesystem::Path(""));
        if (!m_MarchShader || !m_CompositeShader)
        {
            DEBUG_ERROR("FogManager : a shader is missing, the volumetric fog stays off.");
            return;
        }

        auto makeMaterial = [renderer](const std::shared_ptr<Shader>& shader, const char* name) {
            PipelineSpecifications specs;
            specs.shader = shader;
            specs.topology = PrimitiveTopology::Triangles;
            specs.cullMode = CullMode::None;
            specs.depthTest = false;
            specs.depthWrite = false;
            specs.blending = false;
            specs.debugName = name;
            return Material::Create(shader, renderer->GetOrAddPipeline(specs), false, Opacity::Opaque);
        };

        m_MarchMaterial = makeMaterial(m_MarchShader, "FogMarchPipeline");
        m_CompositeMaterial = makeMaterial(m_CompositeShader, "FogCompositePipeline");

        m_March = MakeTarget(std::max(width / 2, 1), std::max(height / 2, 1));
        m_Composite = MakeTarget(std::max(width, 1), std::max(height, 1));
    }

    uint32_t FogManager::Apply(uint32_t color, uint32_t depth, ShadowManager& shadows, int lightCount, uint32_t width, uint32_t height)
    {
        m_Produced = false;

        const RenderSnapshot& snapshot = m_Renderer->GetSnapshot();
        const FogSettings& fog = snapshot.environment.fog;
        const CameraProxy& camera = snapshot.camera;
        if (!m_MarchMaterial || !m_CompositeMaterial || !fog.enabled || fog.density <= 0.0f || !camera.valid || !depth || width == 0 || height == 0)
            return 0;

        const uint32_t halfWidth = std::max(width / 2, 1u);
        const uint32_t halfHeight = std::max(height / 2, 1u);
        if (m_March->GetWidth() != halfWidth || m_March->GetHeight() != halfHeight)
            m_March->Resize(halfWidth, halfHeight);
        if (m_Composite->GetWidth() != width || m_Composite->GetHeight() != height)
            m_Composite->Resize(width, height);

        const glm::mat4 projection = m_Renderer->JitterProjection(camera.projection);
        const glm::mat4 invViewProjection = glm::inverse(projection * camera.view);

        for (const std::shared_ptr<Material>& material : {m_MarchMaterial, m_CompositeMaterial})
        {
            material->SetTextureParameter("depthTexture", depth);
            material->SetScalarParameter("invViewProjection", invViewProjection);
            material->SetScalarParameter("cameraPosition", camera.position);
        }

        shadows.BindShadowMaps(m_MarchMaterial, false);
        m_MarchMaterial->SetScalarParameter("viewMatrix", camera.view);
        m_MarchMaterial->SetScalarParameter("lightCount", lightCount);
        m_MarchMaterial->SetScalarParameter("dirCascadeCount", static_cast<int>(shadows.GetSettings().cascadeSplits.size() + 1));
        m_MarchMaterial->SetScalarParameter("shadowsEnabled", shadows.GetSettings().enabled ? 1 : 0);
        m_MarchMaterial->SetScalarParameter("shadowDistance", shadows.GetSettings().distance);
        m_MarchMaterial->SetScalarParameter("noiseFrame", m_Renderer->GetNoiseFrame());
        m_MarchMaterial->SetScalarParameter("density", fog.density);
        m_MarchMaterial->SetScalarParameter("albedo", fog.albedo);
        m_MarchMaterial->SetScalarParameter("anisotropy", std::clamp(fog.anisotropy, -0.9f, 0.9f));
        m_MarchMaterial->SetScalarParameter("baseHeight", static_cast<float>(fog.baseHeight - snapshot.renderOrigin.ToDVec3().y));
        m_MarchMaterial->SetScalarParameter("heightFalloff", std::max(fog.heightFalloff, 0.0f));
        m_MarchMaterial->SetScalarParameter("maxDistance", std::max(fog.maxDistance, 1.0f));
        m_MarchMaterial->SetScalarParameter("ambient", fog.ambient);
        m_Renderer->DrawFullscreen(m_MarchMaterial, m_March);

        m_CompositeMaterial->SetTextureParameter("sceneTexture", color);
        m_CompositeMaterial->SetTextureParameter("fogTexture", m_March->GetColorAttachment());
        m_Renderer->DrawFullscreen(m_CompositeMaterial, m_Composite);

        m_Produced = true;
        return m_Composite->GetColorAttachment();
    }

}
