#pragma once

#include <cstdint>
#include <memory>

#include <glm/glm.hpp>

#include "engine/renderer/rhi/render_snapshot.hpp"

// The live update of one probe volume by the NVIDIA RTXGI-DDGI SDK (submodules/RTXGI-DDGI), for the "rtxgi" GI model. Built with SHARD_RTXGI only.
namespace Shard::Engine::Rendering {

    class ComputePipeline;
    class ComputeShader;
    class Cubemap;
    class IRenderContext;
    class StorageBuffer;
    class Texture2D;
    class Texture2DArray;

    constexpr uint32_t kRTXGIProbeTexels = 14;      // interior texels of a probe, irradiance and distance alike : the .slang wrappers and rtxgi_resolve.comp have the same
    constexpr int kRTXGIFixedRays = 32;             // RTXGI_DDGI_NUM_FIXED_RAYS : unrotated rays that relocation and classification read, on top of the volume's ray count

    // The compute programs, shared by every volume
    class RTXGIPrograms
    {
        public:

            // False when one of them does not compile (no slangc, a backend without SPIR-V) : said once in the log, and it stays false.
            bool Load(IRenderContext& renderer);

            struct Program
            {
                std::shared_ptr<ComputeShader> shader;
                std::shared_ptr<ComputePipeline> pipeline;
            };

            Program trace, blendIrradiance, blendDistance, relocate, classify, resolve;

        private:

            bool m_Loaded = false;
            bool m_Failed = false;
    };

    // What the probe rays are shaded with : the engine's BVH, lights and sky. The buffers are ProbeManager's.
    struct RTXGIWorld
    {
        std::shared_ptr<StorageBuffer> bvh, positions, attribs, materials, lights;
        int lightCount = 0;
        std::shared_ptr<Cubemap> sky;
        float skyIntensity = 1.0f;
    };

    // Rays are traced by the engine (probe_trace.comp, compute BVH : no hardware ray tracing), blended, relocated and classified by the SDK's shaders, then copied into the atlases and the
    // state buffer that lit.frag already reads for DDGI (rtxgi_resolve.comp).
    class RTXGIVolume
    {
        public:

            RTXGIVolume();
            ~RTXGIVolume();

            // Allocates the volume. False when the backend cannot bind its textures.
            bool Build(const ProbeVolumeProxy& volume);
            // False when the grid, the ray count or relocation changed : Build again
            bool Matches(const ProbeVolumeProxy& volume) const;

            void Update(IRenderContext& renderer, const RTXGIPrograms& programs, const ProbeVolumeProxy& volume, const RTXGIWorld& world, float hysteresis);

            bool IsReady() const { return m_Updates > 0; }

            const std::shared_ptr<Texture2D>& GetIrradianceAtlas() const { return m_IrradianceAtlas; }
            const std::shared_ptr<Texture2D>& GetDistanceAtlas() const { return m_DistanceAtlas; }
            const std::shared_ptr<StorageBuffer>& GetProbeStateBuffer() const { return m_ProbeState; }
            uint32_t GetAtlasProbesPerRow() const { return m_AtlasProbesPerRow; }
            uint32_t GetAtlasSize() const { return m_AtlasSize; }

        private:

            struct Descriptor;                      // the SDK's DDGIVolumeBase
            std::unique_ptr<Descriptor> m_Descriptor;

            glm::ivec3 m_Counts = glm::ivec3(0);
            glm::vec3 m_Origin = glm::vec3(0.0f);
            glm::vec3 m_Spacing = glm::vec3(1.0f);
            int m_RaysPerProbe = 0;                 // fixed rays included
            bool m_Relocation = false;
            uint32_t m_Frame = 0;
            uint32_t m_Updates = 0;

            std::shared_ptr<StorageBuffer> m_Constants;         // one DDGIVolumeDescGPUPacked
            std::shared_ptr<StorageBuffer> m_ProbePositions;
            std::shared_ptr<StorageBuffer> m_ProbeState;

            // The SDK's textures : one layer per probe plane along y
            std::shared_ptr<Texture2DArray> m_RayData, m_Irradiance, m_Distance, m_ProbeData, m_Variability;

            std::shared_ptr<Texture2D> m_IrradianceAtlas, m_DistanceAtlas;
            uint32_t m_AtlasProbesPerRow = 0;
            uint32_t m_AtlasSize = 0;
    };

}
