#pragma once

#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh.hpp"

#include <glm/glm.hpp>
#include <memory>
#include <vector>

#include "engine/renderer/rhi/backends/opengl/profiling/gl_gpu_profiler.hpp"

namespace Shard::Engine::Rendering{

    class Shader;

    class GLRendererAPI : public RendererAPI{
        
        public :
            void ExecuteDrawCommand(const DrawCommand& command, const std::shared_ptr<RenderPass> pass) override;

            void ExecuteComputeDispatch(const std::shared_ptr<ComputePipeline> pipeline, uint32_t groupsX, uint32_t groupsY, uint32_t groupsZ) override;
            void ExecuteComputeDispatchIndirect(const std::shared_ptr<ComputePipeline> pipeline, uint32_t bufferHandle, uint32_t offset) override;

            void MemoryBarrier(MemoryBarrierBit barriers) override;
            void WaitForGPU() override;

            void DrawOverlay(const OverlayProxy& overlay, uint32_t width, uint32_t height) override;
            void ReleaseOverlayGeometry(const uint32_t gpu[3]) override;

            void PushDebugGroup(const char* name) override;
            void PopDebugGroup() override;

            const ComputeLimits& GetComputeLimits() override;

            void ToggleMultisampling(const bool on) override;

            void BindTextureUnit(uint32_t binding, uint32_t handle) override;

            void SetViewport(uint32_t x, uint32_t y,
                                        uint32_t width, uint32_t height) override;

            void SetClearColor(float r, float g, float b, float a) override;

            glm::vec4 GetClearColor() override;

            void Clear(ClearBit clearBits, float depth) override;
            void ApplyDefaultState() override;

            void SetIndirectDrawBuffer(uint32_t bufferHandle) override;

            GpuProfiler* GetGpuProfiler() override;
            bool SupportsBlockCompression() override;
            bool SupportsBindlessTextures() override;
            void SetDepthSweep(DepthSweep sweep) override;
            bool IsDepthPrepassCandidate(const DrawCommand& command, const RenderPass& pass) override;
            void InvalidateStateCache() override;
            void SetDebugView(const DebugViewState& state) override;

            std::string GetDeviceVendor() override;
            std::string GetRendererName() override;
            std::string GetDriverVersion() override;
            uint64_t GetDedicatedVideoMemoryMB() override;
            GpuMemory::Status QueryGpuMemory() override;

        private:

            std::unique_ptr<GLGpuProfiler> m_GpuProfiler;
            ComputeLimits m_ComputeLimits;
            bool m_ComputeLimitsQueried = false;

            // State of the previous draw. Chunked meshes issue many draws with the same pass, pipeline and material, so the slow string-keyed uniform uploads are skipped. Forgotten with the GL state cache.
            struct LastDraw {
                const RenderPass* pass = nullptr;
                const Pipeline* pipeline = nullptr;
                const Material* material = nullptr;
                glm::mat4 modelMatrix = glm::mat4(1.0f);
                uint32_t objectID = 0;
                uint64_t lightmapHandle = 0;
                glm::vec4 lightmapScaleOffset = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f);
                LightmapTileHandles lightmapTileHandles{};
            } m_LastDraw;

            void BindLightmap(const DrawCommand& command, const std::shared_ptr<Shader>& shader);

            void BindMesh(std::shared_ptr<Mesh> mesh);

            void BindPipeline(std::shared_ptr<Pipeline> pipeline);

            void BindMaterial(std::shared_ptr<Material> mat, std::shared_ptr<Shader> shader);

            void BindPassData(const std::shared_ptr<RenderPass> pass, std::shared_ptr<Pipeline> pipeline);

            void BindPassData(const std::shared_ptr<RenderPass> pass, std::shared_ptr<Material> material);

            void DrawIndexed(const std::shared_ptr<Pipeline> pipeline, uint32_t indexCount, uint32_t indexOffset, uint32_t instanceCount = 1);

            void DrawInstances(const DrawCommand& command, const std::shared_ptr<Pipeline>& pipeline);
            void DrawIndexedIndirect(const std::shared_ptr<Pipeline> pipeline, uint32_t slot);

            uint32_t m_IndirectBuffer = 0;

            // No attributes : the shaders of the full screen and procedural draws build their vertices. The core profile still refuses a draw with no vertex array bound,
            // which is what a frame with no mesh in view would leave. Made at the first such draw.
            uint32_t m_EmptyVertexArray = 0;

            void BindEmptyVertexArray();

            void DrawFullScreenTriangle();

            // The instances of a tiled surface's grid, with the pipeline bound
            void DrawSurface(const DrawCommand& command, const std::shared_ptr<Pipeline>& pipeline);

            void ExecuteDepthOnlyDraw(const DrawCommand& command);
            // Turns the shader's depthPrepass switch on, until the depth sweep ends
            void EnableDepthPrepassSwitch(const std::shared_ptr<Shader>& shader);

            DepthSweep m_Sweep = DepthSweep::None;
            std::vector<std::shared_ptr<Shader>> m_PrepassShaders;
    };
}