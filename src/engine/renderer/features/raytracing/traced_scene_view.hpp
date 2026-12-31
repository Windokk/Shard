#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "traced_scene.hpp"

#include "engine/renderer/frontend/render_feature.hpp"

namespace Shard::Engine::Rendering {
    class ComputePipeline;
    class ComputeShader;
    class Material;
    class Shader;
    class StorageBuffer;
    class Texture2D;
}

namespace Shard::Engine::Rendering::Raytracing {

    // The debug view of the traced scene (console command rt.scene) : primary rays in place of the picture, counted pixel by pixel against the G-buffer of the
    // deferred pipeline. Vulkan with ray queries.
    class TracedSceneView final : public RenderFeature
    {
        public:

            // The twin of uMode in compute/traced/scene_view.comp
            enum class Mode { Albedo = 0, Normal, Instance, Difference };

            // TracedSceneView's counters, the twin of COUNT_* in the shader
            enum Counter : uint32_t { Both = 0, GBufferOnly, TracedOnly, Neither, Depth, Normal, ShadingNormal, Albedo, AlbedoSum, CounterCount };

            const char* GetName() const override { return "Traced scene view"; }

            void Activate(Renderer& renderer) override;
            void Deactivate(Renderer& renderer) override;
            void BeforeFrame(Renderer& renderer, const RenderSnapshot& snapshot) override;
            bool HasPostProcess() const override { return true; }
            int PostProcessOrder() const override { return 1000; }     // over what the others made
            void PostProcess(Renderer& renderer, const PostProcessContext& ctx) override;

            void SetMode(Mode mode) { m_Mode = mode; }

            // What the last frame read back found, in words. On the graphics thread.
            std::string Report() const;

        private:

            bool Trace(Renderer& renderer, uint32_t width, uint32_t height);

            Mode m_Mode = Mode::Albedo;
            std::unique_ptr<TracedScene> m_Scene;
            bool m_Traceable = false;

            std::array<std::shared_ptr<ComputeShader>, 2> m_Shaders;    // the second reads a multisampled G-buffer
            std::array<std::shared_ptr<ComputePipeline>, 2> m_Pipelines;
            std::shared_ptr<Shader> m_CopyShader;
            std::shared_ptr<Material> m_Copy;
            std::shared_ptr<Texture2D> m_Image;
            std::shared_ptr<StorageBuffer> m_Counters;

            uint32_t m_Ticket = 0;
            std::array<uint32_t, CounterCount> m_Latest{};
            bool m_Read = false;
            uint32_t m_Samples = 1;     // of the G-buffer last compared with
            std::string m_Problem;      // why the last frame traced nothing
    };

}
