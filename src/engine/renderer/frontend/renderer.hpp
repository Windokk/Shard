#pragma once

#include "engine/renderer/rhi/renderer_api.hpp"

#include "engine/renderer/rhi/resources/framebuffer/framebuffer.hpp"

#include "engine/renderer/rhi/pipelines/pipeline.hpp"

#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"

#include "engine/renderer/rhi/resources/mesh/mesh.hpp"

#include "engine/renderer/rhi/render_view.hpp"
#include "engine/renderer/rhi/render_pass.hpp"
#include "engine/renderer/rhi/graph/render_graph.hpp"
#include "engine/renderer/frontend/pipelines/render_pipeline.hpp"
#include "engine/renderer/features/gi/gi_registry.hpp"
#include "engine/renderer/frontend/render_feature.hpp"
#include "engine/renderer/rhi/render_context.hpp"
#include "engine/renderer/rhi/render_thread.hpp"
#include "engine/renderer/features/immediate/immediate_renderer.hpp"
#include "engine/renderer/features/immediate/thumbnail_service.hpp"
#include "engine/renderer/features/impostor/impostor_manager.hpp"
#include "engine/renderer/features/culling/occlusion_culling_manager.hpp"
#include "engine/renderer/features/culling/instance_culling_manager.hpp"
#include "engine/renderer/features/culling/instance_grouping.hpp"
#include "engine/renderer/features/billboards/billboard_renderer.hpp"
#include "engine/renderer/features/sprites/sprite_renderer.hpp"
#include "engine/renderer/features/tiled_surface/tiled_surface_renderer.hpp"
#include "engine/assets/project/project.hpp"

#include "engine/renderer/rhi/gpu_memory.hpp"
#include <atomic>
#include <functional>
#include <mutex>
#include <map>
#include <variant>

namespace Shard::Engine::Rendering {
    class StorageBuffer;
    class VelocityManager;
    class TaaManager;
    class FogManager;
    class SubsurfaceBlurManager;
    class TransmissionManager;
    class ScreenSpaceService;
    class RCManager;
    class RTManager;

    /// @todo move this in a "setting manager" system
    struct RendererSettings{
        int viewportWidth;
        int viewportHeight;
        bool multisampling = true;
        RendererAPI::API api;
    };

    // What a deferred lighting program can leave out (lit.frag, SHARD_LIGHTING_FEATURES)
    enum LightingFeature : uint32_t {
        LightingLocalLights = 1,
        LightingSurfaceExtras = 2,
        LightingSceneReflections = 4,
        LightingSoftSun = 8,
        LightingEverything = 16     // the program with no define : a debug view is shown
    };

    class Renderer : public IRenderContext, public ISceneBinding{
        public:
            void Init(std::shared_ptr<RendererSettings> initialSettings);
            uint64_t GenerateSortKey(const DrawCommand &cmd, const uint32_t submeshID);
            std::shared_ptr<Pipeline> GetOrAddPipeline(const PipelineSpecifications &specs) override;
            std::shared_ptr<ComputePipeline> GetOrAddComputePipeline(const ComputePipelineSpecifications &specs) override;
            void DispatchCompute(const std::shared_ptr<ComputePipeline> pipeline, uint32_t groupsX, uint32_t groupsY, uint32_t groupsZ, MemoryBarrierBit barriersAfter = MemoryBarrierBit::None) override;
            void DispatchComputeIndirect(const std::shared_ptr<ComputePipeline> pipeline, const std::shared_ptr<StorageBuffer>& arguments, uint32_t offset, MemoryBarrierBit barriersAfter = MemoryBarrierBit::None) override;
            void Render();

            RenderSnapshotBuffer& GetSnapshotBuffer() override { return m_SnapshotBuffer; }
            const RenderSnapshot& GetSnapshot() const override
            {
                return (RenderThread::Get().IsGraphicsThread() && m_FrameLease) ? m_FrameLease.Get() : m_SnapshotBuffer.Latest();
            }

            std::function<void(int, int)> onViewportResized;
            void Shutdown();
            void ClearPassesContent();
            // Draw lists belong to the render thread. Other threads compare this epoch to learn their commands were wiped.
            uint64_t GetContentEpoch() const { return m_ContentEpoch.load(std::memory_order_acquire); }
            void AddOrUpdateCommands(const std::vector<DrawCommand>& commands, const std::vector<std::string>& passes, bool addToShadowDrawList) override;
            void RemoveCommands(const std::vector<uint64_t> commandsID, const std::vector<std::string>& passes, bool removeFromShadowDrawList) override;

            void AddRenderPass(const std::shared_ptr<RenderPass> pass, const std::string& name, const std::vector<std::string>& dependencies) override;
            void RemoveRenderPass(const std::string& name) override;
            void AddDependencyToPass(const std::string& passName, const std::string& dependencyName) override;
            void RemoveDependencyFromPass(const std::string &passName, const std::string &dependencyName) override;

            std::shared_ptr<RenderPass> GetRenderPass(const std::string& name) const override
            {
                return OnGraphicsThread([&]() -> std::shared_ptr<RenderPass> {
                    auto it = m_RenderPasses.find(name);

                    if (it != m_RenderPasses.end())
                        return it->second;

                    return nullptr;
                });
            }

            std::vector<DrawCommand>* GetShadowDrawList() override { return &shadowDrawList; }

            bool HasRenderPass(const std::string& name) const override
            {
                return OnGraphicsThread([&] { return m_RenderPasses.find(name) != m_RenderPasses.end(); });
            }

            void RescaleFramebuffers(int newWidth, int newHeight);

            void PushView(const RenderView& view) override { m_ViewStack.push_back(view); }
            void PopView() override { if (!m_ViewStack.empty()) m_ViewStack.pop_back(); }
            bool HasViewOverride() const override { return !m_ViewStack.empty(); }

bool GetCurrentView(RenderView& out) override;

            void BindWorldState(RendererAPI& api, std::shared_ptr<Shader> shader, glm::mat4 modelMatrix, int objectID, bool applyPassGlobals) override;
            void BindMaterialScene(std::shared_ptr<Material> material, const std::shared_ptr<Shader>& shader) override;

            void RenderImmediate(const std::shared_ptr<RenderPass>& pass, const RenderView& view) override;

            void SetDebugView(const DebugViewState& state)
            {
                std::lock_guard<std::mutex> lock(m_DebugViewMutex);
                m_PendingDebugView = state;
            }
            DebugViewState GetDebugView() const
            {
                std::lock_guard<std::mutex> lock(m_DebugViewMutex);
                return m_PendingDebugView;
            }

            void SetLightingTerms(uint32_t terms) { m_LightingTerms.store(terms & LightingTermsAll, std::memory_order_relaxed); }
            uint32_t GetLightingTerms() const { return m_LightingTerms.load(std::memory_order_relaxed); }

            ImmediateRenderer* GetImmediateRenderer() override { return &m_ImmediateRenderer; }
            ThumbnailService* GetThumbnailService() override { return &m_ThumbnailService; }

            uint32_t GetViewportTextureHandle() const { return m_ViewportBuffer->GetResolveColorAttachment(); }

            std::shared_ptr<Framebuffer> GetViewportFramebuffer() const override { return m_ViewportBuffer; }

            std::shared_ptr<Framebuffer> GetSceneFramebuffer() const override { return m_SceneBuffer; }
            float GetTextureMipBias() const { return m_TextureMipBias; }

            void DrawFullscreen(const std::shared_ptr<Material>& material, const std::shared_ptr<Framebuffer>& target) override;
            std::shared_ptr<Shader> CreateShader(const std::string& vertexPath, const std::string& fragmentPath) override;
            std::shared_ptr<Framebuffer> CreateFramebuffer(const FramebufferSpecifications& specs) override;
            std::shared_ptr<Material> CreateMaterial(const std::shared_ptr<Shader>& shader, const std::shared_ptr<Pipeline>& pipeline) override;
            std::shared_ptr<Texture2D> CreateTexture(const TextureSpecifications& specs, const void* pixels) override;
            std::shared_ptr<Texture2DArray> CreateTextureArray(const TextureSpecifications& specs, uint32_t layers) override;
            std::shared_ptr<StorageBuffer> CreateStorageBuffer(uint32_t bytes) override;
            std::shared_ptr<ComputeShader> CreateComputeShader(const std::string& path) override;
            std::shared_ptr<ComputeShader> CreateComputeShader(const std::string& path, const std::vector<std::string>& defines) override;
            std::shared_ptr<ComputeShader> CreateComputeShaderAsync(const std::string& path, const std::vector<std::string>& defines) override;
            std::shared_ptr<TiledSurface::ITiledSurface> CreateTiledSurface(const TiledSurface::TiledSurfaceDesc& desc) override { return m_TiledSurfaces.Create(desc); }
            // Graphics thread
            TiledSurface::TiledSurfaceRenderer& GetTiledSurfaces() { return m_TiledSurfaces; }
            bool IsMainView() const override { return m_ViewStack.empty(); }
            InstanceFrame GetInstanceFrame() override { return m_InstanceFrame; }
            bool GetCulledInstances(const DrawCommand& command, CulledInstances& out) override;
            glm::ivec2 GetViewportSize() const { return glm::ivec2(m_ViewportBuffer ? m_ViewportBuffer->GetWidth() : 0, m_ViewportBuffer ? m_ViewportBuffer->GetHeight() : 0); }

            void SetRenderPipeline(const std::string& name);
            static constexpr const char* kAutoPipeline = "auto";     // the renderer picks forward+ or deferred from what the scene holds
            std::string GetRenderPipelineName() const { std::lock_guard<std::mutex> lock(m_PipelineSelectMutex); return m_RequestedPipeline; }
            std::string GetActiveRenderPipelineName() const { std::lock_guard<std::mutex> lock(m_PipelineSelectMutex); return m_ActivePipelineName; }
            // What the active pipeline says of itself (RenderPipeline::Report), empty : nothing
            std::string GetPipelineReport();
            // Graphics thread : what the features of this frame read and draw, for a pipeline that skips passes
            bool HasTransparentFeatures() const;
            bool NeedsSceneDepth() const { return m_SceneDepthRequested; }

            void AddRenderFeature(const std::shared_ptr<RenderFeature>& feature);
            SubsurfaceBlurManager* GetSubsurfaceBlur() const { return m_SubsurfaceBlur.get(); }
            // LightingFeature bits : what the deferred lighting of this frame has to hold. On the graphics thread, the frame's draws in place.
            uint32_t LightingFeatures();
            void RemoveRenderFeature(const std::shared_ptr<RenderFeature>& feature);
            std::vector<std::string> GetRenderFeatureNames() const;
            void OnPipelineTypeRemoved(const std::string& type);

            void PresentToScreen(int screenWidth, int screenHeight) { m_ViewportBuffer->BlitToScreen(screenWidth, screenHeight); }

            void ToggleMultisampling(const bool on);

            void SetMultisampleCount(uint32_t samples);

            void SetShadowSettings(const Projects::ShadowSettings& settings);

            void SetTaaEnabled(bool enabled) { m_TaaEnabled = enabled; }
            bool IsTaaEnabled() const { return m_TaaEnabled; }
            glm::mat4 JitterProjection(const glm::mat4& projection) const override;
            int GetNoiseFrame() const override;

            // The screen-space subsurface blur runs this frame : the deferred lighting then tells it which part of the light is diffuse
            bool BlursSubsurface();

            void SetOcclusionCullingEnabled(bool enabled) { m_OcclusionCullingEnabled = enabled; }
            bool IsOcclusionCullingEnabled() const { return m_OcclusionCullingEnabled; }

            // See RenderingSettings::foliageDensity
            void SetFoliageQuality(float density, float distance, float detail)
            {
                m_FoliageDensity = density;
                m_FoliageDistance = distance;
                m_FoliageDetail = detail;
            }
            float GetFoliageDistance() const { return m_FoliageDistance; }
            OcclusionCullingManager* GetOcclusionCulling() const { return m_OcclusionCulling.get(); }

            void SetShowEditorBillboards(bool show) { m_BillboardRenderer.SetShowEditorBillboards(show); }
            bool GetShowEditorBillboards() const { return m_BillboardRenderer.GetShowEditorBillboards(); }
            uint32_t GetBillboardCount() const { return m_BillboardRenderer.GetDrawnCount(); }

            BillboardPick PickBillboard(float mouseX, float mouseY, float viewportWidth, float viewportHeight) const
            {
                return BillboardRenderer::Pick(GetSnapshot(), m_BillboardRenderer.GetShowEditorBillboards(), mouseX, mouseY, viewportWidth, viewportHeight);
            }

            std::string GetRenderGraphText() const { std::lock_guard<std::mutex> lock(m_GraphMutex); return m_GraphText; }
            std::string GetRenderGraphDot() const { std::lock_guard<std::mutex> lock(m_GraphMutex); return m_GraphDot; }

            std::string DumpFrame(const std::string& directory);

            bool WriteScreenshot(const std::string& path, std::string& error);

            std::string GetDeviceVendor();
            std::string GetRendererName();
            std::string GetDriverVersion();
            // 0 : unknown
            uint64_t GetDedicatedVideoMemoryMB();
            // What the driver says is in use on the GPU (the whole device on OpenGL, this process on Vulkan), refreshed about twice a second ; falls back on the operating system's figure
            GpuMemory::Status GetGpuMemoryStatus();
            uint32_t GetPassesCount() const { return m_PublishedPassCount; }
            uint32_t GetDrawCallsCount() const { return m_DrawCallsCount; }
            uint32_t GetPrimitivesCount() const { return m_PrimitivesCount; }
            uint32_t GetVerticesCount() const { return m_VerticesCount; }
            
            RendererAPI* GetRendererAPI() const override
            {
                if(m_RendererAPI) 
                    return m_RendererAPI.get();
                else
                    return nullptr; 
            }
            const std::shared_ptr<Mesh> GetUnitCube() override { return m_UnitCube; }
            const std::shared_ptr<Mesh> GetUnitQuad() override { return m_UnitQuad; }
            const std::shared_ptr<ShadowManager> GetShadowManager() override { return m_ShadowManager; }
            const std::shared_ptr<LightManager> GetLightManager() override { return m_LightManager; }
            const std::shared_ptr<ProbeManager> GetProbeManager() override { return m_ProbeManager; }
            const std::shared_ptr<LightmapManager> GetLightmapManager() override { return m_LightmapManager; }
            // The GI model in use : what the world asks for (settings.gi.model), resolved against the registered models. Any thread.
            GIStatus GetGIStatus() const { std::lock_guard<std::mutex> lock(m_GIStatusMutex); return m_GIStatus; }
            // What this backend and pipeline can do : what GIProvider::Supports is asked about
            GIRendererCaps GetGICaps() const;
            GIUsage GetGIUsage() const { return m_GIProvider ? m_GIProvider->GetUsage() : GIUsage{}; }     // render thread
            IGIBaker* GetGIBaker(GIBakeKind kind) override { return kind == GIBakeKind::Lightmaps ? m_LightmapBaker.get() : m_ProbeBaker.get(); }
            const std::shared_ptr<SSAOManager> GetSSAOManager() override { return m_SSAOManager; }
            const std::shared_ptr<LightCullingManager> GetLightCullingManager() override { return m_LightCullingManager; }
            const std::shared_ptr<SSRManager>& GetSSRManager() const { return m_SSRManager; }
            const std::shared_ptr<RCManager>& GetRCManager() const { return m_RCManager; }
            const std::shared_ptr<RTManager>& GetRTManager() const { return m_RTManager; }
            // The Hi-Z / colour pyramids the screen-space features share (SSR, occlusion culling).
            ScreenSpaceService* GetScreenSpaceService() const { return m_ScreenSpace.get(); }
            const std::shared_ptr<VelocityManager>& GetVelocityManager() const { return m_VelocityManager; }

        private:

            void BeginFrame();

            void SyncSceneDrawLists();
            void SyncSkyboxDrawCommand();
            void DrawFrame();
            void EndFrame();

            void ReorderDrawList();

            void BuildExecutionOrder();
            uint64_t ComputeGraphSignature() const;
            std::string GraphResourceName(const std::shared_ptr<Framebuffer>& target) const;

            void BeginRenderPass(const std::shared_ptr<RenderPass>& pass);
            void ExecuteRenderPass();
            void EndRenderPass();

            bool PrepareOcclusionCulling(const std::string& passName, const std::shared_ptr<RenderPass>& pass);
            // Culls the instances the pass is about to draw, and names the view it reads them under (m_InstanceViewKey)
            void PrepareInstanceCulling(const std::string& passName, const std::shared_ptr<RenderPass>& pass);
            bool HasTransmissiveCommands(const RenderPass& pass) const;
            void ExecuteTransmissivePass(const std::shared_ptr<RenderPass>& pass);
            void ExecuteOcclusionCulledPass(const std::string& passName, const std::shared_ptr<RenderPass>& pass);
            OcclusionCullingManager::Target MakeOcclusionTarget(const std::shared_ptr<RenderPass>& pass) const;
            // A material of the G-buffer pass is one `has` answers yes to
            bool DrawsMaterial(bool (*has)(Material&));


            std::shared_ptr<RendererAPI> m_RendererAPI;

            RenderSnapshotBuffer m_SnapshotBuffer;
            RenderSnapshotBuffer::ReadLease m_FrameLease;

            std::unordered_map<std::string, std::shared_ptr<RenderPass>> m_RenderPasses;
            std::unique_ptr<RenderPipeline> m_ActivePipeline;
            std::vector<std::shared_ptr<RenderFeature>> m_Features;
            mutable std::mutex m_FeaturesMutex;
            uint32_t m_FeatureListener = 0;
            uint32_t m_PipelineListener = 0;
            void ConnectPluginExtensions();
            void DisconnectPluginExtensions();
            mutable std::mutex m_PipelineSelectMutex;
            std::string m_RequestedPipeline = "forward+";
            uint64_t m_InstanceTotal = 0;           // instances of every batch of the scene, at the last sync
            bool m_AutoDeferred = false;
            uint32_t m_AutoQuietFrames = 0;
            std::string m_ActivePipelineName;
            std::string m_RefusedPipeline;          // the last one this GPU could not run, warned about once
            void ActivatePipeline(const std::string& name);
            void ApplyPipelineForFrame();

            std::vector<std::string> m_ExecutionOrder;
            std::vector<MemoryBarrierBit> m_ExecutionBarriers;
            RenderGraph m_Graph;
            CompiledGraph m_CompiledGraph;
            uint64_t m_GraphSignature = 0;
            mutable std::mutex m_GraphMutex;
            std::string m_GraphText;
            std::string m_GraphDot;
            std::shared_ptr<RenderPass> m_CurrentPass;
            std::vector<RenderView> m_ViewStack;
            std::vector<const DrawCommand*> m_VisibleCommands;
            ImmediateRenderer m_ImmediateRenderer;
            ThumbnailService m_ThumbnailService;
            std::vector<std::string> m_PassInsertionOrder;

            struct SyncedMesh {
                std::shared_ptr<Mesh> mesh;
                std::vector<std::shared_ptr<Material>> materials;
                glm::mat4 worldMatrix = glm::mat4(1.0f);
                std::vector<std::string> extraPasses;
                int objectId = -1;
                int componentId = -1;
                uint64_t lightmapHandle = 0;
                glm::vec4 lightmapScaleOffset = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
                LightmapTileHandles lightmapTileHandles{};
                uint64_t seenInSync = 0;
                bool moving = false;
                bool castShadows = true;
                std::shared_ptr<SkinPalette> skin;      // shared with its draw commands, the bones change in place
                std::shared_ptr<const std::vector<glm::mat4>> bonesSource;
                bool skinnedCommands = false;
                std::shared_ptr<const InstanceDraw> instances;   // shared with its draw commands
                uint64_t impostorSerial = 0;            // of the billboard its last level draws, 0 : none
            };
            ImpostorManager m_Impostors;
            std::unordered_map<uint64_t, SyncedMesh> m_SyncedMeshes;
            InstanceGrouping m_InstanceGrouping;     // the instance batches drawn together
            uint64_t m_SyncCount = 0;
            InstanceFrame m_InstanceFrame;   // advanced once a frame, in SyncSceneDrawLists
            std::chrono::steady_clock::time_point m_InstanceClockStart = std::chrono::steady_clock::now();
            uint64_t m_SyncedRoutingRevision = 0;
            Core::WorldPosition m_SyncOrigin;
            bool m_VelocityRequested = false;
            bool m_SceneDepthRequested = false;
            uint64_t m_TransparentFrame = 0;
            std::shared_ptr<Material> m_SyncedSkyMaterial;
            int m_SyncedSkyObjectId = -1;
            void RemoveSyncedMeshCommands(const SyncedMesh& synced);

            // The bone palettes of the posed skinned meshes, packed in one buffer the skinning shaders read (binding 28)
            void UploadSkinPalettes();
            std::shared_ptr<StorageBuffer> m_SkinBuffer;
            uint32_t m_SkinCapacity = 0;
            uint64_t m_SkinSignature = 0;
            std::vector<glm::mat4> m_SkinScratch;
            
            std::unordered_map<std::string, std::vector<std::string>> m_RenderPassDependencies;
            std::unordered_map<std::string, std::vector<std::string>> m_RenderPassDependents;

            std::shared_ptr<Mesh> m_UnitCube = nullptr;
            std::shared_ptr<Mesh> m_UnitQuad = nullptr;

            std::shared_ptr<Framebuffer> m_ViewportBuffer;

            // 16-bit float, linear, unclamped. A lit pixel is far above 1 and an 8-bit target would clip it before tonemapping.
            std::shared_ptr<Framebuffer> m_SceneBuffer;

            std::shared_ptr<Shader> m_TonemapShader;
            std::shared_ptr<Material> m_TonemapMaterial;
            std::shared_ptr<RenderPass> m_TonemapPass;
            void EnsureTonemapPass();

            std::shared_ptr<Framebuffer> m_PostBuffers[2];

            // The scene drawn under the display's size (RenderPipeline::RenderScale). Its targets follow the pipeline, the viewport and the post buffers the display.
            glm::ivec2 SceneSizeFor(const glm::ivec2& display) const;
            void ResizeScene(const glm::ivec2& size);
            uint32_t BringToDisplay(uint32_t color);        // the scene's picture at the display's size, in m_DisplayBuffer
            void CopySceneDepthToViewport();
            std::shared_ptr<Framebuffer> m_DisplayBuffer;   // made when first needed
            std::shared_ptr<Material> m_EnlargeMaterial, m_DepthEnlargeMaterial;
            std::shared_ptr<RenderPass> m_DepthEnlargePass;
            bool m_DisplayBufferUsed = false;               // the last frame went through it : what an .hdr screenshot reads
            bool m_SceneSizeDirty = false;                  // a new pipeline : its targets may not have the size the scene already has
            float m_TextureMipBias = 0.0f;                  // of the frame : below 0 while the picture is rebuilt from jittered frames
            std::unordered_map<Framebuffer*, std::shared_ptr<RenderPass>> m_FullscreenPasses;
            uint32_t RunPostProcess();
            bool RunTransparentFeatures(const std::shared_ptr<RenderPass>& pass);

            void DrawPluginOverlays(bool intoTextures);
            std::shared_ptr<RenderPass> m_OverlayPass;

            void ResolveSceneToViewport();

            int GetDisplayMode() const;

            std::shared_ptr<ShadowManager> m_ShadowManager;
            std::vector<DrawCommand> shadowDrawList = {};
            std::unordered_map<uint64_t, size_t> shadowDrawCommandsLookup;
            std::shared_ptr<LightManager> m_LightManager;
            std::shared_ptr<ProbeManager> m_ProbeManager;
            std::shared_ptr<LightmapManager> m_LightmapManager;

            void UpdateGIModel();
            void ApplyGISettings();
            void PublishGIStatus();
            std::unique_ptr<IGIBaker> m_LightmapBaker;
            std::unique_ptr<IGIBaker> m_ProbeBaker;
            std::unique_ptr<GIProvider> m_GIProvider;      // the render thread's : the others read m_GIStatus
            std::string m_GIModelRequested;
            std::string m_GISettingsText;
            GIStatus m_GIStatus;
            mutable std::mutex m_GIStatusMutex;
            std::shared_ptr<SSAOManager> m_SSAOManager;
            std::shared_ptr<ScreenSpaceService> m_ScreenSpace;
            std::shared_ptr<SSRManager> m_SSRManager;
            std::shared_ptr<RCManager> m_RCManager;
            std::shared_ptr<RTManager> m_RTManager;
            std::shared_ptr<VelocityManager> m_VelocityManager;
            std::shared_ptr<TaaManager> m_TaaManager;
            std::shared_ptr<FogManager> m_FogManager;
            std::shared_ptr<SubsurfaceBlurManager> m_SubsurfaceBlur;
            std::shared_ptr<TransmissionManager> m_TransmissionManager;
            std::atomic<bool> m_TaaEnabled{false};
            std::shared_ptr<LightCullingManager> m_LightCullingManager;
            BillboardRenderer m_BillboardRenderer;
            SpriteRenderer m_SpriteRenderer;
            TiledSurface::TiledSurfaceRenderer m_TiledSurfaces;
            std::shared_ptr<OcclusionCullingManager> m_OcclusionCulling;
            std::atomic<bool> m_OcclusionCullingEnabled{true};
            std::atomic<float> m_FoliageDensity{1.0f}, m_FoliageDistance{1.0f}, m_FoliageDetail{1.0f};
            std::shared_ptr<InstanceCullingManager> m_InstanceCulling;
            std::string m_InstanceViewKey;      // empty outside the passes of DrawFrame, and in pushed views : no per-instance culling
            int m_OcclusionPhase = 0;
            int m_TransmissionPhase = 0;
            uint64_t m_TransmissionHandle = 0;

            std::mutex m_PipelineMutex;
            std::unordered_map<PipelineSpecifications,std::shared_ptr<Pipeline>,PipelineSpecsHash> m_Pipelines;
            std::unordered_map<ComputePipelineSpecifications,std::shared_ptr<ComputePipeline>,ComputePipelineSpecsHash> m_ComputePipelines;

            bool m_MultisamplingEnabled = false;

            std::shared_ptr<RendererSettings> m_Settings;

            bool m_NeedExecutionOrderRebuild = false;

            DebugViewState m_DebugView;
            DebugViewState m_PendingDebugView;
            mutable std::mutex m_DebugViewMutex;
            std::atomic<uint32_t> m_LightingTerms{LightingTermsAll};
            bool m_SkipFullscreenCommands = false;

            std::atomic<uint32_t> m_PublishedPassCount{0};
            std::atomic<int> m_PublishedLightCount{0};

            std::atomic<uint32_t> m_DrawCallsCount{0};
            std::atomic<uint32_t> m_PrimitivesCount{0};
            std::atomic<uint32_t> m_VerticesCount{0};
            std::unordered_map<uint64_t, uint32_t> m_CommandRefCount;
            std::atomic<uint64_t> m_ContentEpoch{ 0 };
            std::atomic<uint64_t> m_GpuMemoryUsed{0};
            std::atomic<uint64_t> m_GpuMemoryBudget{0};
            std::atomic<int64_t> m_GpuMemoryStamp{0};
    };
}