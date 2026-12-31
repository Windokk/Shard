#include <chrono>
#include "renderer.hpp"
#include "engine/plugins/manager.hpp"
#include "engine/renderer/rhi/instance_draw.hpp"
#include "engine/renderer/rhi/gpu_profiler.hpp"

#include "engine/world/engine.hpp"

#include "engine/renderer/rhi/material/material.hpp"
#include "engine/renderer/rhi/pipelines/pipeline.hpp"
#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh.hpp"
#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/resources/texture/texture_array.hpp"
#include "engine/renderer/features/lighting/shadow_manager.hpp"
#include "engine/renderer/features/lighting/probe_manager.hpp"
#include "engine/renderer/features/lighting/lightmap_manager.hpp"
#include "engine/renderer/features/lighting/ssao_manager.hpp"
#include "engine/renderer/features/lighting/ssr_manager.hpp"
#include "engine/renderer/features/screenspace/screen_space_service.hpp"
#include "engine/renderer/features/gi/rc_manager.hpp"
#include "engine/renderer/features/gi/rt_manager.hpp"
#include "engine/renderer/features/lighting/light_culling_manager.hpp"
#include "engine/renderer/features/temporal/velocity_manager.hpp"
#include "engine/renderer/features/temporal/taa_manager.hpp"
#include "engine/renderer/features/lighting/fog_manager.hpp"
#include "engine/renderer/features/lighting/subsurface_blur_manager.hpp"
#include "engine/renderer/features/lighting/transmission_manager.hpp"
#include "engine/assets/resources_manager.hpp"
#include "engine/renderer/frontend/render_asset_kinds.hpp"
#include "engine/core/diagnostics/profiler.hpp"
#include "engine/platform/hardware/system_info.hpp"
#include "engine/renderer/rhi/frustum.hpp"
#include <queue>
#include <unordered_set>
#include "engine/renderer/features/culling/occlusion_culling_manager.hpp"
#include <algorithm>
#include <map>
#include <glm/gtx/string_cast.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "engine/core/config/cvar.hpp"
#include "engine/assets/project/project.hpp"
#include "engine/renderer/frontend/pipelines/render_pipeline.hpp"
#include "engine/renderer/rhi/resources/texture/image_export.hpp"
#include <filesystem>
#include <fstream>

namespace Shard::Engine::Rendering{

    namespace {

        Core::CVar<bool> cvDepthPrepass("render.depth_prepass", true, "Lay the depth of the opaque geometry down first so every pixel is shaded once (see render.gpu)");
        Core::CVar<bool> cvInstanceCulling("render.instance_culling", true, "Cull the instances of a batch one by one on the GPU (frustum, fade distance)");
        Core::CVar<bool> cvInstanceLod("render.instance_lod", true, "Draw the distant instances of a batch with lower levels of detail of its mesh (needs render.instance_culling)");
        Core::CVar<float> cvInstanceLodBias("render.instance_lod_bias", 1.0f, "Above 1 the levels of detail of instances switch farther away, below 1 closer");
        Core::CVar<float> cvWind("render.wind", 1.0f, "Strength of the wind on the instance batches that sway (grass), 0 to 2 ; 0 stills them");
        Core::CVar<float> cvFoliageShadowRate("render.foliage_shadow_rate", 15.0f, "How many times a second the shadow maps are drawn again for foliage that sways");
        Core::CVar<bool> cvInstanceGrouping("render.instance_grouping", true, "Draw by one call the instance batches that share a mesh, materials and motion and stand near each other (needs render.instance_culling)");
        Core::CVar<bool> cvImpostors("render.impostors", true, "Draw the last level of detail of an instance batch that asks for it as a billboard baked from its mesh");
        Core::CVar<float> cvInstanceShadowLodBias("render.instance_shadow_lod_bias", 0.5f, "Multiplies render.instance_lod_bias in the shadow maps : below 1 the instances there drop to a coarser level of detail sooner than on screen");
        Core::CVar<float> cvInstanceShadowDistance("render.instance_shadow_distance", 0.0f, "Metres from the camera past which instance batches cast no shadow, 0 : as far as the shadow maps go (a batch may set a shorter distance of its own)");
        Core::CVar<float> cvFoliageShadowStep("render.foliage_shadow_step", 4.0f, "Metres the camera must move before foliage that fades or changes level of detail is drawn again in the shadow maps");
        Core::CVar<float> cvInstanceThinning("render.instance_thinning", 0.75f, "How much of the grass is left out at the far end of its fade distance, 0 to 0.9 ; what stays grows to cover for it");
        Core::CVar<float> cvFoliageLodBias("render.foliage_lod_bias", 0.5f, "Multiplies render.instance_lod_bias for swaying instance batches (grass) : below 1 their levels of detail switch closer");
        Core::CVar<bool> cvFoliageVelocity("render.velocity_foliage", false, "Draw swaying instance batches (grass) into the velocity pass too, which TAA and motion blur read");
        Core::CVar<bool> cvFoliageAO("render.ssao_foliage", false, "Draw swaying instance batches (grass) into the screen-space occlusion prepass too");
        Core::CVar<bool> cvFoliageLighting("render.foliage_lighting", true, "Light swaying instance batches (grass) without the specular of the environment, reflection probes and SSR");
        Core::CVar<float> cvWindDirection("render.wind_direction", 21.8f, "Horizontal way the wind blows, in degrees from +X towards +Z");
        Core::CVar<float> cvWindGust("render.wind_gust", 0.5f, "How much the wind rises and falls from place to place on the instance batches that sway, 0 (the same everywhere) to 1");
        Core::CVar<float> cvWindGustScale("render.wind_gust_scale", 90.0f, "Metres between two gusts of the wind");
        Core::CVar<bool> cvVelocity("render.velocity", false, "Produce the velocity map even when no render feature asks for it");
        Core::CVar<bool> cvShadowCache("render.shadow_cache", true, "Keep the shadow maps of a frame while nothing that casts into them changes ; off draws them every frame, to profile them");
        Core::CVar<bool> cvGpuTimers("render.gpu_timers", false, "Measure the GPU time of each render pass (see render.gpu)");

        // FNV-1a over raw bytes, only for change detection. A collision costs a stale frame.
        uint64_t HashBytes(uint64_t h, const void* data, size_t size)
        {
            const uint8_t* bytes = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < size; i++)
            {
                h ^= bytes[i];
                h *= 1099511628211ULL;
            }
            return h;
        }

        template<typename T>
        uint64_t HashValue(uint64_t h, const T& value)
        {
            return HashBytes(h, &value, sizeof(T));
        }

        uint64_t HashDrawList(const std::vector<DrawCommand>& list, const InstanceFrame& frame, float relaxation)
        {
            uint64_t h = 1469598103934665603ULL;
            h = HashValue(h, list.size());
            h = HashValue(h, Mesh::GetResidencyRevision());

            for (const DrawCommand& cmd : list)
            {
                h = HashValue(h, cmd.commandID);
                h = HashValue(h, cmd.indexOffset);
                h = HashValue(h, cmd.indexCount);
                h = HashValue(h, cmd.mesh.get());
                h = HashValue(h, cmd.material.get());
                h = HashValue(h, cmd.material ? cmd.material->GetRevision() : uint64_t(0));
                h = HashValue(h, cmd.modelMatrix);
                // A pose that moves must draw again what caches its output (the shadow maps)
                h = HashValue(h, cmd.skin ? cmd.skin->revision : uint64_t(0));
                h = HashValue(h, cmd.surface ? cmd.surface->revision : uint64_t(0));
                h = HashValue(h, cmd.instances ? cmd.instances->serial : uint64_t(0));
                h = HashValue(h, cmd.instances ? cmd.instances->impostorLevel : 0u);
                // instances that sway or fade move on their own : what caches its output (the shadow maps) follows
                if (cmd.instances)
                {
                    const InstanceMotion& motion = cmd.instances->set->motion;
                    if (motion.wind.x > 0.0f && frame.windScale > 0.0f)
                    {
                        const float rate = std::max(cvFoliageShadowRate.Get() / relaxation, 1.0f);
                        h = HashValue(h, std::floor(frame.time * rate));
                    }
                    if (motion.IsFoliage())
                        for (uint32_t i = 0; i < frame.interactorCount; ++i)
                            h = HashValue(h, glm::vec4(glm::floor(glm::vec3(frame.interactors[i]) * 4.0f), frame.interactors[i].w));
                    if (motion.fade.y > 0.0f || cmd.instances->lodCount > 1)
                    {
                        const float step = std::max(cvFoliageShadowStep.Get(), 0.01f) * relaxation;
                        h = HashValue(h, glm::floor(frame.eye / step));
                    }
                }
                h = HashValue(h, cmd.lightmapHandle);
                h = HashValue(h, cmd.lightmapScaleOffset);
                h = HashValue(h, cmd.lightmapTileHandles);
            }

            return h;
        }

        uint64_t HashPassState(const RenderPass& pass, uint64_t drawListHash)
        {
            uint64_t h = drawListHash;

            h = HashValue(h, pass.target.get());
            if (pass.target)
                h = HashValue(h, pass.target->GetDepthAttachment());
            h = HashValue(h, pass.customPipeline.get());

            for (const auto& [name, value] : pass.customUniforms)
            {
                h = HashBytes(h, name.data(), name.size());
                h = HashValue(h, value.index());
                std::visit([&h](const auto& v) { h = HashValue(h, v); }, value);
            }

            return h;
        }


        constexpr const char* kViewportResource = "ViewportColor";
        constexpr const char* kSceneResource = "SceneColor";
        constexpr const char* kResolvePassName = "SceneResolvePass";

        uint32_t BytesPerTexel(TextureInternalFormat format)
        {
            switch (format)
            {
                case TextureInternalFormat::RED:        return 1;
                case TextureInternalFormat::R16F:
                case TextureInternalFormat::R16:
                case TextureInternalFormat::RG:
                case TextureInternalFormat::Depth16:    return 2;
                case TextureInternalFormat::RGB:
                case TextureInternalFormat::RGB8:       return 3;
                case TextureInternalFormat::RG16F:
                case TextureInternalFormat::RGBA8:
                case TextureInternalFormat::RGBA:
                case TextureInternalFormat::Depth24Stencil8:
                case TextureInternalFormat::Depth24:
                case TextureInternalFormat::Depth32:
                case TextureInternalFormat::Depth32F:
                case TextureInternalFormat::R32F:
                case TextureInternalFormat::RGB9E5:     return 4;
                case TextureInternalFormat::RGB16F:     return 6;
                case TextureInternalFormat::RGBA16F:    return 8;
                case TextureInternalFormat::RGB32I:
                case TextureInternalFormat::RGB32F:     return 12;
                case TextureInternalFormat::RGBA32I:
                case TextureInternalFormat::RGBA32F:    return 16;
            }
            return 4;
        }

        uint32_t FramebufferBytesPerTexel(const FramebufferSpecifications& specs)
        {
            const uint32_t copies = specs.multisampled ? specs.samplesCount + 1 : 1;
            uint32_t bytes = 0;
            if (specs.hasColor)
                bytes += BytesPerTexel(specs.colorSpecs.internalFormat) * copies;
            if (specs.hasDepth)
                bytes += BytesPerTexel(specs.depthSpecs.internalFormat) * copies;
            return bytes;
        }
    }








    void Renderer::Init(std::shared_ptr<RendererSettings> initialSettings)
    {
        m_Settings = initialSettings;

        RegisterAssetKinds(*Core::GetEngine().GetResourcesManager());

        m_RendererAPI = RendererAPI::Create(initialSettings->api);
        if (!m_RendererAPI)
        {
            DEBUG_FATAL("The graphics backend could not be created (see the messages above).");
            return;
        }
        RendererAPI::SetCurrent(m_RendererAPI.get());
        m_RendererAPI->SetSceneBinding(this);

        if (!m_RendererAPI->SupportsBlockCompression())
        {
            DEBUG_WARNING("The GPU does not support BC4 / BC5 / BC7 textures : texture compression is off.");
            Core::CVarRegistry::Global().Execute("texture.compress false");
        }

        if (Debugging::Profiler* profiler = Debugging::Profiler::Active())
        {
            profiler->AddStatsProvider([this](Debugging::MinimalStatistics& stats)
            {
                stats.lights = m_PublishedLightCount;
                stats.cmds = GetDrawCallsCount();
                stats.primitives = GetPrimitivesCount();
                stats.vertices = GetVerticesCount();
            });
        }

        m_RendererAPI->ApplyDefaultState();
        ToggleMultisampling(initialSettings->multisampling);

        FramebufferSpecifications viewportSpecs;
        viewportSpecs.width = m_Settings->viewportWidth;
        viewportSpecs.height = m_Settings->viewportHeight;
        viewportSpecs.hasColor = true;
        viewportSpecs.hasDepth = true;
        viewportSpecs.multisampled = true;
        m_ViewportBuffer = Framebuffer::Create(viewportSpecs);

        FramebufferSpecifications sceneSpecs = viewportSpecs;
        sceneSpecs.colorSpecs.internalFormat = TextureInternalFormat::RGBA16F;
        m_SceneBuffer = Framebuffer::Create(sceneSpecs);

        FramebufferSpecifications postSpecs = sceneSpecs;
        postSpecs.multisampled = false;
        postSpecs.hasDepth = false;
        for(std::shared_ptr<Framebuffer>& buffer : m_PostBuffers)
            buffer = Framebuffer::Create(postSpecs);

        struct BasicVertex {
            glm::vec3 position;
            glm::vec2 texCoord;
        };

        VertexLayout basicVertexLayout{
            {{"aPos",       ShaderDataType::Vec3, 0, offsetof(BasicVertex, position)},
            {"aTexCoord", ShaderDataType::Vec2, 1, offsetof(BasicVertex, texCoord)}},
            sizeof(BasicVertex)
        };
        std::vector<BasicVertex> cubeVertices = {
            {{-0.5f,-0.5f, 0.5f}, {0.0f,0.0f}},
            {{ 0.5f,-0.5f, 0.5f}, {1.0f,0.0f}},
            {{ 0.5f, 0.5f, 0.5f}, {1.0f,1.0f}},
            {{-0.5f, 0.5f, 0.5f}, {0.0f,1.0f}},

            {{ 0.5f,-0.5f,-0.5f}, {0.0f,0.0f}},
            {{-0.5f,-0.5f,-0.5f}, {1.0f,0.0f}},
            {{-0.5f, 0.5f,-0.5f}, {1.0f,1.0f}},
            {{ 0.5f, 0.5f,-0.5f}, {0.0f,1.0f}},

            {{-0.5f,-0.5f,-0.5f}, {0.0f,0.0f}},
            {{-0.5f,-0.5f, 0.5f}, {1.0f,0.0f}},
            {{-0.5f, 0.5f, 0.5f}, {1.0f,1.0f}},
            {{-0.5f, 0.5f,-0.5f}, {0.0f,1.0f}},

            {{ 0.5f,-0.5f, 0.5f}, {0.0f,0.0f}},
            {{ 0.5f,-0.5f,-0.5f}, {1.0f,0.0f}},
            {{ 0.5f, 0.5f,-0.5f}, {1.0f,1.0f}},
            {{ 0.5f, 0.5f, 0.5f}, {0.0f,1.0f}},

            {{-0.5f, 0.5f, 0.5f}, {0.0f,0.0f}},
            {{ 0.5f, 0.5f, 0.5f}, {1.0f,0.0f}},
            {{ 0.5f, 0.5f,-0.5f}, {1.0f,1.0f}},
            {{-0.5f, 0.5f,-0.5f}, {0.0f,1.0f}},

            {{-0.5f,-0.5f,-0.5f}, {0.0f,0.0f}},
            {{ 0.5f,-0.5f,-0.5f}, {1.0f,0.0f}},
            {{ 0.5f,-0.5f, 0.5f}, {1.0f,1.0f}},
            {{-0.5f,-0.5f, 0.5f}, {0.0f,1.0f}}
        };
        std::vector<uint32_t> cubeIndices = {
            0,1,2, 2,3,0,
            4,5,6, 6,7,4,
            8,9,10, 10,11,8,
            12,13,14, 14,15,12,
            16,17,18, 18,19,16,
            20,21,22, 22,23,20
        };
        m_UnitCube = Mesh::Create();
        std::vector<uint8_t> cubeVertexBuffer;
        cubeVertexBuffer.resize(cubeVertices.size() * sizeof(BasicVertex));
        memcpy(cubeVertexBuffer.data(), cubeVertices.data(), cubeVertexBuffer.size());
        m_UnitCube->Create(cubeVertexBuffer, cubeIndices, basicVertexLayout);

        std::vector<BasicVertex> quadVertices = {
            {{-1.0f,  1.0f, 0.0f}, {0.0f, 1.0f}},
            {{-1.0f, -1.0f, 0.0f}, {0.0f, 0.0f}},
            {{ 1.0f, -1.0f, 0.0f}, {1.0f, 0.0f}},
            {{ 1.0f,  1.0f, 0.0f}, {1.0f, 1.0f}}
        };
        std::vector<uint32_t> quadIndices = {
            0, 1, 2,
            2, 3, 0
        };
        m_UnitQuad = Mesh::Create();
        std::vector<uint8_t> quadVertexBuffer;
        quadVertexBuffer.resize(quadVertices.size() * sizeof(BasicVertex));
        memcpy(quadVertexBuffer.data(), quadVertices.data(), quadVertexBuffer.size());
        m_UnitQuad->Create(quadVertexBuffer, quadIndices, basicVertexLayout);

        m_LightManager = std::make_shared<LightManager>();
        m_ShadowManager = std::make_shared<ShadowManager>();
        m_ShadowManager->Init(1024, 1024, 2048);
        m_ProbeManager = std::make_shared<ProbeManager>();
        m_LightmapManager = std::make_shared<LightmapManager>();
        m_LightmapBaker = MakeLightmapBaker(m_LightmapManager);
        m_ProbeBaker = MakeProbeBaker(m_ProbeManager);

        std::shared_ptr<RenderPass> forwardPass = std::make_shared<RenderPass>();
        forwardPass->target = m_SceneBuffer;
        forwardPass->clearColor = true;
        forwardPass->clearDepth = true;
        forwardPass->overridePipeline = false;
        forwardPass->depthPrepass = true;
        forwardPass->debugViewRole = DebugViewRole::Forward;
        AddRenderPass(forwardPass, "ForwardPass", {});
        m_RendererAPI->SetClearColor(0,0,0,1);

        // Draws on the scene target after the opaque geometry, for render features (see RenderFeature::TransparentPass). Nothing is drawn, and nothing is begun, while its list is empty.
        std::shared_ptr<RenderPass> transparentPass = std::make_shared<RenderPass>();
        transparentPass->target = m_SceneBuffer;
        transparentPass->clearColor = false;
        transparentPass->clearDepth = false;
        transparentPass->overridePipeline = false;
        AddRenderPass(transparentPass, kTransparentPassName, {"ForwardPass"});

        std::shared_ptr<RenderPass> resolvePass = std::make_shared<RenderPass>();
        resolvePass->target = m_ViewportBuffer;
        resolvePass->clearColor = false;
        resolvePass->clearDepth = false;
        resolvePass->allowResize = false;
        resolvePass->graphSideEffects = true;
        AddRenderPass(resolvePass, kResolvePassName, {"ForwardPass", kTransparentPassName});

        m_SSAOManager = std::make_shared<SSAOManager>();
        m_SSAOManager->Init(this, m_Settings->viewportWidth, m_Settings->viewportHeight);
        // The transparent pass hands out the prepass depth, so the prepass runs first
        AddDependencyToPass(kTransparentPassName, "SSAODepthNormalPass");

        m_ScreenSpace = std::make_shared<ScreenSpaceService>();
        m_ScreenSpace->Init(this);

        m_SSRManager = std::make_shared<SSRManager>();
        m_SSRManager->Init(this, m_ScreenSpace.get());

        m_RCManager = std::make_shared<RCManager>();
        m_RCManager->Init(this, m_ProbeManager);
        m_SSRManager->SetMissTracer(m_RCManager.get());

        m_LightCullingManager = std::make_shared<LightCullingManager>();
        m_LightCullingManager->Init(this);

        m_VelocityManager = std::make_shared<VelocityManager>();
        m_VelocityManager->Init(this, m_Settings->viewportWidth, m_Settings->viewportHeight);

        m_RTManager = std::make_shared<RTManager>();
        m_RTManager->Init(this, m_ProbeManager, m_VelocityManager);

        m_TaaManager = std::make_shared<TaaManager>();
        m_TaaManager->Init(this, m_Settings->viewportWidth, m_Settings->viewportHeight);
        m_TransmissionManager = std::make_shared<TransmissionManager>();
        m_TransmissionManager->Init(this);

        m_FogManager = std::make_shared<FogManager>();
        m_FogManager->Init(this, m_Settings->viewportWidth, m_Settings->viewportHeight);
        m_SubsurfaceBlur = std::make_shared<SubsurfaceBlurManager>();
        m_SubsurfaceBlur->Init(this, m_Settings->viewportWidth, m_Settings->viewportHeight);

        m_OcclusionCulling = std::make_shared<OcclusionCullingManager>();
        m_OcclusionCulling->Init(this, m_ScreenSpace.get());

        m_InstanceCulling = std::make_shared<InstanceCullingManager>();
        m_InstanceCulling->Init(this);

        m_BillboardRenderer.Init(this);
        m_SpriteRenderer.Init(this);

        RegisterBuiltinRenderPipelines();
        RegisterBuiltinGIModels();
        {
            RenderPipelineRegistry& registry = RenderPipelineRegistry::Get();
            registry.ScanDirectory((Core::GetEngine().GetFileManager()->GetEngineResRoot() / "pipelines").GetNativePath());
            if (Core::GetEngine().GetCurrentProject())
                registry.ScanDirectory((Core::GetEngine().GetCurrentProject()->GetProjectResourcesPath() / "pipelines").GetNativePath());
        }
        ActivatePipeline(m_RequestedPipeline);

        ConnectPluginExtensions();

        m_ImmediateRenderer.Init(this);
        m_Impostors.Init(this, &m_ImmediateRenderer);
        m_ThumbnailService.Init(this);

        Material::PreloadDefaultTextures();
    }

    std::string Renderer::GraphResourceName(const std::shared_ptr<Framebuffer>& target) const
    {
        if (!target)
            return {};
        if (target == m_ViewportBuffer)
            return kViewportResource;
        if (target == m_SceneBuffer)
            return kSceneResource;

        for (const std::string& name : m_PassInsertionOrder)
        {
            auto it = m_RenderPasses.find(name);
            if (it != m_RenderPasses.end() && it->second->target == target)
                return name + ".target";
        }

        return {};
    }

    uint64_t Renderer::ComputeGraphSignature() const
    {
        uint64_t h = 1469598103934665603ULL;
        for (const std::string& name : m_PassInsertionOrder)
        {
            auto it = m_RenderPasses.find(name);
            if (it == m_RenderPasses.end())
                continue;

            h = HashValue(h, it->second.get());
            h = HashValue(h, it->second->enabled);
        }
        return h;
    }

    void Renderer::BuildExecutionOrder()
    {
        m_ExecutionOrder.clear();
        m_ExecutionBarriers.clear();
        m_Graph.Clear();

        std::unordered_set<std::string> resourcesDeclared;

        auto declareTarget = [&](const std::shared_ptr<Framebuffer>& target, bool persistent)
        {
            const std::string name = GraphResourceName(target);
            if (name.empty())
                return name;

            if (resourcesDeclared.insert(name).second)
            {
                const FramebufferSpecifications& specs = target->GetSpecifications();

                GraphResourceDesc desc;
                desc.name = name;
                // Presenter reads the viewport and an uncached shadow map keeps its content across frames, so neither may alias memory.
                desc.imported = persistent || name == kViewportResource;
                desc.width = specs.width;
                desc.height = specs.height;
                desc.bytesPerTexel = FramebufferBytesPerTexel(specs);
                m_Graph.DeclareResource(desc);
            }
            return name;
        };

        std::unordered_map<std::string, std::vector<std::string>> dependencies = m_RenderPassDependencies;
        if (m_ActivePipeline)
            m_ActivePipeline->AdjustDependencies(dependencies);

        for (const std::string& name : m_PassInsertionOrder)
        {
            auto passIt = m_RenderPasses.find(name);
            if (passIt == m_RenderPasses.end())
                continue;

            const std::shared_ptr<RenderPass>& pass = passIt->second;

            GraphPassDesc desc;
            desc.name = name;
            desc.enabled = pass->enabled;
            desc.sideEffects = pass->graphSideEffects;

            auto depsIt = dependencies.find(name);
            if (depsIt != dependencies.end())
                desc.after = depsIt->second;

            std::unordered_set<std::string> touched;
            const std::string written = declareTarget(pass->target, pass->cacheOutput);
            if (!written.empty())
            {
                const bool hasColor = !pass->target || pass->target->GetSpecifications().hasColor;
                desc.accesses.push_back({written, hasColor ? ResourceUsage::ColorTarget : ResourceUsage::DepthTarget});
                touched.insert(written);
            }

            for (const PassAccess& access : pass->graphAccesses)
            {
                desc.accesses.push_back(access);
                touched.insert(access.resource);
            }

            for (const std::string& dependency : desc.after)
            {
                auto dependencyIt = m_RenderPasses.find(dependency);
                if (dependencyIt == m_RenderPasses.end())
                    continue;

                const std::string produced = declareTarget(dependencyIt->second->target, dependencyIt->second->cacheOutput);
                if (!produced.empty() && touched.insert(produced).second)
                    desc.accesses.push_back({produced, ResourceUsage::ShaderRead});
            }

            m_Graph.AddPass(desc);
        }

        m_GraphSignature = ComputeGraphSignature();
        CompiledGraph compiled = m_Graph.Compile();

        if (!compiled.valid)
        {
            DEBUG_ERROR("RenderPass cycle detected! " + compiled.error);
            return;
        }

        for (int index : compiled.order)
        {
            m_ExecutionOrder.push_back(compiled.passes[index].name);
            m_ExecutionBarriers.push_back(compiled.passes[index].memoryBarrierBefore);
        }

        {
            std::lock_guard<std::mutex> lock(m_GraphMutex);
            m_GraphText = RenderGraph::ToText(compiled, m_Graph);
            m_GraphDot = RenderGraph::ToDot(compiled, m_Graph);
        }

        m_CompiledGraph = std::move(compiled);
    }

    void Renderer::Render()
    {
        m_FrameLease = m_SnapshotBuffer.Acquire();

        {
            std::lock_guard<std::mutex> lock(m_DebugViewMutex);
            m_DebugView = m_PendingDebugView;
            m_DebugView.lightingTerms = m_LightingTerms.load(std::memory_order_relaxed);
        }

        GpuProfiler* gpu = nullptr;
        {
            SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::FrameSetup);
            m_RendererAPI->BeginFrame();

            gpu = m_RendererAPI->GetGpuProfiler();
            if (gpu)
            {
                gpu->SetEnabled(cvGpuTimers.Get() || (m_RCManager && m_RCManager->NeedsGpuTimers()));
                gpu->BeginFrame();
            }
        }
        {
            GpuScope frameScope(gpu, "Frame");
            {
                GpuScope scope(gpu, "Managers");
                BeginFrame();
            }
            DrawFrame();
            EndFrame();
        }
        {
            SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::FrameSetup);
            if (gpu)
                gpu->EndFrame();

            m_RendererAPI->EndFrame();
        }

        m_FrameLease = {};
    }

    void Renderer::Shutdown()
    {
        // Features hold plugin code, release them before plugins unload.
        DisconnectPluginExtensions();

        // Scene builds run on the job system, which is destroyed right after the renderer shuts down.
        if(m_ProbeManager)
            m_ProbeManager->WaitForSceneBuilds();
        if(m_LightmapManager)
            m_LightmapManager->WaitForJobs();
        m_ThumbnailService.Shutdown();
        m_Impostors.Shutdown();
        m_ImmediateRenderer.Shutdown();
        m_TiledSurfaces.Shutdown(*this);
        m_ViewportBuffer->Destroy();
        m_SceneBuffer->Destroy();
        m_DisplayBuffer.reset();
        m_EnlargeMaterial.reset();
        m_DepthEnlargeMaterial.reset();
        m_DepthEnlargePass.reset();
        m_FullscreenPasses.clear();
        for(const std::shared_ptr<Framebuffer>& buffer : m_PostBuffers)
            if(buffer)
                buffer->Destroy();
        m_LightManager->Clear();
        if(m_RendererAPI)
        {
            m_RendererAPI->ShutdownRayReconstruction();
            m_RendererAPI->PersistCaches();
        }
    }

    void Renderer::ClearPassesContent()
    {
        SHARD_FORWARD_TO_GRAPHICS_THREAD(ClearPassesContent())

        for(auto& [name, pass] : m_RenderPasses){
            pass->drawList.clear();
            pass->drawCommandsLookup.clear();
        }
        m_ContentEpoch.fetch_add(1, std::memory_order_release);

        shadowDrawCommandsLookup.clear();
        shadowDrawList.clear();

        m_SyncedMeshes.clear();
        m_InstanceGrouping.Clear();
        m_SyncedSkyMaterial = nullptr;

        m_CommandRefCount.clear();
        m_VerticesCount = 0;
        m_PrimitivesCount = 0;
        m_DrawCallsCount = 0;

        if(m_SSAOManager)
            m_SSAOManager->SubmitFullscreenCommands(this);

        if(m_VelocityManager)
            m_VelocityManager->SubmitFullscreenCommands(this);

        if(m_ActivePipeline)
            m_ActivePipeline->OnPassesCleared(*this);

        for(const std::shared_ptr<RenderFeature>& feature : m_Features)
            feature->OnPassesCleared(*this);
    }

    uint64_t Renderer::GenerateSortKey(const DrawCommand& cmd, const uint32_t submeshID)
    {
        uint64_t key = 0;

        uint64_t pipelineID = (uint64_t)cmd.material->GetPipeline().get();
        uint64_t materialID = cmd.material->GetAssetID().GetAsInt();
        uint64_t meshID     = cmd.mesh->GetAssetID().GetAsInt();

        pipelineID = (pipelineID >> 4) & 0xFFFF;
        materialID = (materialID >> 4) & 0xFFFF;
        meshID     = (meshID >> 4) & 0xFFFF;

        key |= (pipelineID << 48);
        key |= (materialID << 32);
        key |= (meshID << 16);
        key |= ((cmd.modelID + submeshID) & 0xFFFF);

        return key;
    }

    std::shared_ptr<Pipeline> Renderer::GetOrAddPipeline(const PipelineSpecifications& specs)
    {
        std::lock_guard<std::mutex> lock(m_PipelineMutex);
        auto [it, inserted] = m_Pipelines.try_emplace(specs, nullptr);

        if (inserted)
        {
            // Prune pipelines only the cache still holds, or they keep stale shaders alive forever.
            PruneUnusedPipelines(m_Pipelines);
            it->second = Pipeline::Create(specs);
        }

        return it->second;
    }

    std::shared_ptr<ComputePipeline> Renderer::GetOrAddComputePipeline(const ComputePipelineSpecifications& specs)
    {
        std::lock_guard<std::mutex> lock(m_PipelineMutex);
        auto [it, inserted] = m_ComputePipelines.try_emplace(specs, nullptr);

        if (inserted)
        {
            PruneUnusedPipelines(m_ComputePipelines);
            it->second = ComputePipeline::Create(specs);
        }

        return it->second;
    }

    void Renderer::DispatchCompute(const std::shared_ptr<ComputePipeline> pipeline, uint32_t groupsX, uint32_t groupsY, uint32_t groupsZ, MemoryBarrierBit barriersAfter)
    {
        DebugScope marker(m_RendererAPI.get(), pipeline && !pipeline->GetSpecifications().debugName.empty() ? pipeline->GetSpecifications().debugName.c_str() : "Compute");
        m_RendererAPI->ExecuteComputeDispatch(pipeline, groupsX, groupsY, groupsZ);

        if (barriersAfter != MemoryBarrierBit::None)
            m_RendererAPI->MemoryBarrier(barriersAfter);
    }

    void Renderer::DispatchComputeIndirect(const std::shared_ptr<ComputePipeline> pipeline, const std::shared_ptr<StorageBuffer>& arguments, uint32_t offset, MemoryBarrierBit barriersAfter)
    {
        SHARD_FORWARD_TO_GRAPHICS_THREAD(DispatchComputeIndirect(pipeline, arguments, offset, barriersAfter))

        if (!pipeline || !arguments || (offset % 4) != 0 || uint64_t(offset) + 3 * sizeof(uint32_t) > arguments->GetSize())
            return;

        DebugScope marker(m_RendererAPI.get(), !pipeline->GetSpecifications().debugName.empty() ? pipeline->GetSpecifications().debugName.c_str() : "Compute (indirect)");
        m_RendererAPI->ExecuteComputeDispatchIndirect(pipeline, arguments->GetHandle(), offset);

        if (barriersAfter != MemoryBarrierBit::None)
            m_RendererAPI->MemoryBarrier(barriersAfter);
    }

    void Renderer::ReorderDrawList()
    {
        auto sortAndReindex = [](std::vector<DrawCommand>& drawList, std::unordered_map<uint64_t, size_t>& lookup)
        {
            auto byKey = [](const DrawCommand& a, const DrawCommand& b){ return a.sortKey < b.sortKey; };

            if (!std::is_sorted(drawList.begin(), drawList.end(), byKey))
                std::sort(drawList.begin(), drawList.end(), byKey);

            for (size_t i = 0; i < drawList.size(); i++)
                lookup[drawList[i].commandID] = i;
        };

        for (auto& [name, pass] : m_RenderPasses)
        {
            if (!pass->externalDrawList)
                sortAndReindex(pass->drawList, pass->drawCommandsLookup);
        }

        sortAndReindex(shadowDrawList, shadowDrawCommandsLookup);
    }

    void Renderer::AddOrUpdateCommands(const std::vector<DrawCommand>& commands, const std::vector<std::string>& passes, bool addToShadowDrawList)
    {
        if (!RenderThread::Get().IsGraphicsThread())
        {
            RenderThread::Get().Post([this, commands, passes, addToShadowDrawList] { AddOrUpdateCommands(commands, passes, addToShadowDrawList); });
            return;
        }

        uint32_t newDrawCallsCount = 0;

        for(const auto& requestedPass : passes){
            auto requested = m_RenderPasses.find(requestedPass);

            if(requested != m_RenderPasses.end()){
                for(size_t submeshID = 0; submeshID < commands.size(); submeshID++)
                {
                    auto cmd = commands[submeshID];
                    if(cmd.instanceBillboard && requestedPass != "ForwardPass")
                        continue;       // a baked billboard has no depth, normals or shadow of its own to give

                    const std::string passName = m_ActivePipeline ? m_ActivePipeline->Route(requestedPass, cmd) : requestedPass;
                    auto pass = passName == requestedPass ? requested : m_RenderPasses.find(passName);
                    if(pass == m_RenderPasses.end())
                        continue;
                    
                    if(!cmd.fullscreenTri && cmd.mesh)
                    {
                        cmd.commandID = MakeCommandID(cmd.mesh->GetAssetID().GetAsInt(), cmd.modelID, submeshID);
                        cmd.sortKey = GenerateSortKey(cmd, submeshID);
                    }

                    auto it = pass->second->drawCommandsLookup.find(cmd.commandID);

                    if (it != pass->second->drawCommandsLookup.end())
                    {
                        pass->second->drawList[it->second] = cmd;
                    }
                    else
                    {
                        auto& refCount = m_CommandRefCount[cmd.commandID];

                        if (refCount == 0)
                        {
                            switch(cmd.material->GetPipeline()->GetSpecifications().topology){
                                case PrimitiveTopology::Points:
                                    m_PrimitivesCount += cmd.indexCount;
                                    break;
                                case PrimitiveTopology::Lines:
                                    m_PrimitivesCount += cmd.indexCount / 2;
                                    break;
                                case PrimitiveTopology::LineStrip:
                                    m_PrimitivesCount += (cmd.indexCount >= 2) ? cmd.indexCount - 1 : 0;
                                    break;
                                case PrimitiveTopology::TriangleFan:
                                    m_PrimitivesCount += (cmd.indexCount >= 3) ? cmd.indexCount - 2 : 0;
                                    break;
                                case PrimitiveTopology::Triangles:
                                    m_PrimitivesCount += cmd.indexCount / 3;
                                    break;
                                case PrimitiveTopology::TriangleStrip:
                                    m_PrimitivesCount += (cmd.indexCount >= 3) ? cmd.indexCount - 2 : 0;
                                    break;
                            }

                            m_VerticesCount += cmd.vertexCount;
                        }

                        refCount++;

                        pass->second->drawCommandsLookup[cmd.commandID] = pass->second->drawList.size();
                        pass->second->drawList.push_back(cmd);
                        newDrawCallsCount++;
                    }
                }

            }
            else{
                DEBUG_WARNING("Tried adding a draw command to a non-registered draw pass. Always register the pass before the draw commands ! passName : ", requestedPass);
            }
        }
        m_DrawCallsCount += newDrawCallsCount;

        if(addToShadowDrawList)
        {
            for(size_t submeshID = 0; submeshID < commands.size(); submeshID++)
            {
                auto cmd = commands[submeshID];
                
                if(!cmd.fullscreenTri && !cmd.instanceBillboard)
                {
                    cmd.commandID = MakeCommandID(cmd.mesh->GetAssetID().GetAsInt(), cmd.modelID, submeshID);
                    cmd.sortKey = GenerateSortKey(cmd, submeshID);


                    auto it = shadowDrawCommandsLookup.find(cmd.commandID);

                    if (it != shadowDrawCommandsLookup.end())
                    {
                        shadowDrawList[it->second] = cmd;
                    }
                    else
                    {
                        shadowDrawCommandsLookup[cmd.commandID] = shadowDrawList.size();
                        shadowDrawList.push_back(cmd);
                    }
                }
            }
        }
    }

    void Renderer::RemoveCommands(const std::vector<uint64_t> commandIDs, const std::vector<std::string>& passes, bool removeFromShadowDrawList)
    {
        if (!RenderThread::Get().IsGraphicsThread())
        {
            RenderThread::Get().Post([this, commandIDs, passes, removeFromShadowDrawList] { RemoveCommands(commandIDs, passes, removeFromShadowDrawList); });
            return;
        }

        size_t removedCount = 0;

        std::vector<std::string> removalPasses;
        for(const std::string& requestedPass : passes){
            if(m_ActivePipeline)
                m_ActivePipeline->RouteRemoval(requestedPass, removalPasses);
            else
                removalPasses.push_back(requestedPass);
        }

        for(auto passName : removalPasses){

            auto pass = m_RenderPasses.find(passName);

            if(pass != m_RenderPasses.end()){
                for(uint64_t id : commandIDs)
                {
                    auto it = pass->second->drawCommandsLookup.find(id);
                    if (it == pass->second->drawCommandsLookup.end())
                        continue;

                    size_t index = it->second;
                    size_t lastIndex = pass->second->drawList.size() - 1;

                    DrawCommand removedCmd = pass->second->drawList[index];

                    if (index != lastIndex)
                    {
                        pass->second->drawList[index] = pass->second->drawList[lastIndex];
                        pass->second->drawCommandsLookup[pass->second->drawList[index].commandID] = index;
                    }

                    auto refIt = m_CommandRefCount.find(id);
                    if (refIt != m_CommandRefCount.end())
                    {
                        refIt->second--;

                        if (refIt->second == 0)
                        {
                            const DrawCommand& cmd = removedCmd;

                            switch(cmd.material->GetPipeline()->GetSpecifications().topology){
                                case PrimitiveTopology::Points:
                                    m_PrimitivesCount -= cmd.indexCount;
                                    break;
                                case PrimitiveTopology::Lines:
                                    m_PrimitivesCount -= cmd.indexCount / 2;
                                    break;
                                case PrimitiveTopology::LineStrip:
                                    m_PrimitivesCount -= (cmd.indexCount >= 2) ? cmd.indexCount - 1 : 0;
                                    break;
                                case PrimitiveTopology::TriangleFan:
                                    m_PrimitivesCount -= (cmd.indexCount >= 3) ? cmd.indexCount - 2 : 0;
                                    break;
                                case PrimitiveTopology::Triangles:
                                    m_PrimitivesCount -= cmd.indexCount / 3;
                                    break;
                                case PrimitiveTopology::TriangleStrip:
                                    m_PrimitivesCount -= (cmd.indexCount >= 3) ? cmd.indexCount - 2 : 0;
                                    break;
                            }

                            m_VerticesCount -= cmd.vertexCount;

                            m_CommandRefCount.erase(refIt);
                        }
                    }

                    pass->second->drawList.pop_back();
                    pass->second->drawCommandsLookup.erase(it);

                    removedCount++;

                }
            }
            else{
                DEBUG_WARNING("Tried removing a draw command to a non-registered draw pass. Always register the pass before removing the draw commands : passName : ", passName);
            }

        }

        m_DrawCallsCount = (removedCount > m_DrawCallsCount) ? 0 : (m_DrawCallsCount - (uint32_t)removedCount);

        if(removeFromShadowDrawList)
        {
            for(uint64_t id : commandIDs)
                {
                    auto it = shadowDrawCommandsLookup.find(id);
                    if (it == shadowDrawCommandsLookup.end())
                        continue;

                    size_t index = it->second;
                    size_t lastIndex = shadowDrawList.size() - 1;

                    if (index != lastIndex)
                    {
                        shadowDrawList[index] = shadowDrawList[lastIndex];
                        shadowDrawCommandsLookup[shadowDrawList[index].commandID] = index;
                    }

                    shadowDrawList.pop_back();
                    shadowDrawCommandsLookup.erase(it);
                }
        }
    }

    void Renderer::AddRenderPass(const std::shared_ptr<RenderPass> pass, const std::string& name, const std::vector<std::string>& dependencies)
    {
        SHARD_FORWARD_TO_GRAPHICS_THREAD(AddRenderPass(pass, name, dependencies))

        if (!pass)
        {
            DEBUG_ERROR("Trying to add null RenderPass: " + name);
            return;
        }

        if(m_RenderPasses.find(name) == m_RenderPasses.end()){
            m_PassInsertionOrder.push_back(name);
        }

        m_RenderPasses[name] = pass;

        m_RenderPassDependencies[name] = dependencies;

        m_NeedExecutionOrderRebuild = true;
    }

    void Renderer::RemoveRenderPass(const std::string &name)
    {
        SHARD_FORWARD_TO_GRAPHICS_THREAD(RemoveRenderPass(name))

        auto it = m_RenderPasses.find(name);

        if(it != m_RenderPasses.end()){
            m_RenderPasses.erase(name);
            m_PassInsertionOrder.erase(std::remove(m_PassInsertionOrder.begin(), m_PassInsertionOrder.end(), name), m_PassInsertionOrder.end());
        }
        else{
            DEBUG_ERROR("Tried removing non-registered render pass");
        }

        for(auto& r : m_RenderPasses)
        {
            RemoveDependencyFromPass(r.first, name);
        }
        
        m_NeedExecutionOrderRebuild = true;
    }

    void Renderer::AddDependencyToPass(const std::string& passName, const std::string& dependencyName)
    {
        SHARD_FORWARD_TO_GRAPHICS_THREAD(AddDependencyToPass(passName, dependencyName))

        auto passIt = m_RenderPasses.find(passName);
        if (passIt == m_RenderPasses.end())
        {
            DEBUG_ERROR("Tried adding dependency to non-existent pass: " + passName);
            return;
        }

        m_RenderPassDependencies[passName].push_back(dependencyName);
        m_NeedExecutionOrderRebuild = true;
    }

    void Renderer::RemoveDependencyFromPass(const std::string& passName, const std::string& dependencyName)
    {
        SHARD_FORWARD_TO_GRAPHICS_THREAD(RemoveDependencyFromPass(passName, dependencyName))

        auto passIt = m_RenderPasses.find(passName);
        if (passIt == m_RenderPasses.end())
        {
            DEBUG_ERROR("Tried removing dependency from non-existent pass: " + passName);
            return;
        }

        for(size_t i = 0; i < m_RenderPassDependencies[passName].size(); i++){
            if(m_RenderPassDependencies[passName][i] == dependencyName)
            {
                m_RenderPassDependencies[passName].erase(m_RenderPassDependencies[passName].begin() + i);
            }
        }
        m_NeedExecutionOrderRebuild = true;
    }

    void Renderer::RescaleFramebuffers(int newWidth, int newHeight)
    {
        SHARD_FORWARD_TO_GRAPHICS_THREAD(RescaleFramebuffers(newWidth, newHeight))


        for(const auto& buffer : {m_ViewportBuffer, m_PostBuffers[0], m_PostBuffers[1], m_DisplayBuffer}){
            if(buffer && (buffer->GetWidth() != uint32_t(newWidth) || buffer->GetHeight() != uint32_t(newHeight)))
                buffer->Resize(newWidth, newHeight);
        }

        ResizeScene(SceneSizeFor(glm::ivec2(newWidth, newHeight)));

        if(onViewportResized)
            onViewportResized(newWidth, newHeight);
    }

    glm::ivec2 Renderer::SceneSizeFor(const glm::ivec2& display) const
    {
        const float scale = m_ActivePipeline ? std::clamp(m_ActivePipeline->RenderScale(), 0.25f, 1.0f) : 1.0f;
        return glm::max(glm::ivec2(glm::round(glm::vec2(display) * scale)), glm::ivec2(1));
    }

    void Renderer::ResizeScene(const glm::ivec2& size)
    {
        // The passes drawn over the finished picture (sprites, billboards) target the viewport, which keeps the display's size
        const glm::ivec2 display = GetViewportSize();
        for(const auto& renderPass : m_RenderPasses){
            const std::shared_ptr<Framebuffer>& target = renderPass.second->target;
            const glm::ivec2 wanted = renderPass.second->displaySized ? display : size;
            // Resizing makes a target anew, its contents with it : only those of another size
            if(renderPass.second->allowResize && target && target != m_ViewportBuffer
                && (target->GetWidth() != uint32_t(wanted.x) || target->GetHeight() != uint32_t(wanted.y))){
                target->Resize(wanted.x, wanted.y);
            }
        }

        const std::shared_ptr<Framebuffer> velocity = m_VelocityManager ? m_VelocityManager->GetFramebuffer() : nullptr;
        for(const auto& buffer : {m_SceneBuffer, velocity}){
            if(buffer && (buffer->GetWidth() != uint32_t(size.x) || buffer->GetHeight() != uint32_t(size.y)))
                buffer->Resize(size.x, size.y);
        }

        if(m_SSAOManager)
            m_SSAOManager->RefreshSamplers(this);
    }

    void Renderer::ToggleMultisampling(const bool on)
    {
        SHARD_FORWARD_TO_GRAPHICS_THREAD(ToggleMultisampling(on))

        m_MultisamplingEnabled = on;
        m_RendererAPI->ToggleMultisampling(on);
    }

    void Renderer::SetMultisampleCount(uint32_t samples)
    {
        SHARD_FORWARD_TO_GRAPHICS_THREAD(SetMultisampleCount(samples))

        const bool wasMultisampled = m_SceneBuffer && m_SceneBuffer->GetSpecifications().multisampled && m_SceneBuffer->GetSpecifications().samplesCount > 1;

        for(const auto& buffer : {m_ViewportBuffer, m_SceneBuffer})
            if(buffer)
                buffer->SetSamplesCount(samples);

        const bool isMultisampled = m_SceneBuffer && m_SceneBuffer->GetSpecifications().multisampled && m_SceneBuffer->GetSpecifications().samplesCount > 1;
        if(m_ActivePipeline && wasMultisampled != isMultisampled)
            ActivatePipeline(std::string(m_ActivePipelineName));
    }

    void Renderer::SetShadowSettings(const Projects::ShadowSettings& settings)
    {
        SHARD_FORWARD_TO_GRAPHICS_THREAD(SetShadowSettings(settings))

        m_ShadowManager->Configure(settings);
    }

    std::string Renderer::DumpFrame(const std::string& directory)
    {
        return OnGraphicsThread([&]() -> std::string {
            std::error_code ec;
            std::filesystem::create_directories(directory, ec);
            if (ec)
                return "cannot create " + directory;

            std::string report;

            {
                std::ofstream graph(std::filesystem::path(directory) / "graph.txt", std::ios::binary);
                graph << GetRenderGraphText();
                std::ofstream dot(std::filesystem::path(directory) / "graph.dot", std::ios::binary);
                dot << GetRenderGraphDot();
                report += "graph.txt graph.dot";
            }

            std::unordered_set<const Framebuffer*> written;
            auto dump = [&](const std::string& name, const std::shared_ptr<Framebuffer>& target) {
                if (!target || !target->GetSpecifications().hasColor || !written.insert(target.get()).second)
                    return;

                if (target->GetSpecifications().multisampled)
                    target->ResolveMultisampled();

                std::vector<uint8_t> pixels;
                if (!target->ReadPixelsRGBA8(pixels))
                    return;

                const std::string file = name + ".png";
                if (ImageExport::WritePNG(Filesystem::Path(directory + "/" + file), target->GetWidth(), target->GetHeight(), 4, pixels.data()))
                    report += " " + file;
            };

            auto dumpDepth = [&](const std::string& name, const std::shared_ptr<Framebuffer>& target) {
                if (!target || target->GetSpecifications().hasColor || !target->HasDepthTarget() || !written.insert(target.get()).second)
                    return;

                std::vector<float> depth;
                if (!target->ReadDepthFloat(depth) || depth.empty())
                    return;

                // Nothing was drawn : the clear value of the target's depth direction, 0 in a view and 1 in a shadow map (rhi/depth_convention.hpp)
                const auto empty = [](float d) { return d <= 0.0f || d >= 0.9999f; };
                float low = 1.0f, high = 0.0f;
                for (float d : depth)
                    if (!empty(d)) { low = std::min(low, d); high = std::max(high, d); }
                const float range = std::max(high - low, 1e-9f);

                std::vector<uint8_t> pixels(depth.size() * 4);
                for (size_t i = 0; i < depth.size(); i++)
                {
                    const uint8_t v = empty(depth[i]) ? 255 : uint8_t(std::clamp((depth[i] - low) / range, 0.0f, 1.0f) * 220.0f);
                    pixels[i * 4 + 0] = pixels[i * 4 + 1] = pixels[i * 4 + 2] = v;
                    pixels[i * 4 + 3] = 255;
                }

                const std::string file = name + "_depth.png";
                if (ImageExport::WritePNG(Filesystem::Path(directory + "/" + file), target->GetWidth(), target->GetHeight(), 4, pixels.data()))
                    report += " " + file + " (depth " + std::to_string(low) + " .. " + std::to_string(high) + ")";
            };

            dump("Viewport", m_ViewportBuffer);
            dump("SceneHDR", m_SceneBuffer);

            for (const std::string& name : m_ExecutionOrder)
            {
                auto it = m_RenderPasses.find(name);
                if (it != m_RenderPasses.end())
                {
                    dump(name, it->second->target);
                    dumpDepth(name, it->second->target);
                }
            }

            return report;
        });
    }

    bool Renderer::WriteScreenshot(const std::string& path, std::string& error)
    {
        const std::string extension = Filesystem::Path(path).GetExtensionString();
        const bool hdr = extension == ".hdr";
        if (!hdr && extension != ".png")
        {
            error = "the file has to be a .hdr (the scene in linear light) or a .png (the picture as shown)";
            return false;
        }

        return OnGraphicsThread([&]() -> bool {
            const std::shared_ptr<Framebuffer> antialiased = m_TaaManager ? m_TaaManager->GetOutput() : nullptr;
            const std::shared_ptr<Framebuffer> fogged = m_FogManager ? m_FogManager->GetOutput() : nullptr;
            const std::shared_ptr<Framebuffer> blurred = m_SubsurfaceBlur ? m_SubsurfaceBlur->GetOutput() : nullptr;
            const std::shared_ptr<Framebuffer> displayed = m_DisplayBufferUsed ? m_DisplayBuffer : nullptr;
            const std::shared_ptr<Framebuffer> target = !hdr ? m_ViewportBuffer : displayed ? displayed : antialiased ? antialiased : fogged ? fogged : blurred ? blurred : m_SceneBuffer;
            if (!target)
            {
                error = "nothing was drawn yet";
                return false;
            }
            if (target->GetSpecifications().multisampled)
                target->ResolveMultisampled();

            const uint32_t width = target->GetWidth();
            const uint32_t height = target->GetHeight();
            const size_t pixels = size_t(width) * height;

            bool written = false;
            if (hdr)
            {
                std::vector<float> rgba;
                if (!target->ReadPixelsRGBAFloat(rgba) || rgba.size() < pixels * 4)
                {
                    error = "the scene target cannot be read back in floating point on this graphics API";
                    return false;
                }

                std::vector<float> rgb(pixels * 3);
                for (uint32_t y = 0; y < height; y++)
                    for (uint32_t x = 0; x < width; x++)
                        for (uint32_t c = 0; c < 3; c++)
                            rgb[(size_t(height - 1 - y) * width + x) * 3 + c] = rgba[(size_t(y) * width + x) * 4 + c];
                written = ImageExport::WriteHDR(Filesystem::Path(path), width, height, 3, rgb.data());
            }
            else
            {
                std::vector<uint8_t> rgba;
                if (!target->ReadPixelsRGBA8(rgba) || rgba.size() < pixels * 4)
                {
                    error = "the viewport cannot be read back";
                    return false;
                }

                const size_t rowBytes = size_t(width) * 4;
                for (size_t y = 0; y < height / 2; y++)
                    std::swap_ranges(rgba.begin() + y * rowBytes, rgba.begin() + (y + 1) * rowBytes, rgba.begin() + (height - 1 - y) * rowBytes);
                written = ImageExport::WritePNG(Filesystem::Path(path), width, height, 4, rgba.data());
            }

            if (!written)
                error = "cannot write " + path;
            return written;
        });
    }

    std::string Renderer::GetDeviceVendor()
    {
        return OnGraphicsThread([this] { return m_RendererAPI->GetDeviceVendor(); });
    }

    std::string Renderer::GetRendererName()
    {
        return OnGraphicsThread([this] { return m_RendererAPI->GetRendererName(); });
    }

    std::string Renderer::GetDriverVersion()
    {
        return OnGraphicsThread([this] { return m_RendererAPI->GetDriverVersion(); });
    }

    uint64_t Renderer::GetDedicatedVideoMemoryMB()
    {
        return OnGraphicsThread([this]() -> uint64_t {
            const uint64_t reported = m_RendererAPI->GetDedicatedVideoMemoryMB();
            return reported ? reported : Core::Platform::QueryDedicatedVideoMemoryMB(m_RendererAPI->GetRendererName());
        });
    }

    GpuMemory::Status Renderer::GetGpuMemoryStatus()
    {
        const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        int64_t stamp = m_GpuMemoryStamp.load(std::memory_order_relaxed);
        if (now - stamp > 500 && m_GpuMemoryStamp.compare_exchange_strong(stamp, now))
        {
            const GpuMemory::Status status = OnGraphicsThread([this] { return m_RendererAPI->QueryGpuMemory(); });
            m_GpuMemoryUsed.store(status.usedBytes, std::memory_order_relaxed);
            m_GpuMemoryBudget.store(status.budgetBytes, std::memory_order_relaxed);
        }
        GpuMemory::Status status{m_GpuMemoryUsed.load(std::memory_order_relaxed), m_GpuMemoryBudget.load(std::memory_order_relaxed)};
        if (status.usedBytes == 0)
            status.usedBytes = Core::Platform::ProcessGpuMemoryUsage();
        return status;
    }

    namespace {

        const std::vector<std::string> kScenePasses = {"ForwardPass", "SSAODepthNormalPass", VelocityManager::kPassName};

        // Fixed key so every skybox recreation updates the same draw command in place and can remove it.
        uint64_t SkyboxCommandID()
        {
            constexpr uint64_t kSkyboxComponentID = 0x534B59;
            return MakeCommandID(0, kSkyboxComponentID, 0);
        }

        // An instance batch has one command per submesh and level of detail
        std::vector<uint64_t> MeshCommandIDs(Mesh& mesh, int componentId, uint32_t levels)
        {
            std::vector<uint64_t> ids;
            for(size_t i = 0; i < mesh.GetSubMeshes().size() * levels; i++)
                ids.push_back(MakeCommandID(mesh.GetAssetID().GetAsInt(), componentId, (uint64_t)i));
            return ids;
        }
    }

    void Renderer::RemoveSyncedMeshCommands(const SyncedMesh& synced)
    {
        if(!synced.mesh)
            return;

        const std::vector<uint64_t> ids = MeshCommandIDs(*synced.mesh, synced.componentId,
                                                         synced.instances ? synced.instances->lodCount : 1u);
        RemoveCommands(ids, kScenePasses, true);
        if(!synced.extraPasses.empty())
            RemoveCommands(ids, synced.extraPasses, false);
    }

    void Renderer::SyncSceneDrawLists()
    {
        const RenderSnapshot& snapshot = GetSnapshot();
        m_SyncCount++;
        uint64_t instanceTotal = 0;

        const float now = std::chrono::duration<float>(std::chrono::steady_clock::now() - m_InstanceClockStart).count();
        m_InstanceFrame.previousTime = m_InstanceFrame.time;
        m_InstanceFrame.time = now;
        m_InstanceFrame.windScale = std::clamp(cvWind.Get(), 0.0f, 2.0f);
        m_InstanceFrame.windDirection = glm::radians(cvWindDirection.Get());
        m_InstanceFrame.cheapFoliage = cvFoliageLighting.Get();
        m_InstanceFrame.eye = snapshot.camera.position;
        m_InstanceFrame.interactorCount = uint32_t(std::min<size_t>(snapshot.interactors.size(), InstanceFrame::kMaxInteractors));
        for (uint32_t i = 0; i < m_InstanceFrame.interactorCount; ++i)
            m_InstanceFrame.interactors[i] = snapshot.interactors[i];
        m_InstanceFrame.windZoneCount = uint32_t(std::min<size_t>(snapshot.windZones.size() / 2, InstanceFrame::kMaxWindZones));
        for (uint32_t i = 0; i < m_InstanceFrame.windZoneCount; ++i)
        {
            m_InstanceFrame.windZones[i][0] = snapshot.windZones[size_t(i) * 2];
            m_InstanceFrame.windZones[i][1] = snapshot.windZones[size_t(i) * 2 + 1];
        }
        m_InstanceFrame.gust = std::clamp(cvWindGust.Get(), 0.0f, 1.0f);
        m_InstanceFrame.gustScale = std::max(cvWindGustScale.Get(), 1.0f);

        const glm::mat4 rebase = glm::translate(glm::mat4(1.0f), glm::vec3(Core::WorldPosition::Offset(m_SyncOrigin, snapshot.renderOrigin)));
        m_SyncOrigin = snapshot.renderOrigin;

        const uint64_t routingRevision = Material::GetRoutingRevision();
        if(routingRevision != m_SyncedRoutingRevision)
        {
            for(const auto& [key, synced] : m_SyncedMeshes)
                RemoveSyncedMeshCommands(synced);
            m_SyncedMeshes.clear();
            m_SyncedRoutingRevision = routingRevision;
        }

        for(const MeshProxy& proxy : snapshot.meshes)
            if(proxy.instances)
                instanceTotal += proxy.instances->field ? uint64_t(proxy.instances->field->cells) * proxy.instances->field->cells : uint64_t(proxy.instances->transforms.size());

        const bool grouping = cvInstanceGrouping.Get() && m_InstanceCulling && m_InstanceCulling->IsReady();
        for(const InstanceGrouping::Item& item : m_InstanceGrouping.Apply(snapshot.meshes, snapshot.renderOrigin, grouping))
        {
            const MeshProxy& proxy = *item.proxy;
            auto [it, inserted] = m_SyncedMeshes.try_emplace(proxy.key);
            SyncedMesh& synced = it->second;
            synced.seenInSync = m_SyncCount;

            // A posed skinned mesh : its draws share a palette whose bones change in place, the commands stay as they are
            const bool posed = proxy.bones && !proxy.bones->empty() && proxy.mesh && proxy.mesh->IsSkinnable();
            if(posed)
            {
                if(!synced.skin)
                    synced.skin = std::make_shared<SkinPalette>();
                if(synced.bonesSource != proxy.bones)
                {
                    const bool hasPrevious = synced.skin->bones.size() == proxy.bones->size();
                    if(hasPrevious)
                        synced.skin->previousBones.swap(synced.skin->bones);
                    synced.skin->bones = *proxy.bones;
                    synced.skin->moving = hasPrevious;
                    ++synced.skin->revision;
                    synced.bonesSource = proxy.bones;
                }
                else
                    synced.skin->moving = false;
            }
            else
            {
                synced.skin.reset();
                synced.bonesSource.reset();
            }

            uint64_t lightmapHandle = m_LightmapManager->GetPageHandle(proxy.lightmapPage);
            LightmapTileHandles lightmapTileHandles{};
            if (lightmapHandle != 0 && proxy.mesh->GetLightmapTiles() > 1)
            {
                for (int tile = 1; tile < 4; tile++)
                    lightmapTileHandles[size_t(tile - 1)] = m_LightmapManager->GetPageHandle(proxy.lightmapPage + tile);
                if (std::count(lightmapTileHandles.begin(), lightmapTileHandles.end(), 0) > 0)
                {
                    lightmapHandle = 0;
                    lightmapTileHandles = {};
                }
            }

            const glm::mat4 previousMatrix = inserted ? proxy.worldMatrix : rebase * synced.worldMatrix;

            const bool sameInstances = (synced.instances ? synced.instances->set.get() : nullptr) == proxy.instances.get();

            // the billboard that replaces the last level of detail, once it is baked
            static const std::vector<std::shared_ptr<Mesh>> noLevels;
            const bool batched = proxy.instances && (item.draw || !proxy.instances->transforms.empty() || proxy.instances->field);
            const std::vector<std::shared_ptr<Mesh>>& levels = batched && m_InstanceCulling ? m_InstanceCulling->LodsOf(proxy.mesh) : noLevels;
            const uint32_t levelCount = 1u + uint32_t(levels.size());
            const ImpostorManager::Impostor* impostor = batched && !levels.empty() && proxy.instances->impostor > 0 && cvImpostors.Get()
                ? m_Impostors.Get(proxy.mesh, proxy.materials, proxy.instances->impostor) : nullptr;
            const uint64_t impostorSerial = impostor ? impostor->serial : 0;

            const bool unchanged = !inserted && synced.skinnedCommands == posed && sameInstances && synced.mesh == proxy.mesh && synced.materials == proxy.materials &&
                                   synced.worldMatrix == proxy.worldMatrix && synced.extraPasses == proxy.extraPasses && synced.castShadows == proxy.castShadows &&
                                   synced.objectId == proxy.objectId && synced.componentId == proxy.componentId &&
                                   synced.lightmapHandle == lightmapHandle && synced.lightmapScaleOffset == proxy.lightmapScaleOffset &&
                                   synced.lightmapTileHandles == lightmapTileHandles && synced.impostorSerial == impostorSerial;
            // A mesh that just stopped is submitted once more so that its previous matrix catches up.
            if(unchanged && !synced.moving)
                continue;

            if(!inserted && ((synced.instances && synced.instances->lodCount != levelCount) || synced.impostorSerial != impostorSerial || synced.mesh != proxy.mesh || synced.extraPasses != proxy.extraPasses || synced.componentId != proxy.componentId || synced.castShadows != proxy.castShadows))
                RemoveSyncedMeshCommands(synced);

            if(!sameInstances)
            {
                synced.instances.reset();
                if(batched)
                {
                    static uint64_t serial = 0;
                    // a group comes with its buffers, filled
                    std::shared_ptr<InstanceDraw> draw = item.draw;
                    if(!draw)
                    {
                        draw = std::make_shared<InstanceDraw>();
                        draw->set = proxy.instances;
                        draw->serial = ++serial;
                    }
                    const glm::vec3 lo = proxy.mesh->GetBoundsMin(), hi = proxy.mesh->GetBoundsMax();
                    draw->sphere = glm::vec4((lo + hi) * 0.5f, glm::length(hi - lo) * 0.5f);
                    draw->submeshCount = uint32_t(proxy.mesh->GetSubMeshes().size());
                    draw->lodCount = levelCount;
                    // the motion of the batch, then its transforms : instancing.glsl
                    static_assert(sizeof(InstanceMotion) == 2 * sizeof(glm::vec4) && sizeof(glm::mat4) == 4 * sizeof(glm::vec4));
                    if(item.draw)
                    {
                    }
                    else if(const std::shared_ptr<const InstanceField>& field = proxy.instances->field)
                    {
                        // the GPU makes the transforms, at the first culling (InstanceCullingManager::Prepare) : here only the room for them and the samples
                        const uint32_t bytes = uint32_t((2 + size_t(field->cells) * field->cells * 4) * sizeof(glm::vec4));
                        draw->buffer = StorageBuffer::Create(bytes);
                        draw->buffer->Fill(0u);
                        draw->buffer->SetSubData(&proxy.instances->motion, uint32_t(sizeof(InstanceMotion)), 0);
                        draw->fieldBuffer = StorageBuffer::Create(uint32_t(field->samples.size() * sizeof(float)));
                        draw->fieldBuffer->SetData(field->samples.data(), uint32_t(field->samples.size() * sizeof(float)));
                    }
                    else
                    {
                    std::vector<glm::vec4> data(2 + proxy.instances->transforms.size() * 4);
                    std::memcpy(data.data(), &proxy.instances->motion, sizeof(InstanceMotion));
                    std::memcpy(data.data() + 2, proxy.instances->transforms.data(), proxy.instances->transforms.size() * sizeof(glm::mat4));
                    const uint32_t bytes = uint32_t(data.size() * sizeof(glm::vec4));
                    draw->buffer = StorageBuffer::Create(bytes);
                    draw->buffer->SetData(data.data(), bytes);
                    if(!proxy.instances->custom.empty())
                    {
                        // one vec4 for each transform, zeros for those the plugin gave none
                        std::vector<glm::vec4> custom(proxy.instances->transforms.size(), glm::vec4(0.0f));
                        std::copy_n(proxy.instances->custom.begin(), std::min(custom.size(), proxy.instances->custom.size()), custom.begin());
                        draw->customBuffer = StorageBuffer::Create(uint32_t(custom.size() * sizeof(glm::vec4)));
                        draw->customBuffer->SetData(custom.data(), uint32_t(custom.size() * sizeof(glm::vec4)));
                    }
                    }
                    synced.instances = std::move(draw);
                }
            }

            if(synced.instances)
            {
                synced.instances->impostorLevel = impostor ? levelCount - 1 : 0u;
                synced.instances->impostorCenter = impostor ? impostor->center : glm::vec3(0.0f);
            }

            std::vector<DrawCommand> commands = proxy.mesh->CreateDrawCommands(proxy.worldMatrix, proxy.objectId, proxy.componentId, proxy.materials,
                                                                               lightmapHandle, proxy.lightmapScaleOffset, posed ? synced.skin : nullptr,
                                                                               lightmapTileHandles);
            if(synced.instances && !commands.empty())
            {
                const auto& submeshes = proxy.mesh->GetSubMeshes();
                for(DrawCommand& command : commands)
                    for(size_t s = 0; s < submeshes.size(); s++)
                        if(submeshes[s].indexOffset == command.indexOffset)
                            command.instanceSubmesh = uint16_t(s);

                const std::vector<DrawCommand> first = commands;
                for(uint32_t level = 1; level < synced.instances->lodCount; level++)
                {
                    const Mesh& mesh = *levels[level - 1];
                    for(DrawCommand command : first)
                    {
                        if(impostor && level == synced.instances->lodCount - 1)
                        {
                            // the whole mesh is one quad : the first submesh draws it, the others nothing
                            if(command.instanceSubmesh != 0)
                                continue;
                            command.mesh = impostor->quad;
                            command.material = impostor->material;
                            command.indexOffset = 0;
                            command.indexCount = 6;
                            command.vertexCount = 4;
                            command.instanceLod = uint8_t(level);
                            command.instanceBillboard = true;
                            commands.push_back(std::move(command));
                            continue;
                        }
                        const SubMesh& submesh = mesh.GetSubMeshes()[command.instanceSubmesh];
                        command.mesh = levels[level - 1];
                        command.indexOffset = uint32_t(submesh.indexOffset);
                        command.indexCount = uint32_t(submesh.indexCount);
                        command.vertexCount = uint32_t(submesh.vertexCount);
                        command.instanceLod = uint8_t(level);
                        commands.push_back(std::move(command));
                    }
                }
            }
            for(DrawCommand& command : commands)
            {
                command.previousModelMatrix = previousMatrix;
                command.hasPreviousModel = true;
                if(synced.instances)
                {
                    command.instances = synced.instances;
                    command.boundsMin = synced.instances->set->boundsMin;
                    command.boundsMax = synced.instances->set->boundsMax;
                }
            }

            // SSAO prepass always runs and needs every mesh's real geometry. ssaoEnabled only gates the shading. Grass is left out of it : the ground it grows on says enough.
            // Nor does it need a velocity of its own : the blades barely move from a frame to the next, and the history clipping of TAA absorbs it.
            static const std::vector<std::string> kGrassPasses = {"ForwardPass"};
            static const std::vector<std::string> kGrassPassesAO = {"ForwardPass", "SSAODepthNormalPass"};
            static const std::vector<std::string> kGrassPassesVelocity = {"ForwardPass", VelocityManager::kPassName};
            const bool foliage = synced.instances && synced.instances->set->motion.IsFoliage();
            const std::vector<std::string>* passes = &kScenePasses;
            if(foliage)
            {
                const bool inAO = cvFoliageAO.Get(), inVelocity = cvFoliageVelocity.Get();
                passes = inAO && inVelocity ? &kScenePasses : inAO ? &kGrassPassesAO : inVelocity ? &kGrassPassesVelocity : &kGrassPasses;
            }
            AddOrUpdateCommands(commands, *passes, proxy.castShadows);
            if(!proxy.extraPasses.empty())
                AddOrUpdateCommands(commands, proxy.extraPasses, false);

            synced.mesh = proxy.mesh;
            synced.materials = proxy.materials;
            synced.worldMatrix = proxy.worldMatrix;
            synced.extraPasses = proxy.extraPasses;
            synced.castShadows = proxy.castShadows;
            synced.objectId = proxy.objectId;
            synced.componentId = proxy.componentId;
            synced.lightmapHandle = lightmapHandle;
            synced.lightmapScaleOffset = proxy.lightmapScaleOffset;
            synced.lightmapTileHandles = lightmapTileHandles;
            synced.skinnedCommands = posed;
            synced.impostorSerial = impostorSerial;
            synced.moving = previousMatrix != proxy.worldMatrix;
        }

        for(auto it = m_SyncedMeshes.begin(); it != m_SyncedMeshes.end();)
        {
            if(it->second.seenInSync != m_SyncCount)
            {
                RemoveSyncedMeshCommands(it->second);
                it = m_SyncedMeshes.erase(it);
            }
            else
                ++it;
        }

        m_InstanceTotal = instanceTotal;

        SyncSkyboxDrawCommand();
        UploadSkinPalettes();
    }

    void Renderer::UploadSkinPalettes()
    {
        constexpr uint32_t kSkinBonesBinding = 28;      // skinning.glsl

        m_SkinScratch.clear();
        uint64_t signature = 1469598103934665603ULL;
        for(auto& [key, synced] : m_SyncedMeshes)
        {
            if(!synced.skin)
                continue;
            synced.skin->gpuOffset = static_cast<uint32_t>(m_SkinScratch.size());
            m_SkinScratch.insert(m_SkinScratch.end(), synced.skin->bones.begin(), synced.skin->bones.end());
            signature = HashValue(signature, key);
            signature = HashValue(signature, synced.skin->revision);
            signature = HashValue(signature, synced.skin->gpuOffset);

            const bool withPrevious = m_VelocityRequested && synced.skin->moving;
            synced.skin->previousGpuOffset = synced.skin->gpuOffset;
            if(withPrevious)
            {
                synced.skin->previousGpuOffset = static_cast<uint32_t>(m_SkinScratch.size());
                m_SkinScratch.insert(m_SkinScratch.end(), synced.skin->previousBones.begin(), synced.skin->previousBones.end());
            }
            signature = HashValue(signature, withPrevious);
        }

        if(m_SkinScratch.empty())
            return;

        const uint32_t count = static_cast<uint32_t>(m_SkinScratch.size());
        if(!m_SkinBuffer || count > m_SkinCapacity)
        {
            m_SkinCapacity = std::max<uint32_t>(256u, m_SkinCapacity);
            while(m_SkinCapacity < count)
                m_SkinCapacity *= 2;
            m_SkinBuffer = StorageBuffer::Create(m_SkinCapacity * uint32_t(sizeof(glm::mat4)));
            m_SkinSignature = 0;
        }

        // The whole buffer each time, a different size would reallocate it. Nothing to send when no pose moved.
        if(signature != m_SkinSignature)
        {
            m_SkinScratch.resize(m_SkinCapacity);
            m_SkinBuffer->SetData(m_SkinScratch.data(), m_SkinCapacity * uint32_t(sizeof(glm::mat4)));
            m_SkinSignature = signature;
        }
        m_SkinBuffer->Bind(kSkinBonesBinding);
    }

    void Renderer::SyncSkyboxDrawCommand()
    {
        const EnvironmentProxy& environment = GetSnapshot().environment;

        if(!environment.skyboxMaterial)
        {
            if(m_SyncedSkyMaterial)
            {
                RemoveCommands({SkyboxCommandID()}, {"ForwardPass"}, false);
                m_SyncedSkyMaterial = nullptr;
            }
            return;
        }

        environment.skyboxMaterial->SetScalarParameter("uSkyIntensity", environment.skyIntensity);

        if(m_SyncedSkyMaterial == environment.skyboxMaterial && m_SyncedSkyObjectId == environment.skyboxObjectId)
            return;

        DrawCommand cmd{};
        cmd.commandID = SkyboxCommandID();
        cmd.objectID = environment.skyboxObjectId;
        cmd.modelMatrix = glm::mat4(1.0f);
        cmd.mesh = nullptr;
        cmd.indexCount = 3;
        cmd.indexOffset = 0;
        cmd.vertexCount = 3;
        cmd.material = environment.skyboxMaterial;
        cmd.fullscreenTri = true;
        AddOrUpdateCommands({cmd}, {"ForwardPass"}, false);

        m_SyncedSkyMaterial = environment.skyboxMaterial;
        m_SyncedSkyObjectId = environment.skyboxObjectId;
    }

    void Renderer::SetRenderPipeline(const std::string& name)
    {
        {
            std::lock_guard<std::mutex> lock(m_PipelineSelectMutex);
            if(name != kAutoPipeline && !RenderPipelineRegistry::Get().Has(name))
            {
                DEBUG_ERROR("There is no render pipeline called '", name, "'.");
                return;
            }
            m_RequestedPipeline = name;
        }
    }

    void Renderer::AddRenderFeature(const std::shared_ptr<RenderFeature>& feature)
    {
        if(!feature)
            return;
        RenderThread::Get().InvokeResult([&] {
            if(std::find(m_Features.begin(), m_Features.end(), feature) != m_Features.end())
                return;
            m_Features.push_back(feature);
            feature->Activate(*this);
            m_NeedExecutionOrderRebuild = true;
            DEBUG_INFO("Render feature : ", feature->GetName());
        });
    }

    void Renderer::RemoveRenderFeature(const std::shared_ptr<RenderFeature>& feature)
    {
        if(!feature)
            return;
        RenderThread::Get().InvokeResult([&] {
            auto it = std::find(m_Features.begin(), m_Features.end(), feature);
            if(it == m_Features.end())
                return;
            m_Features.erase(it);
            feature->Deactivate(*this);
            m_NeedExecutionOrderRebuild = true;
        });
    }

    std::vector<std::string> Renderer::GetRenderFeatureNames() const
    {
        std::vector<std::string> names;
        for(const std::shared_ptr<RenderFeature>& f : m_Features)
            names.push_back(f->GetName());
        return names;
    }

    void Renderer::OnPipelineTypeRemoved(const std::string& type)
    {
        RenderThread::Get().InvokeResult([&] {
            const bool wasActive = m_ActivePipeline && type == m_ActivePipeline->GetType();
            bool wasRequested;
            {
                std::lock_guard<std::mutex> lock(m_PipelineSelectMutex);
                wasRequested = m_RequestedPipeline == type;
                if(wasRequested)
                    m_RequestedPipeline = "forward+";
            }
            if(wasActive)
                ActivatePipeline("forward+");
        });
    }

    void Renderer::ConnectPluginExtensions()
    {
        Plugins::ExtensionRegistry& extensions = Plugins::PluginManager::Get().Extensions();
        m_FeatureListener = extensions.Listen("render.feature", [this](const Plugins::ExtensionRegistry::Item& item, bool added) {
            if(item.typeName != typeid(RenderFeature).name())
                return;
            auto feature = std::static_pointer_cast<RenderFeature>(item.object);
            if(added)
                AddRenderFeature(feature);
            else
                RemoveRenderFeature(feature);
        });
        m_PipelineListener = extensions.Listen("render.pipeline", [this](const Plugins::ExtensionRegistry::Item& item, bool added) {
            if(item.typeName != typeid(RenderPipelineExtension).name())
                return;
            auto pipeline = std::static_pointer_cast<RenderPipelineExtension>(item.object);
            if(added){
                RenderPipelineRegistry::Get().RegisterType(pipeline->type, pipeline->description, pipeline->factory);
            }
            else{
                RenderPipelineRegistry::Get().UnregisterType(pipeline->type);
                OnPipelineTypeRemoved(pipeline->type);
            }
        });
    }

    void Renderer::DisconnectPluginExtensions()
    {
        Plugins::ExtensionRegistry& extensions = Plugins::PluginManager::Get().Extensions();
        if(m_FeatureListener){
            extensions.Unlisten(m_FeatureListener);
            m_FeatureListener = 0;
        }
        if(m_PipelineListener){
            extensions.Unlisten(m_PipelineListener);
            m_PipelineListener = 0;
        }
        std::vector<std::shared_ptr<RenderFeature>> features = m_Features;
        for(const std::shared_ptr<RenderFeature>& feature : features)
            RemoveRenderFeature(feature);
    }

    void Renderer::ActivatePipeline(const std::string& name)
    {
        if(m_ActivePipeline)
        {
            m_ActivePipeline->Deactivate(*this);
            m_ActivePipeline.reset();
        }

        std::unique_ptr<RenderPipeline> pipeline = RenderPipelineRegistry::Get().Create(name);
        std::string resolved = name;
        if(!pipeline)
        {
            DEBUG_ERROR("The render pipeline '", name, "' could not be created : using forward+.");
            pipeline = RenderPipelineRegistry::Get().Create("forward+");
            resolved = "forward+";
        }

        m_ActivePipeline = std::move(pipeline);
        {
            std::lock_guard<std::mutex> lock(m_PipelineSelectMutex);
            m_ActivePipelineName = resolved;
        }

        m_ActivePipeline->Activate(*this);
        m_SceneSizeDirty = true;

        m_SyncedMeshes.clear();
        m_SyncedSkyMaterial = nullptr;
        if(auto forward = m_RenderPasses.find("ForwardPass"); forward != m_RenderPasses.end())
        {
            forward->second->drawList.clear();
            forward->second->drawCommandsLookup.clear();
        }
        m_CommandRefCount.clear();
        m_NeedExecutionOrderRebuild = true;

        DEBUG_INFO("Render pipeline : ", resolved);
    }

    void Renderer::ApplyPipelineForFrame()
    {
        std::string wanted;
        {
            std::lock_guard<std::mutex> lock(m_PipelineSelectMutex);
            wanted = m_RequestedPipeline;
        }

        if(wanted == kAutoPipeline)
        {
            // A scene of many instances (grass, trees) is where forward shading pays for every layer of overdraw : the deferred pipeline shades each pixel once.
            // Changing pipeline rebuilds the frame, so the choice has a margin and waits before it comes back.
            constexpr uint64_t kDeferredFrom = 20000, kForwardBelow = 2000;
            constexpr uint32_t kFramesBeforeBack = 3600;
            if(m_InstanceTotal >= kDeferredFrom)
            {
                if(!m_AutoDeferred)
                    DEBUG_INFO("Auto pipeline : deferred, ", m_InstanceTotal, " instances");
                m_AutoDeferred = true;
                m_AutoQuietFrames = 0;
            }
            else if(m_AutoDeferred && m_InstanceTotal < kForwardBelow)
            {
                if(++m_AutoQuietFrames >= kFramesBeforeBack)
                {
                    DEBUG_INFO("Auto pipeline : forward+, ", m_InstanceTotal, " instances");
                    m_AutoDeferred = false;
                }
            }
            else
                m_AutoQuietFrames = 0;
            wanted = m_AutoDeferred ? "deferred" : "forward+";
        }

        std::string effective = wanted;
        if(wanted != "forward+")
        {
            std::unique_ptr<RenderPipeline> candidate;
            const RenderPipeline* pipeline = m_ActivePipeline.get();
            if(!pipeline || wanted != m_ActivePipelineName)
            {
                candidate = RenderPipelineRegistry::Get().Create(wanted);
                pipeline = candidate.get();
            }

            if(pipeline)
            {
                if(const char* fallback = pipeline->Fallback(*this))
                {
                    if(m_RefusedPipeline != wanted)
                        DEBUG_WARNING("The render pipeline '", wanted, "' cannot run on this GPU or backend : using ", fallback, ".");
                    m_RefusedPipeline = wanted;
                    effective = fallback;
                }
                else if(!pipeline->SupportsView(m_DebugView))
                    effective = "forward+";
            }
        }

        if(effective != m_ActivePipelineName)
            ActivatePipeline(effective);
    }

    GIRendererCaps Renderer::GetGICaps() const
    {
        GIRendererCaps caps;
        caps.headless = !m_RendererAPI || m_RendererAPI->GetAPI() == RendererAPI::API::Null;
        if (caps.headless)
            return caps;

        caps.bindlessTextures = m_RendererAPI->SupportsBindlessTextures();
        caps.compute = true;        // both backends ask for a version that has it
        caps.raytracing = caps.compute;
        caps.rayQuery = m_RendererAPI->SupportsRayQuery();
        caps.deferred = HasRenderPass("GBufferPass");
        return caps;
    }

    void Renderer::UpdateGIModel()
    {
        const std::string requested = GetSnapshot().environment.giModel;
        const std::string resolved = ResolveGIModel(requested);

        if(m_GIProvider && requested == m_GIModelRequested && resolved == m_GIProvider->GetId())
        {
            ApplyGISettings();
            return;
        }

        if(requested != kGIModelAuto && resolved != requested)
            DEBUG_WARNING("GI model \"" + requested + "\" is not registered : using " + resolved);

        std::unique_ptr<GIProvider> next = GIRegistry::Get().Create(resolved);
        if(!next)
            return;

        if(m_GIProvider)
            m_GIProvider->Deactivate(*this);
        m_GIProvider = std::move(next);
        m_GIProvider->Activate(*this);
        m_GIProvider->InvalidateHistory();
        m_GIModelRequested = requested;
        m_GISettingsText.clear();
        ApplyGISettings();
    }

    void Renderer::ApplyGISettings()
    {
        const std::string& text = GetSnapshot().environment.giSettings;
        if(!m_GIProvider || text == m_GISettingsText)
            return;

        m_GISettingsText = text;
        nlohmann::json settings = text.empty() ? nlohmann::json::object() : nlohmann::json::parse(text, nullptr, false);
        if(!settings.is_object())
            settings = nlohmann::json::object();
        m_GIProvider->SetSettings(settings);
    }

    void Renderer::PublishGIStatus()
    {
        if(!m_GIProvider)
            return;

        GIStatus status;
        status.requested = m_GIModelRequested;
        status.id = m_GIProvider->GetId();
        status.displayName = m_GIProvider->GetDisplayName();
        status.stats = m_GIProvider->GetStats();
        status.usage = m_GIProvider->GetUsage();

        std::lock_guard<std::mutex> lock(m_GIStatusMutex);
        m_GIStatus = std::move(status);
    }

    void Renderer::BeginFrame()
    {
        SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::SceneSync);
        ApplyPipelineForFrame();
        {
            const glm::ivec2 size = SceneSizeFor(GetViewportSize());
            if(m_SceneSizeDirty || size != glm::ivec2(m_SceneBuffer->GetWidth(), m_SceneBuffer->GetHeight()))
                ResizeScene(size);
            m_SceneSizeDirty = false;
        }
        UpdateGIModel();
        PublishGIStatus();
        m_Impostors.Process();

        const uint32_t upscalerPhases = m_ActivePipeline && GetSnapshot().camera.valid ? m_ActivePipeline->JitterPhases() : 0;
        m_TaaManager->Update(m_TaaEnabled && m_DebugView.mode == ViewMode::Lit && m_DebugView.showLighting && GetSnapshot().camera.valid,
            m_SceneBuffer->GetWidth(), m_SceneBuffer->GetHeight(), upscalerPhases);

        // What the picture is rebuilt at has more pixels than the scene : its textures are read sharper to match
        m_TextureMipBias = upscalerPhases > 0 ? std::log2(float(m_SceneBuffer->GetWidth()) / float(std::max(GetViewportSize().x, 1))) - 1.0f : 0.0f;
        m_RendererAPI->SetTextureMipBias(m_TextureMipBias);

        m_VelocityRequested = cvVelocity.Get() || m_TaaManager->IsActive() || upscalerPhases > 0 || (m_ActivePipeline && m_ActivePipeline->NeedsVelocity()) || (m_GIProvider && m_GIProvider->GetCapabilities().needsVelocity) || std::any_of(m_Features.begin(), m_Features.end(),
            [](const std::shared_ptr<RenderFeature>& feature) { return feature->NeedsVelocity(); });

        m_LightmapManager->Sync(GetSnapshot());
        SyncSceneDrawLists();
        m_VelocityManager->Update(m_VelocityRequested);
        m_BillboardRenderer.Sync(GetSnapshot());
        m_SpriteRenderer.Sync(GetSnapshot());
        m_TiledSurfaces.Sync(*this, GetSnapshot());
        m_LightManager->Sync(GetSnapshot().lights);
        m_PublishedLightCount = m_LightManager->GetLightsCount();
        m_PublishedPassCount = static_cast<uint32_t>(m_RenderPasses.size());
        m_ProbeManager->Sync(GetSnapshot());

        {
            SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::DrawListSort);
            ReorderDrawList();
        }

        {
            SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::ShadowUpdate);
            m_ShadowManager->UpdatePassUniforms();
        }

        {
            SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::GIProbeUpdate);
            m_ProbeManager->SetLiveTracing(GetGIUsage().probes && !(m_ActivePipeline && m_ActivePipeline->ReplacesLighting()));
            m_ProbeManager->Update();
            m_ProbeManager->PublishStatus();
        }

        m_LightmapManager->Update();
        m_LightmapManager->PublishStatus();

        {
            SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::SSAOUpdate);
            m_SceneDepthRequested = std::any_of(m_Features.begin(), m_Features.end(),
                [](const std::shared_ptr<RenderFeature>& feature) { return feature->NeedsSceneDepth(); });
            m_SSAOManager->Update(m_SceneDepthRequested);
            m_ScreenSpace->BeginFrame();
            m_SSRManager->Update();
            m_RCManager->Update();
            m_RTManager->Update();
        }

        {
            SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::PluginFeatures);
            if(m_ActivePipeline)
                m_ActivePipeline->BeforeFrame(*this, GetSnapshot());

            for(const std::shared_ptr<RenderFeature>& feature : m_Features)
                feature->BeforeFrame(*this, GetSnapshot());
        }

        for(auto& [name, pass] : m_RenderPasses)
        {
            if(pass->debugViewRole == DebugViewRole::WireOverlay)
                pass->enabled = m_DebugView.mode == ViewMode::ShadedWireframe;
        }

        {
            SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::LightCullingUpdate);
            m_LightCullingManager->Update();
        }

        {
            SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::ExecutionOrder);
            if(m_NeedExecutionOrderRebuild || ComputeGraphSignature() != m_GraphSignature){
                BuildExecutionOrder();
                m_NeedExecutionOrderRebuild = false;
            }
        }
    }

    void Renderer::DrawFrame()
    {
        SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::PassDispatch);
        std::map<std::pair<const std::vector<DrawCommand>*, float>, uint64_t> drawListHashes;

        if (m_InstanceCulling)
            m_InstanceCulling->BeginFrame();

        DrawPluginOverlays(true);

        for (size_t orderIndex = 0; orderIndex < m_ExecutionOrder.size(); orderIndex++)
        {
            const std::string& passName = m_ExecutionOrder[orderIndex];
            auto passIt = m_RenderPasses.find(passName);
            if (passIt == m_RenderPasses.end())
                continue;

            auto pass = passIt->second;
            if (!pass->enabled)
                continue;

            if (m_ExecutionBarriers[orderIndex] != MemoryBarrierBit::None)
                m_RendererAPI->MemoryBarrier(m_ExecutionBarriers[orderIndex]);

            // After the barrier, which later passes may count on
            if (m_ActivePipeline && m_ActivePipeline->Skips(passName))
                continue;

            if (pass->execute)
            {
                GpuScope passScope(m_RendererAPI->GetGpuProfiler(), passName.c_str());
                DebugScope passMarker(m_RendererAPI.get(), passName.c_str());
                pass->execute();
                m_RendererAPI->InvalidateStateCache();
                continue;
            }

            if (passName == kResolvePassName)
            {
                GpuScope passScope(m_RendererAPI->GetGpuProfiler(), passName.c_str());
                DebugScope passMarker(m_RendererAPI.get(), passName.c_str());
                ResolveSceneToViewport();
                continue;
            }

            if (passName == SSRManager::kPassName)
            {
                // Reprograms API state behind the draw path's back. With partial lighting terms, keep the reflections of the last frame that drew them all.
                if (m_DebugView.lightingTerms != LightingTermsAll)
                    continue;

                GpuScope passScope(m_RendererAPI->GetGpuProfiler(), passName.c_str());
                DebugScope passMarker(m_RendererAPI.get(), passName.c_str());
                m_SSRManager->Execute(m_SceneBuffer->GetResolveColorAttachment());
                m_RendererAPI->InvalidateStateCache();
                continue;
            }

            if (passName == RCManager::kPassName)
            {
                if (m_DebugView.lightingTerms != LightingTermsAll)
                    continue;

                GpuScope passScope(m_RendererAPI->GetGpuProfiler(), passName.c_str());
                DebugScope passMarker(m_RendererAPI.get(), passName.c_str());
                m_RCManager->Execute();
                m_RendererAPI->InvalidateStateCache();
                continue;
            }

            if (passName == RTManager::kPassName)
            {
                // Whatever the lighting terms drawn : it reads nothing the lighting made
                GpuScope passScope(m_RendererAPI->GetGpuProfiler(), passName.c_str());
                DebugScope passMarker(m_RendererAPI.get(), passName.c_str());
                m_RTManager->Execute();
                m_RendererAPI->InvalidateStateCache();
                continue;
            }

            if (passName == kTransparentPassName && !RunTransparentFeatures(pass))
                continue;

            const bool canCache = cvShadowCache.Get() && (!m_ViewStack.empty() || GetSnapshot().camera.valid);

            if (pass->cacheOutput && !canCache)
                pass->hasCachedState = false;

            if (pass->cacheOutput && canCache)
            {
                const std::vector<DrawCommand>* list = pass->externalDrawList ? pass->externalDrawList : &pass->drawList;

                SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::PassCacheHash);
                const auto hashKey = std::make_pair(list, std::max(pass->cacheRelaxation, 1.0f));
                auto hashIt = drawListHashes.find(hashKey);
                if (hashIt == drawListHashes.end())
                    hashIt = drawListHashes.emplace(hashKey, HashDrawList(*list, m_InstanceFrame, hashKey.second)).first;

                const uint64_t stateHash = HashPassState(*pass, hashIt->second);

                if (pass->hasCachedState && pass->cachedStateHash == stateHash)
                    continue;

                pass->cachedStateHash = stateHash;
                pass->hasCachedState = true;
            }

            // before the occlusion culling, which takes the instance counts from it
            PrepareInstanceCulling(passName, pass);

            const bool debugViewIsPlain = m_DebugView.mode == ViewMode::Lit || m_DebugView.mode == ViewMode::Unlit;
            const bool sceneGeometryPass = pass->debugViewRole == DebugViewRole::Forward || pass->debugViewRole == DebugViewRole::GBuffer;
            const bool occlusionCulled = (passName == "SSAODepthNormalPass" || passName == VelocityManager::kPassName || (sceneGeometryPass && debugViewIsPlain))
                && PrepareOcclusionCulling(passName, pass);

            GpuScope passScope(m_RendererAPI->GetGpuProfiler(), passName.c_str());
            DebugScope passMarker(m_RendererAPI.get(), passName.c_str());

            BeginRenderPass(pass);

            if (pass->debugViewRole == DebugViewRole::GBuffer || pass->debugViewRole == DebugViewRole::Lighting)
            {
                DebugViewState state = m_DebugView;
                if (state.mode == ViewMode::ShadedWireframe)
                    state.mode = ViewMode::Lit;
                state.wireframeRaster = pass->debugViewRole == DebugViewRole::GBuffer && state.mode == ViewMode::Wireframe;

                m_SkipFullscreenCommands = (!debugViewIsPlain && m_DebugView.mode != ViewMode::ShadedWireframe)
                    || (m_DebugView.lightingTerms & LightingTermEmission) == 0;
                m_RendererAPI->SetDebugView(state);
                if (occlusionCulled)
                    ExecuteOcclusionCulledPass(passName, pass);
                else
                    ExecuteRenderPass();

                m_SkipFullscreenCommands = false;
                m_RendererAPI->SetDebugView(DebugViewState{});
            }
            else if (pass->debugViewRole == DebugViewRole::WireOverlay)
            {
                DebugViewState state = m_DebugView;
                state.mode = ViewMode::ShadedWireframe;
                state.wireframeRaster = true;
                m_SkipFullscreenCommands = true;
                m_RendererAPI->SetDebugView(state);
                ExecuteRenderPass();

                m_SkipFullscreenCommands = false;
                m_RendererAPI->SetDebugView(DebugViewState{});
            }
            else if (pass->debugViewRole == DebugViewRole::Forward)
            {
                DebugViewState state = m_DebugView;
                m_SkipFullscreenCommands = false;

                switch (state.mode)
                {
                    case ViewMode::Wireframe:
                        state.wireframeRaster = true;
                        m_SkipFullscreenCommands = true;
                        m_RendererAPI->SetDebugView(state);
                        ExecuteRenderPass();
                        break;

                    case ViewMode::ShadedWireframe:
                        state.mode = ViewMode::Lit;
                        m_RendererAPI->SetDebugView(state);
                        ExecuteRenderPass();

                        m_RendererAPI->InvalidateStateCache();
                        state.mode = ViewMode::ShadedWireframe;
                        state.wireframeRaster = true;
                        m_SkipFullscreenCommands = true;
                        m_RendererAPI->SetDebugView(state);
                        ExecuteRenderPass();
                        break;

                    case ViewMode::Normals:
                    case ViewMode::Depth:
                    case ViewMode::UVs:
                    case ViewMode::GlobalIllumination:
                    case ViewMode::SSAO:
                    case ViewMode::LightmapUVs:
                    case ViewMode::ShadowCascades:
                        m_SkipFullscreenCommands = true;
                        m_RendererAPI->SetDebugView(state);
                        ExecuteRenderPass();
                        break;

                    default:
                    {
                        m_SkipFullscreenCommands = (state.lightingTerms & LightingTermEmission) == 0;
                        m_RendererAPI->SetDebugView(state);
                        const bool transmissive = HasTransmissiveCommands(*pass);
                        m_TransmissionPhase = transmissive ? 1 : 0;
                        if (occlusionCulled)
                            ExecuteOcclusionCulledPass(passName, pass);
                        else
                            ExecuteRenderPass();
                        if (transmissive)
                            ExecuteTransmissivePass(pass);
                        m_TransmissionPhase = 0;
                        break;
                    }
                }

                m_SkipFullscreenCommands = false;
                m_RendererAPI->SetDebugView(DebugViewState{});
            }
            else if (occlusionCulled)
            {
                ExecuteOcclusionCulledPass(passName, pass);
            }
            else
            {
                ExecuteRenderPass();
            }

            EndRenderPass();
            m_InstanceViewKey.clear();
        }

        DrawPluginOverlays(false);
    }

    void Renderer::DrawPluginOverlays(bool intoTextures)
    {
        SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::PluginFeatures);
        const RenderSnapshot& snapshot = GetSnapshot();
        if (snapshot.overlays.empty())
            return;
        for (const OverlayProxy& overlay : snapshot.overlays)
        {
            if ((overlay.target != nullptr) != intoTextures)
                continue;
            std::shared_ptr<RenderPass> pass;
            if (overlay.target)
            {
                pass = std::make_shared<RenderPass>();
                pass->target = overlay.target;
            }
            else
            {
                if (!m_ViewportBuffer)
                    continue;
                if (!m_OverlayPass)
                {
                    m_OverlayPass = std::make_shared<RenderPass>();
                    m_OverlayPass->target = m_ViewportBuffer;
                }
                pass = m_OverlayPass;
                pass->target = m_ViewportBuffer;
            }
            pass->clearColor = false;
            pass->clearDepth = false;
            pass->allowResize = false;
            pass->allowCulling = false;
            BeginRenderPass(pass);
            m_RendererAPI->DrawOverlay(overlay, pass->target->GetWidth(), pass->target->GetHeight());
            EndRenderPass();
        }
        m_CurrentPass = nullptr;
    }

    void Renderer::EnsureTonemapPass()
    {
        if (m_TonemapPass)
            return;

        const Filesystem::Path shaderDirectory = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders/fb";
        m_TonemapShader = Shader::Create(shaderDirectory / "tonemap.vert", shaderDirectory / "tonemap.frag", Filesystem::Path(""));
        if (!m_TonemapShader)
        {
            DEBUG_ERROR("The tonemap shader could not be loaded : the viewport shows the HDR scene as it is.");
            return;
        }

        PipelineSpecifications specs;
        specs.shader = m_TonemapShader;
        specs.topology = PrimitiveTopology::Triangles;
        specs.cullMode = CullMode::None;
        specs.depthTest = false;
        specs.depthWrite = false;
        specs.blending = false;
        specs.debugName = "TonemapPipeline";

        m_TonemapMaterial = Material::Create(m_TonemapShader, GetOrAddPipeline(specs), false, Opacity::Opaque);

        m_TonemapPass = std::make_shared<RenderPass>();
        m_TonemapPass->target = m_ViewportBuffer;
        m_TonemapPass->clearColor = false;
        m_TonemapPass->clearDepth = false;
        m_TonemapPass->allowResize = false;
        m_TonemapPass->allowCulling = false;
    }

    std::shared_ptr<Shader> Renderer::CreateShader(const std::string& vertexPath, const std::string& fragmentPath)
    {
        return Shader::Create(Filesystem::Path(vertexPath), Filesystem::Path(fragmentPath), Filesystem::Path(""));
    }

    std::shared_ptr<Framebuffer> Renderer::CreateFramebuffer(const FramebufferSpecifications& specs)
    {
        return Framebuffer::Create(specs);
    }

    std::shared_ptr<Material> Renderer::CreateMaterial(const std::shared_ptr<Shader>& shader, const std::shared_ptr<Pipeline>& pipeline)
    {
        return Material::Create(shader, pipeline, false, Opacity::Opaque);
    }

    std::shared_ptr<Texture2D> Renderer::CreateTexture(const TextureSpecifications& specs, const void* pixels)
    {
        TextureSpecifications copy = specs;   // Texture2D::Create may adjust what it was given
        return Texture2D::Create(copy, pixels);
    }

    std::shared_ptr<Texture2DArray> Renderer::CreateTextureArray(const TextureSpecifications& specs, uint32_t layers)
    {
        return Texture2DArray::Create(specs, layers);
    }

    std::shared_ptr<StorageBuffer> Renderer::CreateStorageBuffer(uint32_t bytes)
    {
        return StorageBuffer::Create(bytes);
    }

    std::shared_ptr<ComputeShader> Renderer::CreateComputeShader(const std::string& path)
    {
        return ComputeShader::Create(Filesystem::Path(path));
    }

    std::shared_ptr<ComputeShader> Renderer::CreateComputeShader(const std::string& path, const std::vector<std::string>& defines)
    {
        return ComputeShader::Create(Filesystem::Path(path), defines);
    }

    std::shared_ptr<ComputeShader> Renderer::CreateComputeShaderAsync(const std::string& path, const std::vector<std::string>& defines)
    {
        return ComputeShader::Create(Filesystem::Path(path), defines, true);
    }

    void Renderer::DrawFullscreen(const std::shared_ptr<Material>& material, const std::shared_ptr<Framebuffer>& target)
    {
        if(!material || !target)
            return;

        std::shared_ptr<RenderPass>& pass = m_FullscreenPasses[target.get()];
        if(!pass)
        {
            pass = std::make_shared<RenderPass>();
            pass->target = target;
            pass->clearColor = false;
            pass->clearDepth = false;
            pass->allowResize = false;
            pass->allowCulling = false;
        }

        DrawCommand command{};
        command.commandID = 0x504F5354;
        command.mesh = nullptr;
        command.material = material;
        command.indexCount = 3;
        command.vertexCount = 3;
        command.fullscreenTri = true;
        command.bindCameraState = false;

        BeginRenderPass(pass);
        m_RendererAPI->ExecuteDrawCommand(command, pass);
        EndRenderPass();
    }

    bool Renderer::HasTransparentFeatures() const
    {
        return std::any_of(m_Features.begin(), m_Features.end(), [](const std::shared_ptr<RenderFeature>& feature) { return feature->HasTransparentPass(); });
    }

    std::string Renderer::GetPipelineReport()
    {
        return RenderThread::Get().InvokeResult([this] { return m_ActivePipeline ? m_ActivePipeline->Report() : std::string(); });
    }

    bool Renderer::RunTransparentFeatures(const std::shared_ptr<RenderPass>& pass)
    {
        SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::PluginFeatures);
        if (!GetSnapshot().camera.valid)
            return false;

        bool any = false;
        for (const std::shared_ptr<RenderFeature>& feature : m_Features)
            any = any || feature->HasTransparentPass();
        if (!any)
            return false;

        TransparentContext ctx;
        RenderView view;
        if (BuildMainView(GetSnapshot(), view))
        {
            // Jittered like the scene pass, which draws to the scene target and not to the viewport
            view.projection = JitterProjection(view.projection);
            ctx.view = view;
        }
        ctx.width = m_SceneBuffer->GetWidth();
        ctx.height = m_SceneBuffer->GetHeight();
        ctx.frameIndex = m_TransparentFrame++;
        if (m_SceneDepthRequested)
        {
            const std::shared_ptr<Framebuffer> prepass = m_SSAOManager->GetPrepassFramebuffer();
            ctx.sceneDepth = prepass ? prepass->GetDepthAttachment() : 0;
        }

        {
            GpuScope scope(m_RendererAPI->GetGpuProfiler(), "ParticlesAndTransparentFeatures");
            for (const std::shared_ptr<RenderFeature>& feature : m_Features)
                if (feature->HasTransparentPass())
                    feature->TransparentPass(*this, ctx);
        }

        m_RendererAPI->InvalidateStateCache();

        if (pass->drawList.size() > 1)
        {
            // Farthest first, by the view depth of each command's bounds centre
            std::vector<std::pair<float, size_t>> order(pass->drawList.size());
            for (size_t i = 0; i < order.size(); i++)
            {
                const DrawCommand& command = pass->drawList[i];
                const glm::vec3 centre = (command.boundsMin + command.boundsMax) * 0.5f;
                order[i] = { (ctx.view.view * command.modelMatrix * glm::vec4(centre, 1.0f)).z, i };
            }
            std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

            std::vector<DrawCommand> sorted;
            sorted.reserve(order.size());
            for (const auto& entry : order)
                sorted.push_back(std::move(pass->drawList[entry.second]));
            pass->drawList = std::move(sorted);

            for (size_t i = 0; i < pass->drawList.size(); i++)
                pass->drawCommandsLookup[pass->drawList[i].commandID] = i;
        }

        return !pass->drawList.empty();
    }

    uint32_t Renderer::LightingFeatures()
    {
        const bool lit = m_DebugView.mode == ViewMode::Lit || m_DebugView.mode == ViewMode::ShadedWireframe;
        if (!lit || m_DebugView.lightingTerms != LightingTermsAll)
            return LightingEverything;

        const RenderSnapshot& snapshot = GetSnapshot();
        uint32_t features = 0;

        for (const LightProxy& light : snapshot.lights)
        {
            if (light.type != LightProxyType::Directional)
                features |= LightingLocalLights;
            else if (light.sourceSize > 0.0f)
                features |= LightingSoftSun;
        }

        GIParams gi;
        if (m_GIProvider)
            m_GIProvider->Bind(GIViewContext{}, gi);
        if (gi.probes || gi.rc || gi.rt || !snapshot.reflectionProbes.empty() || snapshot.environment.ssr.enabled)
            features |= LightingSceneReflections;

        if (DrawsMaterial([](Material& material) { return material.HasSurfaceExtras(); }))
            features |= LightingSurfaceExtras;

        // Measured (RTX 4070, Vulkan) : with the reflections and the soft sun both in, the program without the extras is slower than the one with them
        if ((features & LightingSceneReflections) && (features & LightingSoftSun))
            features |= LightingSurfaceExtras;

        return features;
    }

    bool Renderer::DrawsMaterial(bool (*has)(Material&))
    {
        const std::shared_ptr<RenderPass> pass = GetRenderPass("GBufferPass");
        if (!pass)
            return false;

        const Material* checked = nullptr;      // neighbours mostly share theirs
        for (const DrawCommand& command : pass->drawList)
        {
            if (!command.material || command.material.get() == checked)
                continue;
            if (has(*command.material))
                return true;
            checked = command.material.get();
        }
        return false;
    }

    bool Renderer::BlursSubsurface()
    {
        return m_SubsurfaceBlur && m_SubsurfaceBlur->IsReady() && GetSnapshot().camera.valid
            && m_DebugView.mode == ViewMode::Lit && m_DebugView.showLighting && m_DebugView.lightingTerms == LightingTermsAll
            && DrawsMaterial([](Material& material) { return material.IsSubsurface(); });
    }

    uint32_t Renderer::RunPostProcess()
    {
        SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::PostProcessing);
        const std::vector<std::shared_ptr<RenderFeature>> effects = CollectPostProcessEffects(m_Features);
        uint32_t current = m_SceneBuffer->GetResolveColorAttachment();

        uint32_t processed = 0;
        m_SubsurfaceBlur->Invalidate();
        if(BlursSubsurface())
        {
            GpuScope scope(m_RendererAPI->GetGpuProfiler(), "Subsurface blur");
            if(const uint32_t blurred = m_SubsurfaceBlur->Apply(current, m_SceneBuffer->GetWidth(), m_SceneBuffer->GetHeight(), m_TaaManager->IsActive() ? GetNoiseFrame() : -1))
                current = processed = blurred;
        }
        m_FogManager->Invalidate();
        if(m_DebugView.mode == ViewMode::Lit && m_DebugView.showLighting && m_DebugView.lightingTerms == LightingTermsAll && GetSnapshot().environment.fog.enabled)
        {
            GpuScope scope(m_RendererAPI->GetGpuProfiler(), "Fog");
            // The scene depth holds everything drawn, swaying instance batches included, which the prepass leaves out (the fog would show through them).
            // Vulkan does not resolve a multisampled one : the prepass stands in for it there.
            const std::shared_ptr<Framebuffer> prepass = m_SSAOManager->GetPrepassFramebuffer();
            const FramebufferSpecifications& fogSpecs = m_SceneBuffer->GetSpecifications();
            const bool sampled = fogSpecs.multisampled && fogSpecs.samplesCount > 1;
            const uint32_t fogDepth = !sampled ? m_SceneBuffer->GetResolveDepthAttachment() : (prepass ? prepass->GetDepthAttachment() : 0);
            if(const uint32_t fogged = m_FogManager->Apply(current, fogDepth, *m_ShadowManager,
                    m_LightManager->GetLightsCount(), m_SceneBuffer->GetWidth(), m_SceneBuffer->GetHeight()))
                current = processed = fogged;
        }

        if(m_TaaManager->IsActive() && m_VelocityManager->GetTexture())
        {
            GpuScope scope(m_RendererAPI->GetGpuProfiler(), "TAA");
            current = processed = m_TaaManager->Resolve(current, m_VelocityManager->GetTexture(), m_VelocityManager->GetFramebuffer()->GetDepthAttachment(),
                m_VelocityManager->IsHistoryValid(), GetSnapshot().environment.display.ExposureScale(), m_SceneBuffer->GetWidth(), m_SceneBuffer->GetHeight());
        }

        m_DisplayBufferUsed = false;
        const glm::ivec2 sceneSize(m_SceneBuffer->GetWidth(), m_SceneBuffer->GetHeight());
        const glm::ivec2 displaySize = GetViewportSize();
        uint32_t rebuilt = 0;
        if(m_ActivePipeline && m_ActivePipeline->JitterPhases() > 0 && m_VelocityManager->GetTexture())
        {
            UpscaleContext upscale;
            upscale.color = current;
            upscale.velocity = m_VelocityManager->GetTexture();
            upscale.sceneSize = sceneSize;
            upscale.displaySize = displaySize;
            upscale.jitter = m_TaaManager->GetJitterPixels(m_SceneBuffer->GetWidth(), m_SceneBuffer->GetHeight());
            upscale.historyValid = m_VelocityManager->IsHistoryValid();
            GpuScope scope(m_RendererAPI->GetGpuProfiler(), "Upscale");
            rebuilt = m_ActivePipeline->Upscale(*this, upscale);
            m_RendererAPI->InvalidateStateCache();
        }
        if(rebuilt || sceneSize != displaySize)
        {
            GpuScope scope(m_RendererAPI->GetGpuProfiler(), "To display size");
            if(const uint32_t displayed = BringToDisplay(rebuilt ? rebuilt : current))
                current = processed = displayed;
        }

        if(effects.empty() || !m_PostBuffers[0] || !m_PostBuffers[1])
            return processed;

        const uint32_t depth = m_SceneBuffer->GetResolveDepthAttachment();
        size_t next = 0;
        for(const std::shared_ptr<RenderFeature>& effect : effects)
        {
            PostProcessContext ctx;
            ctx.inputColor = current;
            ctx.depth = depth;
            ctx.velocity = m_VelocityManager->GetTexture();
            ctx.historyValid = m_VelocityManager->IsHistoryValid();
            ctx.sceneWidth = uint32_t(sceneSize.x);
            ctx.sceneHeight = uint32_t(sceneSize.y);
            ctx.output = m_PostBuffers[next];
            ctx.width = ctx.output->GetWidth();
            ctx.height = ctx.output->GetHeight();
            GpuScope scope(m_RendererAPI->GetGpuProfiler(), effect->GetName());
            effect->PostProcess(*this, ctx);
            current = ctx.output->GetResolveColorAttachment();
            next ^= 1;
        }
        return current;
    }

    int Renderer::GetDisplayMode() const
    {
        const DebugViewState& view = m_DebugView;
        switch (view.mode)
        {
            case ViewMode::Lit:
                return view.showLighting ? 0 : 1;
            case ViewMode::ShadedWireframe:
            case ViewMode::GlobalIllumination:
                return 0;

            case ViewMode::Unlit:
                return 1;

            default:
                return 2;
        }
    }

    void Renderer::ResolveSceneToViewport()
    {
        SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::MultisampleResolve);
        EnsureTonemapPass();

        {
            m_SceneBuffer->ResolveMultisampled();

            if (!m_TonemapPass)
            {
                m_ViewportBuffer->CopyFrom(m_SceneBuffer);
                return;
            }

            CopySceneDepthToViewport();
        }

        const DisplaySettings& display = GetSnapshot().environment.display;
        const FramebufferSpecifications& sceneSpecs = m_SceneBuffer->GetSpecifications();
        const uint32_t processed = RunPostProcess();
        const int sceneSamples = (!processed && sceneSpecs.multisampled && sceneSpecs.samplesCount > 1) ?static_cast<int>(sceneSpecs.samplesCount) : 0;
        m_TonemapMaterial->SetTextureParameter("sceneTexture", processed ? processed : m_SceneBuffer->GetResolveColorAttachment());
        m_TonemapMaterial->SetTextureParameter("sceneTextureMS", sceneSamples > 0 ? m_SceneBuffer->GetColorAttachment() : 0);
        m_TonemapMaterial->SetScalarParameter("sceneSamples", sceneSamples);
        m_TonemapMaterial->SetScalarParameter("exposure", display.ExposureScale());
        m_TonemapMaterial->SetScalarParameter("tonemapper", static_cast<int>(display.tonemapper));
        m_TonemapMaterial->SetScalarParameter("displayMode", GetDisplayMode());

        DrawCommand command{};
        command.commandID = 0x544F4E45;
        command.mesh = nullptr;
        command.material = m_TonemapMaterial;
        command.indexCount = 3;
        command.vertexCount = 3;
        command.fullscreenTri = true;
        command.bindCameraState = false;

        BeginRenderPass(m_TonemapPass);
        m_RendererAPI->ExecuteDrawCommand(command, m_TonemapPass);
        EndRenderPass();
    }

    uint32_t Renderer::BringToDisplay(uint32_t color)
    {
        const glm::ivec2 size = GetViewportSize();
        if(!m_DisplayBuffer)
        {
            FramebufferSpecifications specs;
            specs.width = size.x;
            specs.height = size.y;
            specs.hasColor = true;
            specs.hasDepth = false;
            specs.colorSpecs.internalFormat = TextureInternalFormat::RGBA16F;
            specs.colorSpecs.minFilter = TextureFilter::Linear;
            specs.colorSpecs.magFilter = TextureFilter::Linear;
            specs.colorSpecs.wrapS = TextureWrap::ClampEdge;
            specs.colorSpecs.wrapT = TextureWrap::ClampEdge;
            specs.colorSpecs.generateMips = false;
            m_DisplayBuffer = Framebuffer::Create(specs);
        }
        if(!m_EnlargeMaterial)
        {
            const Filesystem::Path directory = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders/temporal";
            std::shared_ptr<Shader> shader = Shader::Create(directory / "enlarge.vert", directory / "enlarge.frag", Filesystem::Path(""));
            if(!shader)
                return 0;

            PipelineSpecifications specs;
            specs.shader = shader;
            specs.topology = PrimitiveTopology::Triangles;
            specs.cullMode = CullMode::None;
            specs.depthTest = false;
            specs.depthWrite = false;
            specs.blending = false;
            specs.debugName = "EnlargePipeline";
            m_EnlargeMaterial = Material::Create(shader, GetOrAddPipeline(specs), false, Opacity::Opaque);
        }

        m_EnlargeMaterial->SetTextureParameter("sourceTexture", color);
        DrawFullscreen(m_EnlargeMaterial, m_DisplayBuffer);
        m_DisplayBufferUsed = true;
        return m_DisplayBuffer->GetColorAttachment();
    }

    void Renderer::CopySceneDepthToViewport()
    {
        if(m_SceneBuffer->GetWidth() == m_ViewportBuffer->GetWidth() && m_SceneBuffer->GetHeight() == m_ViewportBuffer->GetHeight())
        {
            m_ViewportBuffer->CopyDepthFrom(m_SceneBuffer);
            return;
        }

        // A copy needs one size : the scene's depth is drawn over the viewport instead, for the gizmos and sprites that test against it
        if(!m_DepthEnlargeMaterial)
        {
            const Filesystem::Path directory = Core::GetEngine().GetFileManager()->GetEngineResRoot() / "shaders/temporal";
            std::shared_ptr<Shader> shader = Shader::Create(directory / "enlarge_depth.vert", directory / "enlarge_depth.frag", Filesystem::Path(""));
            if(!shader)
                return;

            PipelineSpecifications specs;
            specs.shader = shader;
            specs.topology = PrimitiveTopology::Triangles;
            specs.cullMode = CullMode::None;
            specs.depthTest = true;
            specs.depthWrite = true;
            specs.depthCompare = DepthCompareOp::Always;
            specs.blending = false;
            specs.debugName = "EnlargeDepthPipeline";
            m_DepthEnlargeMaterial = Material::Create(shader, GetOrAddPipeline(specs), false, Opacity::Opaque);

            m_DepthEnlargePass = std::make_shared<RenderPass>();
            m_DepthEnlargePass->clearColor = false;
            m_DepthEnlargePass->clearDepth = false;
            m_DepthEnlargePass->allowResize = false;
            m_DepthEnlargePass->allowCulling = false;
        }

        const FramebufferSpecifications& scene = m_SceneBuffer->GetSpecifications();
        const bool multisampled = scene.multisampled && scene.samplesCount > 1;
        m_DepthEnlargeMaterial->SetTextureParameter("sceneDepth", multisampled ? 0 : m_SceneBuffer->GetDepthAttachment());
        m_DepthEnlargeMaterial->SetTextureParameter("sceneDepthMS", multisampled ? m_SceneBuffer->GetDepthAttachment() : 0);
        m_DepthEnlargeMaterial->SetScalarParameter("multisampled", multisampled ? 1 : 0);

        DrawCommand command{};
        command.commandID = 0x44505448;
        command.mesh = nullptr;
        command.material = m_DepthEnlargeMaterial;
        command.indexCount = 3;
        command.vertexCount = 3;
        command.fullscreenTri = true;
        command.bindCameraState = false;

        m_DepthEnlargePass->target = m_ViewportBuffer;
        BeginRenderPass(m_DepthEnlargePass);
        m_RendererAPI->ExecuteDrawCommand(command, m_DepthEnlargePass);
        EndRenderPass();
    }

    void Renderer::EndFrame()
    {
        SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::MultisampleResolve);
        m_ViewportBuffer->ResolveMultisampled();
    }

    void Renderer::BeginRenderPass(const std::shared_ptr<RenderPass>& pass)
    {
        SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::PassSetup);

        m_CurrentPass = pass;
        pass->target->Bind();

        m_RendererAPI->SetViewport(0, 0, pass->target->GetWidth(), pass->target->GetHeight());
        ClearBit clearMask = ClearBit::None;
        if(pass->clearColor)
            clearMask |= ClearBit::Color;
        if(pass->clearDepth)
            clearMask |= ClearBit::Depth;
        m_RendererAPI->Clear(clearMask, pass->clearDepthValue);
    }

    glm::mat4 Renderer::JitterProjection(const glm::mat4& projection) const
    {
        return m_TaaManager ? m_TaaManager->JitterProjection(projection) : projection;
    }

    int Renderer::GetNoiseFrame() const
    {
        return m_TaaManager ? m_TaaManager->GetNoiseFrame() : 0;
    }

    bool Renderer::GetCurrentView(RenderView& out)
    {
        if(!m_ViewStack.empty())
        {
            out = m_ViewStack.back();
            return true;
        }

        if(!BuildMainView(GetSnapshot(), out))
            return false;

        if(m_CurrentPass && m_CurrentPass->jitterCamera && m_CurrentPass->target != m_ViewportBuffer)
            out.projection = JitterProjection(out.projection);
        return true;
    }

    void Renderer::RenderImmediate(const std::shared_ptr<RenderPass>& pass, const RenderView& view)
    {
        PushView(view);
        BeginRenderPass(pass);
        ExecuteRenderPass();
        EndRenderPass();
        PopView();
        m_CurrentPass = nullptr;
    }

    void Renderer::ExecuteRenderPass()
    {
        const CameraProxy* camera = nullptr;
        if(m_ViewStack.empty())
        {
            camera = &GetSnapshot().camera;

            // No active camera is normal right after boot or during a world swap. Warn only on the first missing frame.
            static bool hadCameraLastCall = true;
            if(!camera->valid)
            {
                if(hadCameraLastCall)
                    DEBUG_WARNING("No active camera - skipping render passes until one is set");
                hadCameraLastCall = false;
                return;
            }
            hadCameraLastCall = true;
        }

        // Frustum is the active camera's, so pushed views are never culled. Shadow passes name their own matrix (cullMatrixUniform).
        bool cullingActive = false;
        FrustumPlanes frustumPlanes;

        if (camera && camera->frustumCulling && m_CurrentPass->allowCulling)
        {
            cullingActive = true;
            frustumPlanes = ExtractFrustumPlanes(CullMatrix(*camera));
        }
        else if (!m_CurrentPass->allowCulling && !m_CurrentPass->cullMatrixUniform.empty())
        {
            auto it = m_CurrentPass->customUniforms.find(m_CurrentPass->cullMatrixUniform);
            if (it != m_CurrentPass->customUniforms.end())
            {
                if (const glm::mat4* matrix = std::get_if<glm::mat4>(&it->second))
                {
                    cullingActive = true;
                    frustumPlanes = ExtractFrustumPlanes(*matrix);
                }
            }
        }

        m_VisibleCommands.clear();

        // One sample around the loop, one per command would cost more than the test it measures
        if(Debugging::Profiler* profiler = Debugging::Profiler::Active())
            profiler->BeginRenderSubSample(Debugging::RenderSubSample::Culling);

        for(auto& drawCmd : (m_CurrentPass->externalDrawList ? *m_CurrentPass->externalDrawList : m_CurrentPass->drawList)){

            bool skip = false;

            {

                // Fullscreen-triangle commands have no index buffer, so only require indexCount for indexed draws.
                if (!drawCmd.material || (!drawCmd.fullscreenTri && drawCmd.indexCount <= 0))
                {
                    skip = true;
                }
                else if (cullingActive)
                {
                    glm::vec3 center = (drawCmd.boundsMin + drawCmd.boundsMax) * 0.5f;
                    glm::vec3 extents = (drawCmd.boundsMax - drawCmd.boundsMin) * 0.5f;

                    glm::vec3 worldCenter = glm::vec3(drawCmd.modelMatrix * glm::vec4(center, 1.0));

                    glm::mat3 m = glm::mat3(drawCmd.modelMatrix);

                    glm::mat3 absM(
                        glm::abs(m[0]),
                        glm::abs(m[1]),
                        glm::abs(m[2])
                    );

                    glm::vec3 worldExtents = absM * extents;

                    glm::vec3 worldMin = worldCenter - worldExtents;
                    glm::vec3 worldMax = worldCenter + worldExtents;

                    if (worldMin != worldMax && !AABBInFrustum(frustumPlanes, worldMin, worldMax))
                        skip = true;
                }
            }

            if (skip || (m_SkipFullscreenCommands && drawCmd.fullscreenTri))
                continue;

            if (m_CurrentPass->motionVectors && !drawCmd.fullscreenTri && drawCmd.material->GetOpacity() == Opacity::Translucent)
                continue;

            const bool transmissiveCmd = !drawCmd.fullscreenTri && drawCmd.material->IsTransmissive();
            if (transmissiveCmd && m_CurrentPass->externalDrawList == &shadowDrawList)
                continue;

            if (m_TransmissionPhase != 0 && transmissiveCmd != (m_TransmissionPhase == 2))
                continue;

            if (m_OcclusionPhase != 0 && drawCmd.cullSlot < 0)
            {
                const bool translucent = !drawCmd.fullscreenTri && drawCmd.material->GetOpacity() == Opacity::Translucent;
                if (translucent != (m_OcclusionPhase == 2))
                    continue;
            }

            m_VisibleCommands.push_back(&drawCmd);
        }

        if(Debugging::Profiler* profiler = Debugging::Profiler::Active())
            profiler->EndRenderSubSample(Debugging::RenderSubSample::Culling);

        const bool depthSweeps = cvDepthPrepass.Get() && m_CurrentPass->depthPrepass && m_ViewStack.empty()
            && m_DebugView.mode == ViewMode::Lit && !m_DebugView.wireframeRaster && !m_SkipFullscreenCommands;

        if (depthSweeps)
        {
            GpuScope scope(m_RendererAPI->GetGpuProfiler(), "  depth sweep");
            m_RendererAPI->SetDepthSweep(DepthSweep::Prepass);
            for (const DrawCommand* drawCmd : m_VisibleCommands)
                if (m_RendererAPI->IsDepthPrepassCandidate(*drawCmd, *m_CurrentPass))
                    m_RendererAPI->ExecuteDrawCommand(*drawCmd, m_CurrentPass);
            m_RendererAPI->SetDepthSweep(DepthSweep::Equal);
        }

        {
            GpuScope scope(m_RendererAPI->GetGpuProfiler(), depthSweeps ? "  shaded sweep" : "  draws");
            for (const DrawCommand* drawCmd : m_VisibleCommands)
                m_RendererAPI->ExecuteDrawCommand(*drawCmd, m_CurrentPass);
        }

        if (depthSweeps)
            m_RendererAPI->SetDepthSweep(DepthSweep::None);
    }

    bool Renderer::HasTransmissiveCommands(const RenderPass& pass) const
    {
        if (!m_ViewStack.empty() || !pass.target || !m_TransmissionManager || !m_TransmissionManager->IsReady())
            return false;

        for (const DrawCommand& command : pass.externalDrawList ? *pass.externalDrawList : pass.drawList)
            if (!command.fullscreenTri && command.material && command.material->IsTransmissive())
                return true;
        return false;
    }

    void Renderer::ExecuteTransmissivePass(const std::shared_ptr<RenderPass>& pass)
    {
        const std::shared_ptr<Framebuffer>& target = pass->target;
        if (target->GetSpecifications().multisampled)
            target->ResolveMultisampled();

        const bool captured = m_TransmissionManager->Capture(target->GetResolveColorAttachment(), target->GetWidth(), target->GetHeight());
        m_RendererAPI->InvalidateStateCache();

        target->Bind();
        m_RendererAPI->SetViewport(0, 0, target->GetWidth(), target->GetHeight());

        m_TransmissionHandle = captured ? m_TransmissionManager->GetHandle() : 0;
        m_TransmissionPhase = 2;
        ExecuteRenderPass();
        m_TransmissionHandle = 0;
    }

    OcclusionCullingManager::Target Renderer::MakeOcclusionTarget(const std::shared_ptr<RenderPass>& pass) const
    {
        const FramebufferSpecifications& specs = pass->target->GetSpecifications();

        OcclusionCullingManager::Target target;
        target.depthTexture = pass->target->GetDepthAttachment();
        target.multisampled = specs.multisampled;
        target.samples = specs.multisampled ? specs.samplesCount : 1;
        target.width = pass->target->GetWidth();
        target.height = pass->target->GetHeight();
        return target;
    }

    bool Renderer::PrepareOcclusionCulling(const std::string& passName, const std::shared_ptr<RenderPass>& pass)
    {
        SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::GpuCullingSetup);
        if (!m_OcclusionCullingEnabled || !m_OcclusionCulling || !m_OcclusionCulling->IsReady())
            return false;

        if (!m_ViewStack.empty() || pass->externalDrawList || !pass->allowCulling || !pass->target || !pass->target->GetSpecifications().hasDepth)
            return false;

        const CameraProxy& camera = GetSnapshot().camera;
        if (!camera.valid || !camera.frustumCulling)
            return false;

        return m_OcclusionCulling->PrepareFirstPhase(passName, pass->drawList, CullMatrix(camera), MakeOcclusionTarget(pass),
                                                     m_InstanceCulling ? m_InstanceCulling->ArgsOf(m_InstanceViewKey) : nullptr);
    }

    void Renderer::PrepareInstanceCulling(const std::string& passName, const std::shared_ptr<RenderPass>& pass)
    {
        SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::GpuCullingSetup);
        m_InstanceViewKey.clear();
        const CameraProxy& camera = GetSnapshot().camera;
        if (!m_InstanceCulling || !m_InstanceCulling->IsReady() || !cvInstanceCulling.Get() || !m_ViewStack.empty() || !camera.valid)
            return;

        InstanceCullingManager::View view;
        view.eye = camera.position;
        const bool shadowView = pass->externalDrawList == &shadowDrawList || (!pass->allowCulling && pass->cullMatrixUniform == "lightSpaceMatrix");
        if (cvInstanceLod.Get() && !camera.orthographic)
            view.lodScale = std::abs(camera.projection[1][1]) * std::max(cvInstanceLodBias.Get(), 0.0f) * (shadowView ? std::max(cvInstanceShadowLodBias.Get(), 0.0f) : 1.0f);
        view.shadow = shadowView;
        view.shadowDistance = shadowView ? std::max(cvInstanceShadowDistance.Get(), 0.0f) : 0.0f;

        // the same planes as the culling of the draws (ExecuteRenderPass). The passes of the camera share one result.
        std::string key = "camera";
        if (!pass->allowCulling && !pass->cullMatrixUniform.empty())
        {
            const auto it = pass->customUniforms.find(pass->cullMatrixUniform);
            const glm::mat4* matrix = it != pass->customUniforms.end() ? std::get_if<glm::mat4>(&it->second) : nullptr;
            if (matrix)
            {
                view.planes = ExtractFrustumPlanes(*matrix);
                view.hasPlanes = true;
            }
            key = passName;
        }
        else if (pass->externalDrawList == &shadowDrawList)
            key = passName;     // a shadow view of every direction
        else if (camera.frustumCulling)
        {
            view.planes = ExtractFrustumPlanes(CullMatrix(camera));
            view.hasPlanes = true;
        }

        view.crossfade = key == "camera";
        view.thinning = std::clamp(cvInstanceThinning.Get(), 0.0f, 0.9f);
        view.foliageBias = std::max(cvFoliageLodBias.Get(), 0.0f) * m_FoliageDetail;
        view.foliageDensity = std::clamp(m_FoliageDensity.load(), 0.0f, 1.0f);
        std::vector<DrawCommand>& drawList = pass->externalDrawList ? *pass->externalDrawList : pass->drawList;
        if (m_InstanceCulling->Prepare(key, drawList, view))
            m_InstanceViewKey = std::move(key);
    }

    bool Renderer::GetCulledInstances(const DrawCommand& command, CulledInstances& out)
    {
        return !m_InstanceViewKey.empty() && m_ViewStack.empty() && m_InstanceCulling->Find(m_InstanceViewKey, command, out);
    }

    void Renderer::ExecuteOcclusionCulledPass(const std::string& passName, const std::shared_ptr<RenderPass>& pass)
    {
        const CameraProxy& camera = GetSnapshot().camera;
        if (!camera.valid)
            return;

        m_RendererAPI->SetIndirectDrawBuffer(m_OcclusionCulling->GetIndirectBuffer(passName));

        m_OcclusionPhase = 1;
        ExecuteRenderPass();

        // Hi-Z from phase 1 depth, then re-test every command. Compute reprograms API state, so invalidate before drawing.
        {
            SHARD_PROFILE_RENDER_SUB_SCOPE(Debugging::RenderSubSample::GpuCullingSetup);
            m_OcclusionCulling->PrepareSecondPhase(passName, CullMatrix(camera), MakeOcclusionTarget(pass),
                                                   m_InstanceCulling ? m_InstanceCulling->ArgsOf(m_InstanceViewKey) : nullptr);
            m_RendererAPI->InvalidateStateCache();
        }

        m_OcclusionPhase = 2;
        ExecuteRenderPass();

        m_OcclusionPhase = 0;
        m_RendererAPI->SetIndirectDrawBuffer(0);
    }

    void Renderer::EndRenderPass()
    {
        if (m_CurrentPass->barrierAfter != MemoryBarrierBit::None)
            m_RendererAPI->MemoryBarrier(m_CurrentPass->barrierAfter);
    }
}