#include "gi_provider.hpp"

#include <algorithm>
#include <string>

#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/shader/shader.hpp"

namespace Shard::Engine::Rendering {

    void ApplyGIParams(Shader& shader, const GIParams& params)
    {
        shader.SetBool("ddgi_enabled", params.probes);
        shader.SetBool("gi_disableLightmap", params.disableLightmap);

        shader.SetBool("rc_enabled", params.rc);
        if (params.rc)
        {
            shader.SetUVec2("rc_shHandle", static_cast<uint32_t>(params.rcSHHandle & 0xFFFFFFFFu), static_cast<uint32_t>(params.rcSHHandle >> 32));
            shader.SetUVec2("rc_distHandle", static_cast<uint32_t>(params.rcDistHandle & 0xFFFFFFFFu), static_cast<uint32_t>(params.rcDistHandle >> 32));
            shader.SetInt("rc_grid", params.rcGrid);
            shader.SetInt("rc_tile", params.rcTile);
            shader.SetFloat("rc_spacing", params.rcSpacing);
            shader.SetVec3("rc_base", glm::vec3(params.rcBase));
            shader.SetFloat("rc_intensity", params.rcIntensity);
            shader.SetInt("rc_debug", params.rcDebug);
            shader.SetInt("rc_farGrid", params.rcFarGrid);
            shader.SetFloat("rc_farSpacing", params.rcFarSpacing);
            shader.SetVec3("rc_farBase", glm::vec3(params.rcFarBase));
        }

        shader.SetBool("rt_enabled", params.rt);
        if (params.rt)
        {
            shader.SetUVec2("rt_handle", static_cast<uint32_t>(params.rtHandle & 0xFFFFFFFFu), static_cast<uint32_t>(params.rtHandle >> 32));
            shader.SetFloat("rt_intensity", params.rtIntensity);
            shader.SetInt("rt_debug", params.rtDebug);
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
