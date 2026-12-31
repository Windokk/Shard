#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "reservoirs.hpp"
#include "traced_scene.hpp"

#include "engine/core/math/large_world.hpp"
#include "engine/renderer/rhi/render_snapshot.hpp"
#include "engine/renderer/rhi/renderer_api.hpp"

namespace Shard::Engine::Rendering {
    class ComputePipeline;
    class ComputeShader;
    class Cubemap;
    class Framebuffer;
    class Renderer;
    class StorageBuffer;
    class Texture2D;
    struct UpscaleContext;
}

namespace Shard::Engine::Rendering::Raytracing {

    // The real time path tracer of the path-traced render pipeline (docs/design/path-tracing.md, step 2) : the traced scene, the lights and the sky it samples,
    // and the dispatch that lights the surfaces of the G-buffer. While the camera and the scene are still, the frames are averaged (cvar pt.accumulate).
    class PathTracer
    {
        public:

            PathTracer();
            ~PathTracer();

            // False : the GPU or the backend has no ray queries
            bool IsSupported() const;

            // Of the display's size, on each axis : what the pipeline draws and traces at (RenderPipeline::RenderScale)
            float RenderScale() const;

            // The jitter positions the rebuilding of the picture wants (RenderPipeline::JitterPhases) ; 0 : it is not rebuilt
            uint32_t JitterPhases() const;

            // Whether the GPU and the build have DLSS Ray Reconstruction : cvar pt.dlss then says how the picture is rebuilt
            void SetReconstructionAvailable(bool available);

            // After the forward pass : denoises and enlarges the scene. The texture of the display's size, 0 when pt.dlss is off.
            uint32_t Reconstruct(Renderer& renderer, const std::shared_ptr<Framebuffer>& gbuffer, const UpscaleContext& context);

            // On the graphics thread, once a frame, before the passes
            void Prepare(Renderer& renderer, const RenderSnapshot& snapshot);

            // Once the G-buffer is drawn (single sampled). velocity : the texture of the velocity pass, 0 without one.
            void Trace(Renderer& renderer, const std::shared_ptr<Framebuffer>& gbuffer, uint32_t velocity, bool velocityHistoryValid);

            // The velocity map is wanted : to reuse reservoirs over time
            bool NeedsVelocity() const;

            // The texture of the last Trace : the light of every pixel, linear ; a : how far the specular ray of its surface went. 0 : none yet.
            uint32_t GetResult() const;

            // What the last Trace wrote of each pixel's first surface, for a denoiser (null when it was not asked to)
            struct Guides
            {
                std::shared_ptr<Texture2D> diffuseAlbedo, specularAlbedo, normalRoughness, specularDistance;
            };

            // What a pixel with no surface holds when there is no sky box
            static glm::vec3 SkyColorWithoutSkybox();

            // In words. On the graphics thread.
            std::string Report() const;

        private:

            // How pt.dlss asks for the picture to be rebuilt ; nothing : it is not
            std::optional<ReconstructionQuality> Reconstruction() const;

            void PrepareLights(Renderer& renderer);
            void PrepareSky(Renderer& renderer, const RenderSnapshot& snapshot);

            static constexpr int kSkyWidth = 256, kSkyHeight = 128;     // SKY_WIDTH and SKY_HEIGHT in shaders/compute/pt

            // The trace runs between the G-buffer and the forward pass, which reads buffers and textures bound once a frame (lights, clusters, probes). These are
            // binding points and texture units nothing of the frame's uses : the shaders in compute/pt declare the same.
            static constexpr uint32_t kSceneBinding = 0;        // acceleration structures have binding points of their own
            static constexpr uint32_t kGeometryBinding = 34, kMaterialBinding = 35, kLightBinding = 36, kEmitterBinding = 37;
            static constexpr uint32_t kSkyRowBinding = 38, kSkyTexelBinding = 39;
            static constexpr uint32_t kDepthUnit = 60, kNormalUnit = 61, kAlbedoUnit = 62, kSurfaceColorUnit = 63, kSurfaceNormalUnit = 64;
            static constexpr uint32_t kSkyUnit = 65, kMaterialUnit = 66, kBakedUnit = 67, kExtraUnit = 68;

            std::unique_ptr<TracedScene> m_Scene;
            Reservoirs m_Reservoirs;
            std::shared_ptr<Texture2D> m_NoDirect;      // bound while there are no reservoirs : the shader declares them all the same
            std::shared_ptr<StorageBuffer> m_NoSecondary;
            bool m_Traceable = false;

            std::shared_ptr<ComputeShader> m_TraceShader, m_SkyShader;
            std::shared_ptr<ComputePipeline> m_TracePipeline, m_SkyPipeline;

            std::shared_ptr<StorageBuffer> m_LightBuffer, m_SkyRows, m_SkyTexels;
            std::vector<uint8_t> m_UploadedLights;
            uint32_t m_LightCount = 0;
            uint32_t m_DirectionalCount = 0;            // the last ones of the buffer

            std::shared_ptr<Cubemap> m_Sky;             // null : no sky box
            const Cubemap* m_MappedSky = nullptr;       // the one the importance map was built from
            uint32_t m_MappedHandle = 0;

            std::shared_ptr<Texture2D> m_Output, m_Accumulation;
            Guides m_Guides;                            // 1 x 1 while nothing takes them : the shader declares them all the same

            bool m_CanReconstruct = false;
            std::shared_ptr<Texture2D> m_Reconstructed; // at the display's size
            uint32_t m_ReconstructedFrame = 0;          // m_Frame at the last reconstruction : a gap drops the history
            Core::WorldPosition m_WorldOrigin;          // what the reconstruction's world space is counted from
            uint32_t m_Samples = 0;                     // in the average
            uint32_t m_Frame = 0;
            uint64_t m_State = 0;                       // of everything the average depends on
            std::string m_Problem = "no frame yet";
    };

}
