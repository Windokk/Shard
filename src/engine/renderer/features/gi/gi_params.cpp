#include "gi_provider.hpp"

#include <algorithm>
#include <string>

#include "engine/core/config/cvar.hpp"

#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"

namespace Shard::Engine::Rendering {

    namespace
    {
        Core::CVar<float> cvSsgiFeedback("render.ssgi.feedback", 1.0f,
            "SSGI : share of the indirect diffuse of a surface that the rays hitting it read back (1 : the whole lit colour, 0 : only the direct light and the emission, one bounce)");
    }

    void ApplyGIParams(Shader& shader, const GIParams& params)
    {
        shader.SetBool("ddgi_enabled", params.probes);
        shader.SetBool("gi_disableLightmap", params.disableLightmap);

        shader.SetBool("ssgi_enabled", params.ssgi);
        if (params.ssgi)
        {
            shader.SetUVec2("ssgiHandle", static_cast<uint32_t>(params.ssgiHandle & 0xFFFFFFFFu), static_cast<uint32_t>(params.ssgiHandle >> 32));
            shader.SetUVec2("ssgiSkyHandle", static_cast<uint32_t>(params.ssgiSkyHandle & 0xFFFFFFFFu), static_cast<uint32_t>(params.ssgiSkyHandle >> 32));
            shader.SetFloat("ssgiIntensity", params.ssgiIntensity);
            shader.SetFloat("ssgiFeedback", std::clamp(cvSsgiFeedback.Get(), 0.0f, 1.0f));
            shader.SetBool("ssgi_worldFallback", params.ssgiWorldFallback);
        }

        if (!params.probes)
            return;

        // Atlases are bindless handles (low and high 32 bits), lit.frag has no sampler unit for them.
        auto setHandle = [&](const std::string& name, uint64_t handle)
        {
            shader.SetUVec2(name, static_cast<uint32_t>(handle & 0xFFFFFFFFu), static_cast<uint32_t>(handle >> 32));
        };

        for (int slot = 0; slot < kGIMaxVolumes; slot++)
        {
            const GIVolumeParams& volume = params.volumes[size_t(slot)];
            if (!volume.full && !volume.padding)
                continue;

            const std::string idx = "[" + std::to_string(slot) + "]";

            setHandle("ddgi_irradianceAtlasHandle" + idx, volume.irradianceHandle);
            setHandle("ddgi_distanceAtlasHandle" + idx, volume.distanceHandle);

            if (volume.probeState)
                volume.probeState->Bind(14 + slot);

            if (volume.full)
            {
                shader.SetVec3("ddgi_gridOrigin" + idx, volume.origin);
                shader.SetVec3("ddgi_gridSpacing" + idx, volume.spacing);
                shader.SetVec3("ddgi_probeCounts" + idx, volume.probeCounts);
                shader.SetInt("ddgi_tileSize" + idx, volume.tileSize);
                shader.SetInt("ddgi_atlasProbesPerRow" + idx, volume.atlasProbesPerRow);
                shader.SetInt("ddgi_atlasSize" + idx, volume.atlasSize);
            }
        }

        shader.SetInt("ddgi_volumeCount", params.volumeCount);
    }

}
