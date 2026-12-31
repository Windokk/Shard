#pragma once

#include <array>
#include <memory>
#include <unordered_map>
#include <vector>

#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh.hpp"
#include "engine/renderer/rhi/render_pass.hpp"
#include "engine/renderer/rhi/gpu_profiler.hpp"

#include "vk_buffer.hpp"
#include "vk_context.hpp"
#include "vk_image.hpp"

namespace Shard::Engine::Rendering {

    class VKFramebuffer;
    class VKProgram;
    class VKShader;
    class VKPipeline;
    class VKMesh;
    class VKStorageBuffer;
    class StorageBuffer;

    namespace VK {

        struct RenderTarget
        {
            Image* color = nullptr;
            Image* depth = nullptr;
            VkImageView colorView = VK_NULL_HANDLE;
            VkImageView depthView = VK_NULL_HANDLE;

            static constexpr uint32_t kMaxExtraColors = 7;
            Image* extraColors[kMaxExtraColors] = {};
            VkImageView extraColorViews[kMaxExtraColors] = {};
            uint32_t extraColorCount = 0;

            uint32_t ColorCount() const { return color ? 1 + extraColorCount : 0; }
            Image* ColorAt(uint32_t index) const { return index == 0 ? color : extraColors[index - 1]; }
            VkImageView ColorViewAt(uint32_t index) const { return index == 0 ? colorView : extraColorViews[index - 1]; }
            uint32_t width = 0;
            uint32_t height = 0;
            uint32_t layers = 1;
            VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;

            bool IsValid() const { return color || depth; }
            VkFormat ColorFormat() const { return color ? color->format : VK_FORMAT_UNDEFINED; }
            VkFormat DepthFormat() const { return depth ? depth->format : VK_FORMAT_UNDEFINED; }

            uint64_t Key() const;
        };
    }

    // Vulkan implementation of RendererAPI. The interface is stateful like GL (bind, set, draw), so that state is kept as tables and resolved against shader reflection into descriptor sets at draw.
    // A render pass begins on the first draw into the target, or when a pending clear is flushed, so a Clear after Bind becomes its load op.
    class VKRendererAPI final : public RendererAPI
    {
        public:

            VKRendererAPI();
            ~VKRendererAPI() override;

            static VKRendererAPI* Get() { return s_Instance; }

            bool Init();

            void ExecuteDrawCommand(const DrawCommand& command, const std::shared_ptr<RenderPass> pass) override;
            void ExecuteComputeDispatch(const std::shared_ptr<ComputePipeline> pipeline, uint32_t groupsX, uint32_t groupsY, uint32_t groupsZ) override;
            void ExecuteComputeDispatchIndirect(const std::shared_ptr<ComputePipeline> pipeline, uint32_t bufferHandle, uint32_t offset) override;
            void MemoryBarrier(MemoryBarrierBit barriers) override;
            void WaitForGPU() override;
            const ComputeLimits& GetComputeLimits() override { return m_ComputeLimits; }
            void ToggleMultisampling(const bool on) override { (void)on; }
            void BindTextureUnit(uint32_t binding, uint32_t handle) override;
            void SetViewport(uint32_t x, uint32_t y, uint32_t width, uint32_t height) override;
            void SetClearColor(float r, float g, float b, float a) override { m_ClearColor = glm::vec4(r, g, b, a); }
            glm::vec4 GetClearColor() override { return m_ClearColor; }
            void Clear(ClearBit clearBits, float depth) override;
            void SetIndirectDrawBuffer(uint32_t bufferHandle) override { m_IndirectBuffer = bufferHandle; }
            void InvalidateStateCache() override;
            void SetDepthSweep(DepthSweep sweep) override;
            bool IsDepthPrepassCandidate(const DrawCommand& command, const RenderPass& pass) override;
            bool SupportsBindlessTextures() override { return true; }     // descriptor indexing is required by the context
            bool SupportsRayQuery() override { return VK::Context::Get().GetCaps().rayQuery; }
            void SetTextureMipBias(float bias) override { VK::Context::Get().SetMipBias(bias); }
            bool SupportsRayReconstruction() const override { return VK::Context::Exists() && VK::Context::Get().GetRayReconstruction().IsAvailable(); }
            bool ReconstructRays(const RayReconstructionFrame& frame) override;
            void ShutdownRayReconstruction() override;
            bool SupportsBlockCompression() override { return VK::Context::Get().GetCaps().blockCompression; }
            GpuProfiler* GetGpuProfiler() override;
            void PersistCaches() override;
            void SetDebugView(const DebugViewState& state) override;
            void BeginFrame() override;
            void EndFrame() override;

            void DrawOverlay(const OverlayProxy& overlay, uint32_t width, uint32_t height) override;

            bool GetUIBackendInfo(UIBackendInfo& out) override;
            void SetUITextureHooks(const UITextureHooks& hooks) override { m_UIHooks = hooks; }
            uint64_t GetUITextureID(uint32_t handle) override;
            bool PresentUI(const UIDrawCallback& draw, uint32_t windowWidth, uint32_t windowHeight, const float clearColor[4]) override;

            std::string GetDeviceVendor() override;
            std::string GetRendererName() override;
            std::string GetDriverVersion() override;
            uint64_t GetDedicatedVideoMemoryMB() override;
            GpuMemory::Status QueryGpuMemory() override;

            void BindStorageBuffer(uint32_t binding, uint32_t bufferId);
            void BindAccelerationStructure(uint32_t binding, VkAccelerationStructureKHR structure);
            void BindStorageImage(uint32_t unit, uint32_t textureId, TextureAccess access, uint32_t mip);

            void SetTarget(VKFramebuffer* target);
            VKFramebuffer* GetTarget() const { return m_Target; }

            void SetTargetOverride(const VK::RenderTarget* target);

            void DrawDirect(const DrawCommand& command, const std::shared_ptr<Pipeline>& pipeline);

            void ForgetTarget(const VKFramebuffer* target);

            void EndRendering();

            bool IsRendering() const { return m_RenderingActive; }

            bool PresentImage(VK::Image& color, uint32_t screenWidth, uint32_t screenHeight);

            void PushDebugGroup(const char* name) override;
            void PopDebugGroup() override;

            uint32_t GetBoundTextureUnit(uint32_t unit) const { return unit < m_TextureUnits.size() ? m_TextureUnits[unit] : 0; }

        private:

            struct UITexture
            {
                VkImageView view = VK_NULL_HANDLE;
                VkSampler sampler = VK_NULL_HANDLE;
                uint64_t id = 0;
            };

            void ReleaseUITexture(uint64_t id);

            UITextureHooks m_UIHooks;
            std::unordered_map<uint32_t, UITexture> m_UITextures;

            struct ImageUnit
            {
                uint32_t texture = 0;
                TextureAccess access = TextureAccess::ReadWrite;
                uint32_t mip = 0;
            };

            void BeginRendering();
            void PrepareSampledImages(VKShader& shader);

            bool BindDescriptors(VKProgram& program, VkPipelineBindPoint bindPoint, bool layoutChanged, bool priority);
            void DispatchCommon(const std::shared_ptr<ComputePipeline>& pipelineBase, uint32_t groupsX, uint32_t groupsY, uint32_t groupsZ, class VKStorageBuffer* indirect, uint32_t indirectOffset);

            // In target pixels, from the bottom left.
            void SetScissor(const VkRect2D* rect);

            void IssueDraw(const DrawCommand& command, const std::shared_ptr<Pipeline>& pipeline, bool fullscreen, bool depthOnly);

            void BindPassData(const std::shared_ptr<RenderPass> pass, std::shared_ptr<Pipeline> pipeline);
            void BindPassData(const std::shared_ptr<RenderPass> pass, std::shared_ptr<Material> material);
            void BindLightmap(const DrawCommand& command, const std::shared_ptr<Shader>& shader);
            void ExecuteDepthOnlyDraw(const DrawCommand& command);
            // Turns the shader's depthPrepass switch on, until the depth sweep ends
            void EnableDepthPrepassSwitch(const std::shared_ptr<Shader>& shader);

            enum class PassGlobalsKind { World = 0, Camera = 1, DepthSweep = 2, Count = 3 };
            bool NeedsPassGlobalsUpdate(uint32_t shaderId, PassGlobalsKind kind);

            static VKRendererAPI* s_Instance;

            VK::Context m_Context;
            bool m_Initialised = false;

            ComputeLimits m_ComputeLimits;
            glm::vec4 m_ClearColor = glm::vec4(0, 0, 0, 1);

            std::array<uint32_t, 80> m_TextureUnits{};
            std::array<ImageUnit, 16> m_ImageUnits{};
            std::array<uint32_t, 48> m_StorageBuffers{};
            std::array<VkAccelerationStructureKHR, 40> m_AccelerationStructures{};    // same binding points as the storage buffers
            uint32_t m_IndirectBuffer = 0;

            VKFramebuffer* m_Target = nullptr;
            VK::RenderTarget m_OverrideTarget;
            bool m_HasOverride = false;
            bool HasTarget() const { return m_Target != nullptr || m_HasOverride; }
            VK::RenderTarget m_ActiveTarget;
            bool m_RenderingActive = false;
            ClearBit m_PendingClear = ClearBit::None;
            VkViewport m_Viewport{};
            bool m_ViewportSet = false;

            VkPipeline m_BoundPipeline = VK_NULL_HANDLE;
            VkPipelineBindPoint m_BoundBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            VkBuffer m_BoundVertexBuffer = VK_NULL_HANDLE;
            VkBuffer m_BoundIndexBuffer = VK_NULL_HANDLE;
            bool m_DynamicStateValid = false;
            VkCullModeFlags m_CullMode = 0;
            bool m_DepthTest = false, m_DepthWrite = false;
            VkCompareOp m_DepthCompare = VK_COMPARE_OP_GREATER;
            float m_PendingClearDepth = 0.0f;   // what the next depth clear writes
            VkPrimitiveTopology m_Topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkViewport m_BoundViewport{};
            bool m_BoundViewportValid = false;
            VkRect2D m_Scissor{};
            bool m_ScissorSet = false;
            VkRect2D m_BoundScissor{};

            struct OverlayResources
            {
                std::shared_ptr<Shader> shader;
                std::shared_ptr<Pipeline> pipeline;
                std::shared_ptr<StorageBuffer> vertices, indices;
                uint32_t vertexCapacity = 0, indexCapacity = 0;
                bool failed = false;
            };
            OverlayResources m_Overlay;

            DepthSweep m_Sweep = DepthSweep::None;
            std::vector<std::shared_ptr<Shader>> m_PrepassShaders;
            bool m_ForceLine = false;

            struct LastDraw
            {
                const RenderPass* pass = nullptr;
                const Pipeline* pipeline = nullptr;
                const Material* material = nullptr;
                glm::mat4 modelMatrix = glm::mat4(1.0f);
                uint32_t objectID = 0;
                uint64_t lightmapHandle = 0;
                glm::vec4 lightmapScaleOffset = glm::vec4(0);
                LightmapTileHandles lightmapTileHandles{};
            };
            LastDraw m_LastDraw;

            uint32_t m_PassGlobalsShader[static_cast<size_t>(PassGlobalsKind::Count)] = {};
            bool m_PassGlobalsValid[static_cast<size_t>(PassGlobalsKind::Count)] = {};

            std::unique_ptr<GpuProfiler> m_GpuProfiler;
            std::vector<std::string> m_Labels;

            VK::Buffer m_DummyBuffer;
            VkDeviceSize m_DummyBufferSize = 1024;

            VkPipelineLayout m_BoundLayout = VK_NULL_HANDLE;
            std::array<VkDescriptorSet, BindingSets::Count> m_BoundSets{};
            bool m_DepthEqual = false;
    };

}
