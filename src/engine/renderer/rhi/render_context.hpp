#pragma once

#include <memory>
#include <string>
#include <vector>

#include "engine/renderer/rhi/render_pass.hpp"
#include "engine/renderer/rhi/render_view.hpp"
#include "engine/renderer/rhi/render_snapshot.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/pipelines/pipeline.hpp"
#include "engine/renderer/rhi/pipelines/compute_pipeline.hpp"

namespace Shard::Engine::Rendering {

    class Framebuffer;
    struct FramebufferSpecifications;
    struct TextureSpecifications;
    class Texture2D;
    class Texture2DArray;
    class StorageBuffer;
    class Shader;
    class Mesh;
    class Material;
    class LightManager;
    class ShadowManager;
    class ProbeManager;
    class LightmapManager;
    class IGIBaker;
    enum class GIBakeKind;
    class SSAOManager;
    class SSRManager;
    class LightCullingManager;
    namespace TiledSurface {
        class ITiledSurface;
        struct TiledSurfaceDesc;
    }

    class ImmediateRenderer;
    class ThumbnailService;

    // The pass that draws on the scene's HDR target after the opaque geometry and before the post-process and the tonemap, with the scene's depth attached and tested.
    // A feature puts its draw commands in it with IRenderContext::AddOrUpdateCommands({...}, {kTransparentPassName}, false) from RenderFeature::TransparentPass, and removes them the same way.
    // The pass draws back to front, farthest command first by the view depth of its bounds centre. Inside one command the shader orders instances.
    inline constexpr const char* kTransparentPassName = "TransparentPass";

    class IRenderContext{
        public:
            virtual ~IRenderContext() = default;

            virtual std::shared_ptr<Pipeline> GetOrAddPipeline(const PipelineSpecifications &specs) = 0;
            virtual std::shared_ptr<ComputePipeline> GetOrAddComputePipeline(const ComputePipelineSpecifications &specs) = 0;
            virtual void DispatchCompute(const std::shared_ptr<ComputePipeline> pipeline, uint32_t groupsX, uint32_t groupsY, uint32_t groupsZ, MemoryBarrierBit barriersAfter = MemoryBarrierBit::None) = 0;

            // The group counts (three 32-bit words : x, y, z) are read from `arguments` at `offset` (a multiple of 4), after a compute pass wrote them. That pass must end with
            // MemoryBarrierBit::Command | ShaderStorage, or the counts may be stale. The counts are not clamped to GetComputeLimits : the writer keeps them inside.
            // Does nothing on a host without this call or a renderer. thread : graphics.
            virtual void DispatchComputeIndirect(const std::shared_ptr<ComputePipeline> pipeline, const std::shared_ptr<StorageBuffer>& arguments, uint32_t offset, MemoryBarrierBit barriersAfter = MemoryBarrierBit::None) { (void)pipeline; (void)arguments; (void)offset; (void)barriersAfter; }

            virtual void AddOrUpdateCommands(const std::vector<DrawCommand>& commands, const std::vector<std::string>& passes, bool addToShadowDrawList) = 0;
            virtual void RemoveCommands(const std::vector<uint64_t> commandsID, const std::vector<std::string>& passes, bool removeFromShadowDrawList) = 0;

            virtual void AddRenderPass(const std::shared_ptr<RenderPass> pass, const std::string& name, const std::vector<std::string>& dependencies) = 0;
            virtual void RemoveRenderPass(const std::string& name) = 0;
            virtual void AddDependencyToPass(const std::string& passName, const std::string& dependencyName) = 0;
            virtual void RemoveDependencyFromPass(const std::string &passName, const std::string &dependencyName) = 0;
            virtual std::shared_ptr<RenderPass> GetRenderPass(const std::string& name) const = 0;
            virtual bool HasRenderPass(const std::string& name) const = 0;
            virtual std::vector<DrawCommand>* GetShadowDrawList() = 0;

            virtual void PushView(const RenderView& view) = 0;
            virtual void PopView() = 0;
            virtual bool HasViewOverride() const = 0;
            virtual bool GetCurrentView(RenderView& out) = 0;
            virtual void RenderImmediate(const std::shared_ptr<RenderPass>& pass, const RenderView& view) = 0;

            virtual RenderSnapshotBuffer& GetSnapshotBuffer() = 0;
            virtual const RenderSnapshot& GetSnapshot() const = 0;

            // Plugins build GPU objects through these : a plugin is a separate binary, it must not call the engine's own factories.
            virtual std::shared_ptr<Shader> CreateShader(const std::string& vertexPath, const std::string& fragmentPath) { (void)vertexPath; (void)fragmentPath; return nullptr; }
            virtual std::shared_ptr<Framebuffer> CreateFramebuffer(const FramebufferSpecifications& specs) { (void)specs; return nullptr; }
            virtual std::shared_ptr<Material> CreateMaterial(const std::shared_ptr<Shader>& shader, const std::shared_ptr<Pipeline>& pipeline) { (void)shader; (void)pipeline; return nullptr; }
            virtual void DrawFullscreen(const std::shared_ptr<Material>& material, const std::shared_ptr<Framebuffer>& target) { (void)material; (void)target; }

            // The same rule for everything a streamed or computed plugin feature keeps on the GPU : a plugin links its own copy of the RHI, which is never initialised, so
            // the host builds the object. All of them return null without a renderer (a null host still answers, with objects that draw nothing). thread : graphics.
            //   texture : `pixels` may be null (zeroes), the format is any of TextureInternalFormat's colour ones, R16 included
            //   texture array : layers of one format and size (a page atlas), filled with Texture2DArray::UpdateLayers
            //   storage buffer : what a compute shader reads and writes
            //   compute shader : a .comp of the project or of a plugin, dispatched through GetOrAddComputePipeline and DispatchCompute
            virtual std::shared_ptr<Texture2D> CreateTexture(const TextureSpecifications& specs, const void* pixels) { (void)specs; (void)pixels; return nullptr; }
            virtual std::shared_ptr<Texture2DArray> CreateTextureArray(const TextureSpecifications& specs, uint32_t layers) { (void)specs; (void)layers; return nullptr; }
            virtual std::shared_ptr<StorageBuffer> CreateStorageBuffer(uint32_t bytes) { (void)bytes; return nullptr; }
            virtual std::shared_ptr<ComputeShader> CreateComputeShader(const std::string& path) { (void)path; return nullptr; }
            //   compute shader with defines : each "NAME" or "NAME=VALUE" is a #define of the .comp, so one file gives a shader per combination (a permutation of modules, a
            //   workgroup size). The same file with the same defines is not compiled twice on Vulkan (disk cache). Check IsValid() : a shader that failed to compile does nothing.
            virtual std::shared_ptr<ComputeShader> CreateComputeShader(const std::string& path, const std::vector<std::string>& defines) { (void)path; (void)defines; return nullptr; }
            //   the same without waiting for the compiler : the shader exists at once and does nothing until Poll() says it is ready (IsCompiling() meanwhile)
            virtual std::shared_ptr<ComputeShader> CreateComputeShaderAsync(const std::string& path, const std::vector<std::string>& defines) { (void)path; (void)defines; return nullptr; }

            // A terrain or a planet drawn from pages of heights the caller supplies (features/tiled_surface/tiled_surface.hpp, which the caller includes). null
            // when there is no renderer or the description is refused. Any thread ; releasing the surface removes it from the picture.
            virtual std::shared_ptr<TiledSurface::ITiledSurface> CreateTiledSurface(const TiledSurface::TiledSurfaceDesc& desc) { (void)desc; return nullptr; }

            virtual std::shared_ptr<Framebuffer> GetViewportFramebuffer() const = 0;
            virtual glm::mat4 JitterProjection(const glm::mat4& projection) const { return projection; }

            virtual int GetNoiseFrame() const { return 0; }

            virtual RendererAPI* GetRendererAPI() const = 0;

            virtual const std::shared_ptr<Mesh> GetUnitCube() = 0;
            virtual const std::shared_ptr<Mesh> GetUnitQuad() = 0;

            virtual const std::shared_ptr<ShadowManager> GetShadowManager() = 0;
            virtual const std::shared_ptr<LightManager> GetLightManager() = 0;
            virtual const std::shared_ptr<ProbeManager> GetProbeManager() = 0;
            virtual const std::shared_ptr<LightmapManager> GetLightmapManager() = 0;

            // Bake control (lightmaps, probes) : what the editor, the console and the components call in place of the managers. null without a renderer.
            virtual IGIBaker* GetGIBaker(GIBakeKind kind) = 0;
            virtual const std::shared_ptr<SSAOManager> GetSSAOManager() = 0;
            virtual const std::shared_ptr<LightCullingManager> GetLightCullingManager() = 0;
            virtual ImmediateRenderer* GetImmediateRenderer() = 0;
            virtual ThumbnailService* GetThumbnailService() = 0;

            // What the scene is drawn into : the display's size, or less when the pipeline enlarges its picture itself (RenderPipeline::RenderScale).
            // New methods go here : native plugins call the ones above by their place in this list.
            virtual std::shared_ptr<Framebuffer> GetSceneFramebuffer() const { return GetViewportFramebuffer(); }
    };
}
