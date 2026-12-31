#include "render_pipeline.hpp"

#include <glm/gtc/matrix_inverse.hpp>

#include "engine/assets/vfs/filesystem.hpp"
#include "engine/core/config/cvar.hpp"
#include "engine/core/diagnostics/logger.hpp"
#include "engine/renderer/frontend/renderer.hpp"
#include "engine/renderer/features/gi/rc_manager.hpp"
#include "engine/renderer/features/gi/rt_manager.hpp"
#include "engine/renderer/features/lighting/ssr_manager.hpp"
#include "engine/renderer/features/lighting/subsurface_blur_manager.hpp"
#include "engine/renderer/features/raytracing/path_tracer.hpp"
#include "engine/renderer/features/temporal/velocity_manager.hpp"
#include "engine/renderer/rhi/material/material.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/resources/framebuffer/framebuffer.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/world/engine.hpp"

namespace Shard::Engine::Rendering {

    namespace {

        constexpr const char* kForwardPass = "ForwardPass";
        constexpr const char* kGBufferPass = "GBufferPass";
        constexpr const char* kLightingPass = "DeferredLightingPass";
        constexpr const char* kWireOverlayPass = "DeferredWireOverlayPass";
        constexpr const char* kEdgeMaskPass = "DeferredEdgeMaskPass";
        constexpr const char* kLightingEdgePass = "DeferredLightingEdgePass";
        constexpr const char* kPathTracePass = "PathTracePass";
        constexpr const char* kCompositePass = "PathCompositePass";

        Core::CVar<bool> cvMsaaEdgeLighting("render.msaa_edge_lighting", true,
            "Deferred with MSAA : light the pixels whose samples show one surface once, and only the edge pixels once per sample (off : every pixel once per sample, about 4 times the lighting cost at 4x ; applies when the render pipeline is activated)");

        Core::CVar<bool> cvLightingVariants("render.lighting_variants", true,
            "Deferred : light with a program that holds only what the scene uses (local lights, subsurface and clear coat, probes and reflections, soft sun). Much faster ; each one is compiled the first time it is needed");

        void ConfigureForwardPass(Renderer& renderer, bool clear, bool depthPrepass)
        {
            if (std::shared_ptr<RenderPass> pass = renderer.GetRenderPass(kForwardPass))
            {
                pass->clearColor = clear;
                pass->clearDepth = clear;
                pass->depthPrepass = depthPrepass;
            }
        }

        TextureSpecifications Nearest(TextureInternalFormat format)
        {
            TextureSpecifications t;
            t.internalFormat = format;
            t.minFilter = TextureFilter::Nearest;
            t.magFilter = TextureFilter::Nearest;
            t.wrapS = TextureWrap::ClampEdge;
            t.wrapT = TextureWrap::ClampEdge;
            t.generateMips = false;
            return t;
        }

        // RGBA8 albedo + 3x RGBA16F: octahedral normals (shading, geometric), emission+metallic, baked light+roughness, then RGBA8 occlusion/clear coat/translucency and RGBA8 subsurface scattering.
        std::shared_ptr<Framebuffer> CreateGBuffer(const glm::ivec2& size, bool multisampled, uint32_t samples)
        {
            FramebufferSpecifications specs;
            specs.width = size.x;
            specs.height = size.y;
            specs.hasColor = true;
            specs.hasDepth = true;
            specs.multisampled = multisampled;
            specs.samplesCount = samples;
            specs.colorSpecs = Nearest(TextureInternalFormat::RGBA8);
            specs.extraColorSpecs = {Nearest(TextureInternalFormat::RGBA16F), Nearest(TextureInternalFormat::RGBA16F), Nearest(TextureInternalFormat::RGBA16F), Nearest(TextureInternalFormat::RGBA8), Nearest(TextureInternalFormat::RGBA8)};
            specs.depthSpecs.internalFormat = TextureInternalFormat::Depth32F;
            return Framebuffer::Create(specs);
        }

        std::shared_ptr<RenderPass> AddGBufferPass(Renderer& renderer, const std::shared_ptr<Framebuffer>& gbuffer)
        {
            auto pass = std::make_shared<RenderPass>();
            pass->target = gbuffer;
            pass->clearColor = true;
            pass->clearDepth = true;
            pass->shaderVariant = "SHARD_GBUFFER";
            pass->debugViewRole = DebugViewRole::GBuffer;
            pass->depthPrepass = true;       // the G-buffer is written once a pixel, not once a layer of grass
            renderer.AddRenderPass(pass, kGBufferPass, {});
            return pass;
        }

        class ForwardPlusPipeline final : public RenderPipeline
        {
            public:

                const char* GetType() const override { return "forward+"; }

                void Activate(Renderer& renderer) override { ConfigureForwardPass(renderer, true, true); }
                void Deactivate(Renderer&) override {}
        };

        // G-buffer comes from the lit shader's GBUFFER permutation, lit once per MSAA sample. Forward pass still draws translucent and sky.
        class DeferredPipeline final : public RenderPipeline
        {
            public:

                const char* GetType() const override { return "deferred"; }

                void Activate(Renderer& renderer) override
                {
                    const glm::ivec2 size = renderer.GetViewportSize();
                    const FramebufferSpecifications sceneSpecs = renderer.GetSceneFramebuffer()->GetSpecifications();
                    m_Multisampled = sceneSpecs.multisampled && sceneSpecs.samplesCount > 1;
                    m_GBuffer = CreateGBuffer(size, m_Multisampled, sceneSpecs.samplesCount);
                    const std::shared_ptr<RenderPass> gbufferPass = AddGBufferPass(renderer, m_GBuffer);

                    const Filesystem::Path directory = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders/mesh";
                    // With MSAA the lighting is cut in two draws (see lit.frag) : the pixels of one surface lit once, the edge pixels lit per sample.
                    m_Split = m_Multisampled && cvMsaaEdgeLighting.Get() && CreateEdgeMask(renderer, directory, size, Nearest(TextureInternalFormat::R16F));

                    const Lighting everything = CreateLighting(renderer, LightingEverything);
                    if (!everything.material || (m_Split && !everything.interior))
                    {
                        DEBUG_ERROR("The deferred lighting shader could not be loaded : the deferred pipeline draws nothing.");
                        m_Split = false;
                        return;
                    }
                    m_Lighting[LightingEverything] = everything;
                    m_Features = LightingEverything;
                    m_Material = everything.material;
                    m_InteriorMaterial = everything.interior;

                    auto lightingPass = std::make_shared<RenderPass>();
                    lightingPass->target = renderer.GetSceneFramebuffer();
                    lightingPass->clearColor = true;
                    lightingPass->clearDepth = true;
                    lightingPass->allowResize = false;
                    lightingPass->allowCulling = false;
                    lightingPass->debugViewRole = DebugViewRole::Lighting;
                    renderer.AddRenderPass(lightingPass, kLightingPass, {kGBufferPass});

                    if (m_Split)
                    {
                        // Which pixels have samples that differ, then the lighting of the pixels that do not (above), then of the ones that do, over it.
                        auto maskPass = std::make_shared<RenderPass>();
                        maskPass->target = m_EdgeMask;
                        maskPass->clearColor = false;
                        maskPass->clearDepth = false;
                        maskPass->allowCulling = false;
                        renderer.AddRenderPass(maskPass, kEdgeMaskPass, {kGBufferPass});

                        auto edgePass = std::make_shared<RenderPass>();
                        edgePass->target = renderer.GetSceneFramebuffer();
                        edgePass->clearColor = false;
                        edgePass->clearDepth = false;
                        edgePass->allowResize = false;
                        edgePass->allowCulling = false;
                        edgePass->debugViewRole = DebugViewRole::Lighting;
                        renderer.AddRenderPass(edgePass, kLightingEdgePass, {kLightingPass});
                    }

                    auto wirePass = std::make_shared<RenderPass>();
                    wirePass->target = renderer.GetSceneFramebuffer();
                    wirePass->clearColor = false;
                    wirePass->clearDepth = false;
                    wirePass->allowResize = false;
                    wirePass->externalDrawList = &gbufferPass->drawList;
                    wirePass->debugViewRole = DebugViewRole::WireOverlay;
                    wirePass->enabled = false;
                    renderer.AddRenderPass(wirePass, kWireOverlayPass, {m_Split ? kLightingEdgePass : kLightingPass});

                    ConfigureForwardPass(renderer, false, false);

                    if (renderer.GetSubsurfaceBlur())
                        renderer.GetSubsurfaceBlur()->SetSource(m_GBuffer, m_Multisampled);

                    SubmitLightingCommand(renderer);
                }

                void Deactivate(Renderer& renderer) override
                {
                    ConfigureForwardPass(renderer, true, true);

                    if (renderer.GetSubsurfaceBlur())
                        renderer.GetSubsurfaceBlur()->SetSource(nullptr, false);

                    for (const char* name : {kWireOverlayPass, kLightingEdgePass, kLightingPass, kEdgeMaskPass, kGBufferPass})
                        if (renderer.HasRenderPass(name))
                            renderer.RemoveRenderPass(name);

                    if (m_GBuffer)
                    {
                        m_GBuffer->Destroy();
                        m_GBuffer.reset();
                    }
                    if (m_EdgeMask)
                    {
                        m_EdgeMask->Destroy();
                        m_EdgeMask.reset();
                    }
                    m_Material.reset();
                    m_InteriorMaterial.reset();
                    m_Lighting.clear();
                    m_MaskMaterial.reset();
                    m_Split = false;
                }

                void BeforeFrame(Renderer& renderer, const RenderSnapshot& snapshot) override
                {
                    std::shared_ptr<RenderPass> pass = renderer.GetRenderPass(kLightingPass);
                    if (!pass || !m_GBuffer)
                        return;

                    UseLighting(renderer, cvLightingVariants.Get() ? renderer.LightingFeatures() : uint32_t(LightingEverything));

                    if (m_Multisampled)
                    {
                        const uint32_t sceneSamples = renderer.GetSceneFramebuffer()->GetSpecifications().samplesCount;
                        if (m_GBuffer->GetSpecifications().samplesCount != sceneSamples)
                            m_GBuffer->SetSamplesCount(sceneSamples);
                    }

                    const glm::mat4 invViewProjection = glm::inverse(renderer.JitterProjection(snapshot.camera.projection) * snapshot.camera.view);

                    const bool splitDiffuse = renderer.BlursSubsurface();

                    auto bindGBuffer = [&](const std::shared_ptr<RenderPass>& target) {
                        target->customUniforms["uInvViewProjection"] = invViewProjection;
                        target->customUniforms["sssSplit"] = splitDiffuse;

                        target->customSamplers["gAlbedoTex"] = m_GBuffer->GetColorAttachmentAt(0);
                        target->customSamplers["gNormalsTex"] = m_GBuffer->GetColorAttachmentAt(1);
                        target->customSamplers["gMaterialTex"] = m_GBuffer->GetColorAttachmentAt(2);
                        target->customSamplers["gBakedTex"] = m_GBuffer->GetColorAttachmentAt(3);
                        target->customSamplers["gExtraTex"] = m_GBuffer->GetColorAttachmentAt(4);
                        target->customSamplers["gSubsurfaceTex"] = m_GBuffer->GetColorAttachmentAt(5);
                        target->customSamplers["gDepthTex"] = m_GBuffer->GetDepthAttachment();
                    };

                    bindGBuffer(pass);

                    if (!m_Split)
                        return;

                    pass->customSamplers["gEdgeMaskTex"] = m_EdgeMask->GetColorAttachment();

                    if (std::shared_ptr<RenderPass> edgePass = renderer.GetRenderPass(kLightingEdgePass))
                    {
                        bindGBuffer(edgePass);
                        edgePass->customSamplers["gEdgeMaskTex"] = m_EdgeMask->GetColorAttachment();
                    }

                    if (std::shared_ptr<RenderPass> maskPass = renderer.GetRenderPass(kEdgeMaskPass))
                    {
                        bindGBuffer(maskPass);
                        maskPass->customUniforms["uGBufferSamples"] = int(m_GBuffer->GetSpecifications().samplesCount);
                    }
                }

                void OnPassesCleared(Renderer& renderer) override { SubmitLightingCommand(renderer); }

                std::string Route(const std::string& requested, const DrawCommand& command) const override
                {
                    if (requested != kForwardPass)
                        return requested;

                    if (command.fullscreenTri)
                        return kLightingPass;

                    if (command.material && command.material->GetOpacity() != Opacity::Translucent)
                        return kGBufferPass;
                    return requested;
                }

                void RouteRemoval(const std::string& requested, std::vector<std::string>& passes) const override
                {
                    passes.push_back(requested);
                    if (requested == kForwardPass)
                    {
                        passes.push_back(kGBufferPass);
                        passes.push_back(kLightingPass);
                        if (m_Split)
                        {
                            passes.push_back(kEdgeMaskPass);
                            passes.push_back(kLightingEdgePass);
                        }
                    }
                }

                void AdjustDependencies(std::unordered_map<std::string, std::vector<std::string>>& dependencies) const override
                {
                    // The lighting waits for what the forward pass waited for (shadow maps, SSAO ...) : those are its inputs.
                    std::vector<std::string> lighting = {kGBufferPass};
                    if (m_Split)
                        lighting.push_back(kEdgeMaskPass);
                    for (const std::string& dependency : dependencies[kForwardPass])
                    {
                        if (dependency != kLightingPass && dependency != kGBufferPass && dependency != kEdgeMaskPass && dependency != kLightingEdgePass)
                            lighting.push_back(dependency);
                    }

                    dependencies[kLightingPass] = lighting;
                    if (m_Split)
                    {
                        dependencies[kEdgeMaskPass] = {kGBufferPass};
                        dependencies[kLightingEdgePass] = {kLightingPass};
                    }

                    const char* lastLighting = m_Split ? kLightingEdgePass : kLightingPass;
                    dependencies[kWireOverlayPass] = {lastLighting};
                    dependencies[kForwardPass] = {lastLighting, kWireOverlayPass};
                }

            private:

                // The materials of one lighting program : the split draws the interior pixels with its own
                struct Lighting
                {
                    std::shared_ptr<Material> material, interior;
                };

                Lighting CreateLighting(Renderer& renderer, uint32_t features)
                {
                    const Filesystem::Path directory = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders/mesh";

                    std::vector<std::string> defines = {"SHARD_DEFERRED_LIGHTING"};
                    if (m_Multisampled)
                        defines.push_back("SHARD_GBUFFER_MS");
                    if (m_Split)
                        defines.push_back("SHARD_GBUFFER_SPLIT");
                    if (features != LightingEverything)
                        defines.push_back("SHARD_LIGHTING_FEATURES=" + std::to_string(features));

                    PipelineSpecifications pipeline;
                    pipeline.topology = PrimitiveTopology::Triangles;
                    pipeline.cullMode = CullMode::None;
                    pipeline.depthTest = true;
                    pipeline.depthWrite = true;
                    pipeline.depthCompare = DepthCompareOp::Always;
                    pipeline.blending = false;

                    auto create = [&](const char* debugName) -> std::shared_ptr<Material> {
                        std::shared_ptr<Shader> shader = Shader::Create(directory / "deferred_lighting.vert", directory / "lit.frag", Filesystem::Path(""), defines);
                        if (!shader)
                            return nullptr;
                        pipeline.shader = shader;
                        pipeline.debugName = debugName;
                        return Material::Create(shader, renderer.GetOrAddPipeline(pipeline), true, Opacity::Opaque);
                    };

                    Lighting lighting;
                    lighting.material = create("DeferredLightingPipeline");
                    if (m_Split)
                    {
                        // A material of its own, not a variant of the first : the SSAO and SSR bindings write to the shader of the material they are given, and only that one would get them.
                        defines.push_back("SHARD_GBUFFER_INTERIOR");
                        lighting.interior = create("DeferredLightingInteriorPipeline");
                    }
                    return lighting;
                }

                // Draws the lighting with the program of `features` from this frame on
                void UseLighting(Renderer& renderer, uint32_t features)
                {
                    if (features == m_Features || !m_Material)
                        return;

                    auto found = m_Lighting.find(features);
                    if (found == m_Lighting.end())
                    {
                        Lighting lighting = CreateLighting(renderer, features);
                        if (!lighting.material || (m_Split && !lighting.interior))
                        {
                            DEBUG_WARNING("A deferred lighting program could not be loaded (features ", features, ") : the one that holds everything lights the scene.");
                            lighting = m_Lighting[LightingEverything];
                        }
                        found = m_Lighting.emplace(features, lighting).first;
                    }

                    m_Features = features;
                    m_Material = found->second.material;
                    m_InteriorMaterial = found->second.interior;
                    SubmitLightingCommand(renderer);
                }

                // The mask of the pixels whose samples differ : its shader, its target and its material. The passes come with the lighting ones.
                bool CreateEdgeMask(Renderer& renderer, const Filesystem::Path& directory, const glm::ivec2& size, const TextureSpecifications& format)
                {
                    std::shared_ptr<Shader> shader = Shader::Create(directory / "deferred_lighting.vert", directory / "gbuffer_edge_mask.frag", Filesystem::Path(""), {});
                    if (!shader)
                    {
                        DEBUG_WARNING("The G-buffer edge mask shader could not be loaded : the deferred lighting shades every MSAA sample of every pixel.");
                        return false;
                    }

                    FramebufferSpecifications maskSpecs;
                    maskSpecs.width = size.x;
                    maskSpecs.height = size.y;
                    maskSpecs.hasColor = true;
                    maskSpecs.hasDepth = false;
                    maskSpecs.colorSpecs = format;
                    m_EdgeMask = Framebuffer::Create(maskSpecs);
                    if (!m_EdgeMask)
                        return false;

                    PipelineSpecifications pipeline;
                    pipeline.shader = shader;
                    pipeline.topology = PrimitiveTopology::Triangles;
                    pipeline.cullMode = CullMode::None;
                    pipeline.depthTest = false;
                    pipeline.depthWrite = false;
                    pipeline.blending = false;
                    pipeline.debugName = "DeferredEdgeMaskPipeline";

                    m_MaskMaterial = Material::Create(shader, renderer.GetOrAddPipeline(pipeline), false, Opacity::Opaque);
                    return m_MaskMaterial != nullptr;
                }

                void SubmitLightingCommand(Renderer& renderer)
                {
                    if (!m_Material)
                        return;

                    DrawCommand command{};
                    command.mesh = renderer.GetUnitQuad();
                    command.material = m_Split ? m_InteriorMaterial : m_Material;
                    command.modelMatrix = glm::mat4(1.0f);
                    command.indexCount = 6;
                    command.vertexCount = 4;
                    command.objectID = 0;
                    command.bindCameraState = true;
                    renderer.AddOrUpdateCommands({command}, {kLightingPass}, false);

                    if (!m_Split || !m_MaskMaterial)
                        return;

                    command.material = m_Material;
                    renderer.AddOrUpdateCommands({command}, {kLightingEdgePass}, false);

                    DrawCommand maskCommand = command;
                    maskCommand.material = m_MaskMaterial;
                    maskCommand.bindCameraState = false;
                    renderer.AddOrUpdateCommands({maskCommand}, {kEdgeMaskPass}, false);
                }

                std::shared_ptr<Framebuffer> m_GBuffer;
                std::shared_ptr<Framebuffer> m_EdgeMask;
                std::shared_ptr<Material> m_Material;
                std::shared_ptr<Material> m_InteriorMaterial;
                std::shared_ptr<Material> m_MaskMaterial;
                std::unordered_map<uint32_t, Lighting> m_Lighting;       // by feature mask
                uint32_t m_Features = LightingEverything;
                bool m_Multisampled = false;
                bool m_Split = false;
        };

        // The G-buffer gives the first surfaces, the path tracer (features/raytracing/path_tracer) their light, which one full screen draw puts in the scene target.
        // Translucent geometry and the sky box are forward. No MSAA : the path tracer reads one sample a pixel.
        class PathTracedPipeline final : public RenderPipeline
        {
            public:

                const char* GetType() const override { return "path-traced"; }

                const char* Fallback(const Renderer& renderer) const override { return renderer.GetRendererAPI()->SupportsRayQuery() ? nullptr : "deferred"; }

                bool SupportsView(const DebugViewState& view) const override { return view.mode == ViewMode::Lit && view.showLighting && view.showShadows; }

                bool ReplacesLighting() const override { return true; }

                bool Skips(const std::string& pass) const override
                {
                    if (pass == SSRManager::kPassName || pass == RCManager::kPassName || pass == RTManager::kPassName)
                        return true;

                    // What is drawn forward is lit by the raster : it keeps its shadow maps, ambient occlusion and depth
                    if (m_ForwardLit)
                        return false;
                    if (pass == "SSAODepthNormalPass")
                        return !m_DepthRead;
                    return pass == "SSAORawPass" || pass == "SSAOBlurPass" || pass == "PointShadowClearPass" || pass.rfind("ShadowPass_", 0) == 0;
                }

                std::string Report() const override { return m_Tracer ? m_Tracer->Report() : std::string(); }

                float RenderScale() const override { return m_Tracer ? m_Tracer->RenderScale() : 1.0f; }

                uint32_t JitterPhases() const override { return m_Tracer ? m_Tracer->JitterPhases() : 0; }

                bool NeedsVelocity() const override { return m_Tracer && m_Tracer->NeedsVelocity(); }

                uint32_t Upscale(Renderer& renderer, const UpscaleContext& context) override { return m_Tracer ? m_Tracer->Reconstruct(renderer, m_GBuffer, context) : 0; }

                void Activate(Renderer& renderer) override
                {
                    const std::shared_ptr<Framebuffer> scene = renderer.GetSceneFramebuffer();
                    m_GBuffer = CreateGBuffer(glm::ivec2(scene->GetWidth(), scene->GetHeight()), false, 1);
                    AddGBufferPass(renderer, m_GBuffer);
                    m_Tracer = std::make_unique<Raytracing::PathTracer>();
                    m_Tracer->SetReconstructionAvailable(renderer.GetRendererAPI()->SupportsRayReconstruction());

                    auto tracePass = std::make_shared<RenderPass>();
                    tracePass->allowResize = false;
                    tracePass->allowCulling = false;
                    tracePass->graphSideEffects = true;
                    tracePass->execute = [this, &renderer] { Trace(renderer); };
                    renderer.AddRenderPass(tracePass, kPathTracePass, {kGBufferPass});

                    const Filesystem::Path shaders = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders";
                    std::shared_ptr<Shader> shader = Shader::Create(shaders / "traced/path_composite.vert", shaders / "traced/path_composite.frag", Filesystem::Path(""));
                    if (!shader)
                    {
                        DEBUG_ERROR("The path tracer's composite shader could not be loaded : the path-traced pipeline draws nothing.");
                        return;
                    }

                    PipelineSpecifications pipeline;
                    pipeline.shader = shader;
                    pipeline.topology = PrimitiveTopology::Triangles;
                    pipeline.cullMode = CullMode::None;
                    pipeline.depthTest = true;
                    pipeline.depthWrite = true;
                    pipeline.depthCompare = DepthCompareOp::Always;
                    pipeline.blending = false;
                    pipeline.debugName = "PathCompositePipeline";
                    m_Composite = Material::Create(shader, renderer.GetOrAddPipeline(pipeline), false, Opacity::Opaque);

                    auto compositePass = std::make_shared<RenderPass>();
                    compositePass->target = renderer.GetSceneFramebuffer();
                    compositePass->clearColor = true;
                    compositePass->clearDepth = true;
                    compositePass->allowResize = false;
                    compositePass->allowCulling = false;
                    compositePass->debugViewRole = DebugViewRole::Lighting;
                    renderer.AddRenderPass(compositePass, kCompositePass, {kPathTracePass});

                    ConfigureForwardPass(renderer, false, false);
                    SubmitCompositeCommand(renderer);
                }

                void Deactivate(Renderer& renderer) override
                {
                    ConfigureForwardPass(renderer, true, true);

                    for (const char* name : {kCompositePass, kPathTracePass, kGBufferPass})
                        if (renderer.HasRenderPass(name))
                            renderer.RemoveRenderPass(name);

                    if (m_GBuffer)
                    {
                        m_GBuffer->Destroy();
                        m_GBuffer.reset();
                    }
                    m_Composite.reset();
                    m_Tracer.reset();
                }

                void BeforeFrame(Renderer& renderer, const RenderSnapshot& snapshot) override
                {
                    // The sky box is routed away : what is left in the forward pass is lit by the raster
                    const std::shared_ptr<RenderPass> forward = renderer.GetRenderPass(kForwardPass);
                    const bool features = renderer.HasTransparentFeatures();
                    m_ForwardLit = features || snapshot.environment.fog.enabled || (forward && !forward->drawList.empty());
                    m_DepthRead = renderer.NeedsSceneDepth();

                    if (m_Tracer)
                        m_Tracer->Prepare(renderer, snapshot);
                }

                void OnPassesCleared(Renderer& renderer) override { SubmitCompositeCommand(renderer); }

                std::string Route(const std::string& requested, const DrawCommand& command) const override
                {
                    if (requested != kForwardPass)
                        return requested;

                    if (command.fullscreenTri)
                        return kCompositePass;

                    if (command.material && command.material->GetOpacity() != Opacity::Translucent)
                        return kGBufferPass;
                    return requested;
                }

                void RouteRemoval(const std::string& requested, std::vector<std::string>& passes) const override
                {
                    passes.push_back(requested);
                    if (requested == kForwardPass)
                    {
                        passes.push_back(kGBufferPass);
                        passes.push_back(kCompositePass);
                    }
                }

                void AdjustDependencies(std::unordered_map<std::string, std::vector<std::string>>& dependencies) const override
                {
                    // The reservoirs are reused along the motion vectors
                    dependencies[kPathTracePass].push_back(VelocityManager::kPassName);
                    dependencies[kForwardPass].push_back(kCompositePass);
                }

            private:

                void Trace(Renderer& renderer)
                {
                    const std::shared_ptr<VelocityManager>& velocity = renderer.GetVelocityManager();
                    m_Tracer->Trace(renderer, m_GBuffer, velocity ? velocity->GetTexture() : 0, velocity && velocity->IsHistoryValid());
                    if (std::shared_ptr<RenderPass> composite = renderer.GetRenderPass(kCompositePass))
                    {
                        composite->customSamplers["uResult"] = m_Tracer->GetResult();
                        composite->customSamplers["uDepth"] = m_GBuffer->GetDepthAttachment();
                    }
                }

                void SubmitCompositeCommand(Renderer& renderer)
                {
                    if (!m_Composite)
                        return;

                    DrawCommand command{};
                    command.mesh = renderer.GetUnitQuad();
                    command.material = m_Composite;
                    command.modelMatrix = glm::mat4(1.0f);
                    command.indexCount = 6;
                    command.vertexCount = 4;
                    command.objectID = 0;
                    renderer.AddOrUpdateCommands({command}, {kCompositePass}, false);
                }

                std::shared_ptr<Framebuffer> m_GBuffer;
                std::shared_ptr<Material> m_Composite;
                std::unique_ptr<Raytracing::PathTracer> m_Tracer;
                bool m_ForwardLit = true;
                bool m_DepthRead = true;
        };
    }

    void RegisterBuiltinRenderPipelines()
    {
        RenderPipelineRegistry& registry = RenderPipelineRegistry::Get();

        registry.RegisterType("forward+", "Forward+ : every mesh lit where it is drawn, the lights clustered, a depth sweep so that each pixel is shaded once",
            [](const nlohmann::json&) { return std::make_unique<ForwardPlusPipeline>(); });

        registry.RegisterType("deferred", "Deferred : the materials go to a G-buffer, one full screen pass lights it (with MSAA on, once per sample, so the edges are anti-aliased). Translucent geometry and the sky are forward",
            [](const nlohmann::json&) { return std::make_unique<DeferredPipeline>(); });

        registry.RegisterType("path-traced", "Path traced : the materials go to a G-buffer, a path tracer lights it (hardware ray tracing, Vulkan ; deferred without). Averages the frames while nothing moves. Translucent geometry and the sky are forward",
            [](const nlohmann::json&) { return std::make_unique<PathTracedPipeline>(); });
    }

}
