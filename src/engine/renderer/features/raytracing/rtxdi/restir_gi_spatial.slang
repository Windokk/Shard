// ReSTIR GI, second half : each pixel combines what its neighbours kept (RTXDI_GISpatialResampling), is lit by the sample left, and is finished : the path
// tracer left its picture without this light.

#include "restir_common.slang"
#include "restir_gi_bridge.slang"
#include "Rtxdi/GI/SpatialResampling.hlsli"

[[vk::binding(0, 2)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> uOutput;          // .a : how far the specular ray went
[[vk::binding(1, 2)]] [[vk::image_format("rgba32f")]] RWTexture2D<float4> uAccumulation;

#include "../pt/pt_accumulate.slang"

[numthreads(8, 8, 1)]
[shader("compute")]
void computeMain(uint3 id : SV_DispatchThreadID)
{
    if (int(id.x) >= uSize.x || int(id.y) >= uSize.y)
        return;
    int2 pixel = int2(id.xy);
    RTXDI_ReservoirBufferParameters reservoirs = ReservoirLayout(uReservoirRowPitch, uReservoirArrayPitch);

    float4 traced = uOutput[id.xy];
    float3 radiance = traced.rgb;
    RTXDI_GIReservoir result = RTXDI_EmptyGIReservoir();
    RAB_Surface surface = RAB_GetGBufferSurface(pixel, false);
    if (RAB_IsSurfaceValid(surface))
    {
        RTXDI_GISpatialResamplingParameters spatial = (RTXDI_GISpatialResamplingParameters)0;
        spatial.depthThreshold = 0.1;
        spatial.normalThreshold = 0.6;
        spatial.numSamples = uSpatialSamples;
        spatial.samplingRadius = uSpatialRadius;
        spatial.biasCorrectionMode = (RTXDI_GIBiasCorrectionMode)(uRayTracedBias != 0 ? RTXDI_BIAS_CORRECTION_RAY_TRACED : RTXDI_BIAS_CORRECTION_BASIC);

        RTXDI_RandomSamplerState rng = RTXDI_InitRandomSampler(id.xy, uint(uFrame), 4);
        RTXDI_GIReservoir center = RTXDI_LoadGIReservoir(reservoirs, id.xy, uint(uBufferTemporalOutput));
        result = RTXDI_GISpatialResampling(id.xy, surface, uint(uBufferTemporalOutput), center, rng, RuntimeParameters(), reservoirs, spatial);

        if (RTXDI_IsValidGIReservoir(result) && result.weightSum > 0.0 && RAB_GetConservativeVisibility(surface, result.position))
            // Scaled here : the reservoirs keep the light as it is, and a change of the intensity shows at once
            radiance += Reflected(surface, result.position, result.radiance) * result.weightSum * uIndirectIntensity;
    }
    RTXDI_StoreGIReservoir(result, reservoirs, id.xy, uint(uBufferSpatialOutput));

    Accumulate(id.xy, radiance, traced.a);
}
