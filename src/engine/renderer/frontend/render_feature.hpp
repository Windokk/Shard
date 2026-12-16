#pragma once

#include <cstdint>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "engine/renderer/rhi/render_snapshot.hpp"
#include "engine/renderer/rhi/render_view.hpp"

namespace Shard::Engine::Rendering {

    class Renderer;
    class Framebuffer;

    struct PostProcessContext
    {
        uint32_t inputColor = 0;
        uint32_t depth = 0;
        std::shared_ptr<Framebuffer> output;
        uint32_t width = 0;
        uint32_t height = 0;
        // 0 unless velocity is on. RG16F, history is at uv - velocity. historyValid is false on the first frame and after a camera or size change.
        uint32_t velocity = 0;
        bool historyValid = false;
    };

    // The pass that draws on the scene's HDR target after the opaque geometry and before the post-process and the tonemap, with the scene's depth attached and tested.
    // A feature puts its draw commands in it with IRenderContext::AddOrUpdateCommands({...}, {kTransparentPassName}, false) from TransparentPass, and removes them the same way.
    // The pass draws back to front, farthest command first by the view depth of its bounds centre. Inside one command the shader orders instances.
    inline constexpr const char* kTransparentPassName = "TransparentPass";

    struct TransparentContext
    {
        // The camera of the frame, jittered like the scene pass. Depth is reversed (rhi/depth_convention.hpp) : 1 at the near plane, 0 at the far plane or at infinity,
        // an empty pixel is 0, and the linear view depth of a perspective projection P is P[3][2] / (depth + P[2][2]).
        RenderView view;

        // Depth of the opaque scene as a single-sample texture a shader or a compute pass can sample (soft particles, depth collision), or 0 when it is not available.
        // It is there when NeedsSceneDepth() is true and the camera is valid. Not the depth attached to the scene target, which cannot be sampled while it is drawn into.
        uint32_t sceneDepth = 0;

        uint32_t width = 0;
        uint32_t height = 0;

        // Counts the frames that ran a transparent pass hook
        uint64_t frameIndex = 0;
    };

    class RenderFeature
    {
        public:
            virtual ~RenderFeature() = default;

            virtual const char* GetName() const = 0;

            virtual void Activate(Renderer& renderer) { (void)renderer; }
            virtual void Deactivate(Renderer& renderer) { (void)renderer; }

            virtual void BeforeFrame(Renderer& renderer, const RenderSnapshot& snapshot) { (void)renderer; (void)snapshot; }

            // Runs on the linear HDR scene before the tonemap. Draw into ctx.output with Renderer::DrawFullscreen, reading ctx.inputColor.
            virtual bool NeedsVelocity() const { return false; }

            virtual bool HasPostProcess() const { return false; }
            virtual int PostProcessOrder() const { return 0; }
            virtual void PostProcess(Renderer& renderer, const PostProcessContext& ctx) { (void)renderer; (void)ctx; }

            virtual void OnPassesCleared(Renderer& renderer) { (void)renderer; }

            // Asks for ctx.sceneDepth in TransparentPass, which keeps the depth pre-pass of the scene running even with SSAO, SSR and fog off.
            virtual bool NeedsSceneDepth() const { return false; }

            // Called every frame, on the graphics thread, right before the transparent pass : the place to dispatch compute work that needs the scene's depth, to update uniforms,
            // and to add or remove draw commands of kTransparentPassName. The pass is skipped when its list is empty. Call order follows the order the features were added.
            virtual bool HasTransparentPass() const { return false; }
            virtual void TransparentPass(Renderer& renderer, const TransparentContext& ctx) { (void)renderer; (void)ctx; }
    };

    inline std::vector<std::shared_ptr<RenderFeature>> CollectPostProcessEffects(const std::vector<std::shared_ptr<RenderFeature>>& features)
    {
        std::vector<std::shared_ptr<RenderFeature>> effects;
        for (const std::shared_ptr<RenderFeature>& feature : features)
            if (feature && feature->HasPostProcess())
                effects.push_back(feature);
        std::stable_sort(effects.begin(), effects.end(), [](const auto& a, const auto& b) { return a->PostProcessOrder() < b->PostProcessOrder(); });
        return effects;
    }

    struct RenderPipelineExtension;
}
