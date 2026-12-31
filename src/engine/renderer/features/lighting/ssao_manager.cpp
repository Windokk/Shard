#include "ssao_manager.hpp"

#include "engine/core/config/cvar.hpp"
#include "engine/world/engine.hpp"
#include "engine/assets/resources_manager.hpp"

#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/renderer/rhi/material/material.hpp"
#include "engine/renderer/rhi/pipelines/pipeline.hpp"
#include "engine/renderer/rhi/resources/framebuffer/framebuffer.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh.hpp"

namespace Shard::Engine::Rendering {

    namespace {

        Core::CVar<bool> cvHalfResolution("render.ssao_half_resolution", true,
            "Compute the ambient occlusion and the contact shadows at half the width and height, then bring them back up along the depth (about 4 times cheaper)");

        Core::CVar<int> cvSteps("render.ssao_steps", 6,
            "Samples taken on each side of each of the 3 directions of the ambient occlusion (2 to 16) ; 8 is a little smoother and about a quarter slower");

        glm::ivec2 OcclusionSize(int width, int height)
        {
            if (!cvHalfResolution.Get())
                return {width, height};
            return {std::max((width + 1) / 2, 1), std::max((height + 1) / 2, 1)};
        }

        struct Vertex
        {
            glm::vec3 position;
            glm::vec2 texCoord;
            glm::vec3 normal;
            glm::vec4 color;
            glm::vec3 tangent;
        };

    }

    void SSAOManager::Init(IRenderContext* renderer, int width, int height)
    {
        FramebufferSpecifications prepassSpecs;
        prepassSpecs.width = width;
        prepassSpecs.height = height;
        prepassSpecs.hasColor = true;
        prepassSpecs.hasDepth = true;
        prepassSpecs.colorSpecs.internalFormat = TextureInternalFormat::RGB16F;
        m_PrepassFramebuffer = Framebuffer::Create(prepassSpecs);

        FramebufferSpecifications aoSpecs;
        aoSpecs.width = width;
        aoSpecs.height = height;
        aoSpecs.hasColor = true;
        aoSpecs.hasDepth = false;
        aoSpecs.colorSpecs.internalFormat = TextureInternalFormat::RG16F;
        m_BlurFramebuffer = Framebuffer::Create(aoSpecs);

        const glm::ivec2 rawSize = OcclusionSize(width, height);
        aoSpecs.width = rawSize.x;
        aoSpecs.height = rawSize.y;
        aoSpecs.colorSpecs.internalFormat = TextureInternalFormat::RGBA16F;    // the depth of each texel goes with it (ssao.frag)
        aoSpecs.colorSpecs.wrapS = TextureWrap::ClampEdge;                     // the blur gathers over the edges
        aoSpecs.colorSpecs.wrapT = TextureWrap::ClampEdge;
        m_RawAOFramebuffer = Framebuffer::Create(aoSpecs);

        m_PrepassShader = Core::GetEngine().GetResourcesManager()->Get<Rendering::Shader>(Core::Resources::AssetKind::Shader, "shaders/ssao/depth_normal");

        PipelineSpecifications prepassPipelineSpecs;
        prepassPipelineSpecs.shader = m_PrepassShader;
        prepassPipelineSpecs.debugName = "SSAODepthNormalPrepass";
        prepassPipelineSpecs.cullMode = CullMode::Back;
        prepassPipelineSpecs.depthTest = true;
        prepassPipelineSpecs.depthWrite = true;
        prepassPipelineSpecs.vertexLayout = VertexLayout{
            {
                {"aPos", ShaderDataType::Vec3, 0, offsetof(Vertex, position)},
                {"aNormal", ShaderDataType::Vec3, 2, offsetof(Vertex, normal)}
            },
            sizeof(Vertex)
        };
        m_PrepassPipeline = renderer->GetOrAddPipeline(prepassPipelineSpecs);

        std::shared_ptr<RenderPass> prepass = std::make_shared<RenderPass>();
        prepass->target = m_PrepassFramebuffer;
        prepass->clearColor = true;
        prepass->clearDepth = true;
        prepass->overridePipeline = true;
        prepass->customPipeline = m_PrepassPipeline;
        renderer->AddRenderPass(prepass, "SSAODepthNormalPass", {});

        m_SSAOShader = Core::GetEngine().GetResourcesManager()->Get<Rendering::Shader>(Core::Resources::AssetKind::Shader, "shaders/ssao/ssao");

        PipelineSpecifications ssaoPipelineSpecs;
        ssaoPipelineSpecs.shader = m_SSAOShader;
        ssaoPipelineSpecs.debugName = "SSAORawPass";
        ssaoPipelineSpecs.depthTest = false;
        ssaoPipelineSpecs.depthWrite = false;
        ssaoPipelineSpecs.vertexLayout = {};
        m_SSAOPipeline = renderer->GetOrAddPipeline(ssaoPipelineSpecs);

        m_SSAOMaterial = Material::Create(m_SSAOShader, m_SSAOPipeline, false, Opacity::Opaque);

        std::shared_ptr<RenderPass> rawPass = std::make_shared<RenderPass>();
        rawPass->target = m_RawAOFramebuffer;
        rawPass->clearColor = true;
        rawPass->overridePipeline = true;
        rawPass->customPipeline = m_SSAOPipeline;
        rawPass->allowResize = false;       // sized by Update, from the prepass
        rawPass->customSamplers.emplace("gDepth", m_PrepassFramebuffer->GetDepthAttachment());
        rawPass->customSamplers.emplace("gNormal", m_PrepassFramebuffer->GetColorAttachment());

        renderer->AddRenderPass(rawPass, "SSAORawPass", {"SSAODepthNormalPass"});

        m_BlurShader = Core::GetEngine().GetResourcesManager()->Get<Rendering::Shader>(Core::Resources::AssetKind::Shader, "shaders/ssao/ssao_blur");

        PipelineSpecifications blurPipelineSpecs;
        blurPipelineSpecs.shader = m_BlurShader;
        blurPipelineSpecs.debugName = "SSAOBlurPass";
        blurPipelineSpecs.depthTest = false;
        blurPipelineSpecs.depthWrite = false;
        blurPipelineSpecs.vertexLayout = {};
        m_BlurPipeline = renderer->GetOrAddPipeline(blurPipelineSpecs);

        m_BlurMaterial = Material::Create(m_BlurShader, m_BlurPipeline, false, Opacity::Opaque);

        std::shared_ptr<RenderPass> blurPass = std::make_shared<RenderPass>();
        blurPass->target = m_BlurFramebuffer;
        blurPass->clearColor = true;
        blurPass->overridePipeline = true;
        blurPass->customPipeline = m_BlurPipeline;
        blurPass->customSamplers.emplace("ssaoInput", m_RawAOFramebuffer->GetColorAttachment());
        blurPass->customSamplers.emplace("gDepth", m_PrepassFramebuffer->GetDepthAttachment());

        renderer->AddRenderPass(blurPass, "SSAOBlurPass", {"SSAORawPass"});
        renderer->AddDependencyToPass("ForwardPass", "SSAOBlurPass");

        SubmitFullscreenCommands(renderer);
    }

    void SSAOManager::SubmitFullscreenCommands(IRenderContext* renderer)
    {
        DrawCommand ssaoCmd{};
        ssaoCmd.fullscreenTri = true;
        ssaoCmd.bindCameraState = false;
        ssaoCmd.material = m_SSAOMaterial;
        renderer->AddOrUpdateCommands({ssaoCmd}, {"SSAORawPass"}, false);

        DrawCommand blurCmd{};
        blurCmd.fullscreenTri = true;
        blurCmd.bindCameraState = false;
        blurCmd.material = m_BlurMaterial;
        renderer->AddOrUpdateCommands({blurCmd}, {"SSAOBlurPass"}, false);
    }

    void SSAOManager::RefreshSamplers(IRenderContext* renderer)
    {
        if (auto rawPass = renderer->GetRenderPass("SSAORawPass"))
        {
            rawPass->customSamplers["gDepth"] = m_PrepassFramebuffer->GetDepthAttachment();
            rawPass->customSamplers["gNormal"] = m_PrepassFramebuffer->GetColorAttachment();
        }
        if (auto blurPass = renderer->GetRenderPass("SSAOBlurPass"))
        {
            blurPass->customSamplers["ssaoInput"] = m_RawAOFramebuffer->GetColorAttachment();
            blurPass->customSamplers["gDepth"] = m_PrepassFramebuffer->GetDepthAttachment();
        }
    }

    void SSAOManager::Update(bool keepDepthPrepass)
    {
        auto renderer = Core::GetEngine().GetRenderContext();

        const RenderSnapshot& snapshot = renderer->GetSnapshot();
        const EnvironmentProxy& environment = snapshot.environment;

        // lit.frag ignores AO when off, so skip the passes. The prepass stays while SSR is on.
        for (const char* passName : { "SSAORawPass", "SSAOBlurPass" })
        {
            if (auto pass = renderer->GetRenderPass(passName))
                pass->enabled = environment.ssaoEnabled;
        }
        if (auto pass = renderer->GetRenderPass("SSAODepthNormalPass"))
            pass->enabled = environment.ssaoEnabled || environment.ssr.enabled || environment.fog.enabled || keepDepthPrepass;

        // follows the viewport and render.ssao_half_resolution
        const glm::ivec2 rawSize = OcclusionSize(int(m_PrepassFramebuffer->GetWidth()), int(m_PrepassFramebuffer->GetHeight()));
        if (m_RawAOFramebuffer->GetWidth() != uint32_t(rawSize.x) || m_RawAOFramebuffer->GetHeight() != uint32_t(rawSize.y))
            m_RawAOFramebuffer->Resize(rawSize.x, rawSize.y);

        RefreshSamplers(renderer);
        auto rawPass = renderer->GetRenderPass("SSAORawPass");
        auto blurPass = renderer->GetRenderPass("SSAOBlurPass");

        if (!snapshot.camera.valid)
            return;

        glm::mat4 view = snapshot.camera.view;
        glm::mat4 projection = renderer->JitterProjection(snapshot.camera.projection);

        auto prepass = renderer->GetRenderPass("SSAODepthNormalPass");
        prepass->customUniforms["view"] = view;
        prepass->customUniforms["projection"] = projection;

        rawPass->customUniforms["projection"] = projection;
        rawPass->customUniforms["radius"] = environment.ssaoRadius;
        rawPass->customUniforms["bias"] = environment.ssaoBias;
        rawPass->customUniforms["power"] = environment.ssaoPower;
        rawPass->customUniforms["invProjection"] = glm::inverse(projection);
        rawPass->customUniforms["noiseFrame"] = renderer->GetNoiseFrame();
        blurPass->customUniforms["projection"] = projection;

        m_ContactDirection = glm::vec3(0.0f);
        if (environment.ssaoEnabled && environment.contactShadowLength > 0.0f)
        {
            for (const LightProxy& light : snapshot.lights)
            {
                if (light.type == LightProxyType::Directional && light.castShadows && glm::length(light.direction) > 0.0f)
                {
                    m_ContactDirection = -glm::normalize(light.direction);
                    break;
                }
            }
        }
        rawPass->customUniforms["contactDirection"] = glm::mat3(view) * m_ContactDirection;
        rawPass->customUniforms["contactLength"] = environment.contactShadowLength;
        rawPass->customUniforms["stepCount"] = std::clamp(cvSteps.Get(), 2, 16);
        blurPass->customUniforms["contactShadows"] = int(environment.contactShadowLength > 0.0f && m_ContactDirection != glm::vec3(0.0f));
    }

    void SSAOManager::BindSSAOTexture(const std::shared_ptr<Shader>& shader)
    {
        if (!m_BlurFramebuffer)
            return;

        uint64_t handle = m_BlurFramebuffer->GetColorAttachmentBindlessHandle();
        shader->SetUVec2("ssaoTextureHandle",
            (uint32_t)(handle & 0xFFFFFFFFu),
            (uint32_t)(handle >> 32));
    }

}
