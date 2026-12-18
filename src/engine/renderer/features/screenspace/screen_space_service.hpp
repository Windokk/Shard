#pragma once

#include <cstdint>
#include <memory>

namespace Shard::Engine::Rendering {

    class IRenderContext;
    class Texture2D;
    class ComputeShader;
    class ComputePipeline;

    // What a Hi-Z cell keeps when four cells are merged. The depth is reversed (1 near, 0 far).
    enum class HiZMode
    {
        Farthest,   // the smallest depth : an occlusion test against it never culls what could be visible (occlusion culling)
        Closest     // the greatest depth : a ray still in front of a cell cannot hit inside it, the march skips the cell (SSR, and the screen-space GI models)
    };

    // The depth buffer a Hi-Z is built from.
    struct HiZSource
    {
        uint32_t depthTexture = 0;
        bool multisampled = false;
        uint32_t samples = 1;
    };

    // A Hi-Z mip chain (R32F). Created by ScreenSpaceService::EnsureHiZ, owned by whoever builds it : a view, a pass.
    struct HiZPyramid
    {
        std::shared_ptr<Texture2D> texture;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t levels = 0;
        HiZMode mode = HiZMode::Farthest;

        bool IsValid() const { return texture != nullptr; }
    };

    // A mip chain of the scene colour (RGBA16F, bright texels weighted down), sampled by level : blurred reflections, and the previous frame's colour for the screen-space GI.
    struct ColorPyramid
    {
        std::shared_ptr<Texture2D> texture;
        uint64_t bindlessHandle = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t levels = 0;

        bool IsValid() const { return texture != nullptr; }
    };

    // The pyramids the screen-space features share : the compute shaders that build them, and the textures of the main view.
    // SSR, the occlusion culling and (next) SSGI / radiance cascades build and read their pyramids through it instead of each carrying its own copy.
    // Hi-Z keeps one chain per depth buffer : the culling builds several per frame (a chain per pass, from that pass's depth), the main view's chain is `MainHiZ()`.
    class ScreenSpaceService
    {
        public:

            void Init(IRenderContext* renderer);

            // false on the null RHI or when a shader is missing : nothing can be built.
            bool IsReady() const { return m_Ready; }

            // floor(log2(max(w, h))) + 1
            static uint32_t MipLevels(uint32_t width, uint32_t height);

            // (Re)creates the chain when the size changed. `maxLevels` 0 : every level down to 1x1.
            bool EnsureHiZ(HiZPyramid& pyramid, uint32_t width, uint32_t height, HiZMode mode, uint32_t maxLevels = 0);

            // Level 0 from the depth buffer, then every reduction. Dispatches on the compute queue of the render context.
            void BuildHiZ(const HiZPyramid& pyramid, const HiZSource& source);

            bool EnsureColorPyramid(ColorPyramid& pyramid, uint32_t width, uint32_t height, uint32_t maxLevels = 0);

            void BuildColorPyramid(const ColorPyramid& pyramid, uint32_t sceneColorTexture);

            // The main view's pyramids. Whichever screen-space feature needs them first in the frame builds them (SSR, SSGI), the others read the same textures :
            // call Prepare* from the pass, it builds once per frame and returns false when the chain could not be created.
            // The Hi-Z is the closest depth of the prepass, the colour pyramid is the scene colour as the pass runs (after the forward pass : the colour of this frame).
            HiZPyramid& MainHiZ() { return m_MainHiZ; }
            ColorPyramid& MainColor() { return m_MainColor; }

            // Once per frame, before any pass : the main chains are stale again.
            void BeginFrame();

            bool PrepareMainHiZ(uint32_t width, uint32_t height, const HiZSource& source);
            bool PrepareMainColor(uint32_t width, uint32_t height, uint32_t sceneColorTexture);

            static constexpr uint32_t kMainHiZLevels = 10;
            static constexpr uint32_t kMainColorLevels = 9;

        private:

            void Dispatch(const std::shared_ptr<ComputePipeline>& pipeline, uint32_t width, uint32_t height);

            IRenderContext* m_Renderer = nullptr;
            bool m_Ready = false;

            std::shared_ptr<ComputeShader> m_HiZInitShader, m_HiZInitMsShader, m_HiZReduceShader, m_ColorInitShader, m_ColorReduceShader;
            std::shared_ptr<ComputePipeline> m_HiZInitPipeline, m_HiZInitMsPipeline, m_HiZReducePipeline, m_ColorInitPipeline, m_ColorReducePipeline;

            HiZPyramid m_MainHiZ;
            ColorPyramid m_MainColor;
            bool m_MainHiZBuilt = false;
            bool m_MainColorBuilt = false;
    };

}
