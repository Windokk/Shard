#include "velocity_manager.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include "engine/world/engine.hpp"

#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/renderer/rhi/material/material.hpp"
#include "engine/renderer/rhi/pipelines/pipeline.hpp"
#include "engine/renderer/rhi/resources/framebuffer/framebuffer.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh.hpp"

namespace Shard::Engine::Rendering {

    void VelocityManager::Init(IRenderContext* renderer, int width, int height)
    {
        m_Renderer = renderer;

        const Filesystem::Path directory = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders/velocity";
        m_Shader = Shader::Create(directory / "velocity.vert", directory / "velocity.frag", Filesystem::Path(""));
        m_CameraShader = Shader::Create(directory / "velocity_camera.vert", directory / "velocity_camera.frag", Filesystem::Path(""));
        if (!m_Shader || !m_CameraShader)
        {
            DEBUG_ERROR("VelocityManager : a shader is missing, no velocity map is produced.");
            return;
        }

        FramebufferSpecifications specs;
        specs.width = width;
        specs.height = height;
        specs.hasColor = true;
        specs.hasDepth = true;
        specs.colorSpecs.internalFormat = TextureInternalFormat::RG16F;
        specs.colorSpecs.minFilter = TextureFilter::Nearest;
        specs.colorSpecs.magFilter = TextureFilter::Nearest;
        specs.colorSpecs.wrapS = TextureWrap::ClampEdge;
        specs.colorSpecs.wrapT = TextureWrap::ClampEdge;
        specs.colorSpecs.generateMips = false;
        specs.depthSpecs.internalFormat = TextureInternalFormat::Depth32F;
        m_Framebuffer = Framebuffer::Create(specs);

        PipelineSpecifications cameraSpecs;
        cameraSpecs.shader = m_CameraShader;
        cameraSpecs.debugName = "VelocityCameraPipeline";
        cameraSpecs.cullMode = CullMode::None;
        cameraSpecs.depthTest = false;
        cameraSpecs.depthWrite = false;
        cameraSpecs.blending = false;
        cameraSpecs.vertexLayout = {};
        m_CameraPipeline = renderer->GetOrAddPipeline(cameraSpecs);
        m_CameraMaterial = Material::Create(m_CameraShader, m_CameraPipeline, false, Opacity::Opaque);

        PipelineSpecifications geometrySpecs;
        geometrySpecs.shader = m_Shader;
        geometrySpecs.debugName = "VelocityPipeline";
        geometrySpecs.cullMode = CullMode::Back;
        geometrySpecs.depthTest = true;
        geometrySpecs.depthWrite = true;
        geometrySpecs.blending = false;
        geometrySpecs.vertexLayout = VertexLayout{
            {{"aPos", ShaderDataType::Vec3, 0, 0}},
            sizeof(float) * 17
        };
        m_Pipeline = renderer->GetOrAddPipeline(geometrySpecs);

        std::shared_ptr<RenderPass> cameraPass = std::make_shared<RenderPass>();
        cameraPass->target = m_Framebuffer;
        cameraPass->clearColor = true;
        cameraPass->clearDepth = false;
        cameraPass->overridePipeline = true;
        cameraPass->customPipeline = m_CameraPipeline;
        cameraPass->allowCulling = false;
        cameraPass->allowResize = false;
        cameraPass->enabled = false;
        renderer->AddRenderPass(cameraPass, kCameraPassName, {});

        std::shared_ptr<RenderPass> pass = std::make_shared<RenderPass>();
        pass->target = m_Framebuffer;
        pass->clearColor = false;
        pass->clearDepth = true;
        pass->overridePipeline = true;
        pass->customPipeline = m_Pipeline;
        pass->motionVectors = true;
        pass->enabled = false;
        renderer->AddRenderPass(pass, kPassName, {kCameraPassName});
        renderer->AddDependencyToPass("ForwardPass", kPassName);

        SubmitFullscreenCommands(renderer);
        m_Ready = true;
    }

    void VelocityManager::SubmitFullscreenCommands(IRenderContext* renderer)
    {
        if (!m_CameraMaterial || !renderer->HasRenderPass(kCameraPassName))
            return;

        DrawCommand command{};
        command.fullscreenTri = true;
        command.bindCameraState = false;
        command.material = m_CameraMaterial;
        command.indexCount = 3;
        command.vertexCount = 3;
        renderer->AddOrUpdateCommands({command}, {kCameraPassName}, false);
    }

    void VelocityManager::Update(bool enabled)
    {
        const RenderSnapshot& snapshot = m_Renderer->GetSnapshot();
        const CameraProxy& camera = snapshot.camera;

        m_Enabled = m_Ready && enabled && camera.valid;
        m_HistoryValid = false;

        std::shared_ptr<RenderPass> cameraPass = m_Renderer->GetRenderPass(kCameraPassName);
        std::shared_ptr<RenderPass> pass = m_Renderer->GetRenderPass(kPassName);
        if (!cameraPass || !pass)
            return;

        cameraPass->enabled = m_Enabled;
        pass->enabled = m_Enabled;

        if (!m_Enabled)
        {
            m_HaveHistory = false;
            return;
        }

        const uint32_t width = m_Framebuffer->GetWidth();
        const uint32_t height = m_Framebuffer->GetHeight();

        m_HistoryValid = m_HaveHistory && m_CameraKey == camera.key && m_Width == width && m_Height == height;

        glm::mat4 previous = camera.viewProjection;
        if (m_HistoryValid)
        {
            const glm::vec3 shift = glm::vec3(Core::WorldPosition::Offset(m_Origin, snapshot.renderOrigin));
            previous = m_ViewProjection * glm::translate(glm::mat4(1.0f), -shift);
        }

        cameraPass->customUniforms["uInvViewProjection"] = glm::inverse(camera.viewProjection);
        cameraPass->customUniforms["uPrevViewProjection"] = previous;
        cameraPass->customUniforms["uOrthographic"] = camera.orthographic;
        pass->customUniforms["uViewProjection"] = camera.viewProjection;
        pass->customUniforms["uPrevViewProjection"] = previous;

        m_ViewProjection = camera.viewProjection;
        m_Origin = snapshot.renderOrigin;
        m_CameraKey = camera.key;
        m_Width = width;
        m_Height = height;
        m_HaveHistory = true;
    }

    uint32_t VelocityManager::GetTexture() const
    {
        return m_Enabled && m_Framebuffer ? m_Framebuffer->GetColorAttachment() : 0;
    }

}
