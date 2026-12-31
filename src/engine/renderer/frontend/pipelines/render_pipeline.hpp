#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/renderer/rhi/render_snapshot.hpp"
#include "engine/renderer/rhi/render_pass.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"

namespace Shard::Engine::Rendering {

    class Renderer;

    // What a pipeline that rebuilds the picture from jittered frames is handed, once the scene is drawn
    struct UpscaleContext
    {
        uint32_t color = 0;                 // linear HDR, scene size
        uint32_t velocity = 0;              // scene size, uv(current) - uv(previous), without the jitter
        glm::ivec2 sceneSize = glm::ivec2(0);
        glm::ivec2 displaySize = glm::ivec2(0);
        glm::vec2 jitter = glm::vec2(0.0f); // of the frame : how far the picture moved, in scene pixels (rows as they are stored)
        bool historyValid = false;          // false on the first frame and after a camera or size change
    };

    class RenderPipeline
    {
        public:

            virtual ~RenderPipeline() = default;

            virtual const char* GetType() const = 0;

            virtual void Activate(Renderer& renderer) = 0;

            virtual void Deactivate(Renderer& renderer) = 0;

            virtual void BeforeFrame(Renderer& renderer, const RenderSnapshot& snapshot) { (void)renderer; (void)snapshot; }

            virtual void OnPassesCleared(Renderer& renderer) { (void)renderer; }

            virtual std::string Route(const std::string& requested, const DrawCommand& command) const
            {
                (void)command;
                return requested;
            }

            virtual void RouteRemoval(const std::string& requested, std::vector<std::string>& passes) const { passes.push_back(requested); }

            virtual void AdjustDependencies(std::unordered_map<std::string, std::vector<std::string>>& dependencies) const { (void)dependencies; }

            virtual bool SupportsView(const DebugViewState& view) const { (void)view; return true; }

            // The pipeline to use instead when this GPU or backend cannot run this one, or nullptr
            virtual const char* Fallback(const Renderer& renderer) const { (void)renderer; return nullptr; }

            // True : the pipeline computes the lighting itself (path tracing), so nothing needs the probes traced
            virtual bool ReplacesLighting() const { return false; }

            // True : the pipeline has no use for this pass of the renderer's (shadow maps, screen space effects) this frame, which is not run
            virtual bool Skips(const std::string& pass) const { (void)pass; return false; }

            // The fraction of the display's size, on each axis, the scene is drawn at. Under 1 it is brought to the display's size before the post effects.
            virtual float RenderScale() const { return 1.0f; }

            // Above 0, the pipeline rebuilds the picture itself (Upscale) from a camera jittered over that many positions within a pixel, and TAA stays out
            virtual uint32_t JitterPhases() const { return 0; }

            // The rebuilt picture, linear HDR at the display's size. 0 : none this frame, the renderer enlarges the scene by itself.
            virtual uint32_t Upscale(Renderer& renderer, const UpscaleContext& context) { (void)renderer; (void)context; return 0; }

            // In words, for the console ; empty : nothing to say
            virtual std::string Report() const { return {}; }

            // True : the velocity map is wanted even without jitter or a feature asking for it
            virtual bool NeedsVelocity() const { return false; }
    };

    struct RenderPipelineInfo
    {
        std::string name;
        std::string type;
        std::string description;
        std::string path;
        nlohmann::json settings;
    };

    class RenderPipelineRegistry
    {
        public:

            using Factory = std::function<std::unique_ptr<RenderPipeline>(const nlohmann::json& settings)>;

            static RenderPipelineRegistry& Get();

            void RegisterType(const std::string& type, const std::string& description, Factory factory);

            bool UnregisterType(const std::string& type);

            void ScanDirectory(const std::string& directory);

            std::vector<RenderPipelineInfo> List() const;

            std::unique_ptr<RenderPipeline> Create(const std::string& name) const;

            bool Has(const std::string& name) const;

        private:

            struct TypeEntry
            {
                std::string description;
                Factory factory;
            };

            mutable std::mutex m_Mutex;
            std::unordered_map<std::string, TypeEntry> m_Types;
            std::vector<RenderPipelineInfo> m_Assets;
    };

    struct RenderPipelineExtension
    {
        std::string type;
        std::string description;
        RenderPipelineRegistry::Factory factory;
    };

    void RegisterBuiltinRenderPipelines();

}
