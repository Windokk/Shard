// ReSTIR GI, first half : what the path found where its diffuse ray landed, combined with what the same surface kept the frame before
// (RTXDI_GITemporalResampling).

#include "restir_common.slang"
#include "restir_gi_bridge.slang"
#include "Rtxdi/GI/TemporalResampling.hlsli"

[[vk::binding(43, 1)]] StructuredBuffer<SecondarySample> uSecondary;
[[vk::binding(69, 0)]] Sampler2D uVelocity;     // uv(current) - uv(previous)

[numthreads(8, 8, 1)]
[shader("compute")]
void computeMain(uint3 id : SV_DispatchThreadID)
{
    if (int(id.x) >= uSize.x || int(id.y) >= uSize.y)
        return;
    int2 pixel = int2(id.xy);
    RTXDI_ReservoirBufferParameters reservoirs = ReservoirLayout(uReservoirRowPitch, uReservoirArrayPitch);

    RTXDI_GIReservoir result = RTXDI_EmptyGIReservoir();
    RAB_Surface surface = RAB_GetGBufferSurface(pixel, false);
    if (RAB_IsSurfaceValid(surface))
    {
        // A ray that found nothing, or a specular one, is a candidate that brought nothing : it still counts
        SecondarySample found = uSecondary[id.y * uint(uSize.x) + id.x];
        RTXDI_GIReservoir initial = RTXDI_MakeGIReservoir(found.position, UnpackNormal(found.normal), found.radiance, found.pdf);

        RTXDI_GITemporalResamplingParameters temporal = (RTXDI_GITemporalResamplingParameters)0;
        temporal.depthThreshold = 0.1;
        temporal.normalThreshold = 0.6;
        temporal.maxHistoryLength = max(uHistoryLength * 2 / 5, 1);
        temporal.enableFallbackSampling = 1;
        temporal.biasCorrectionMode = (RTXDI_GIBiasCorrectionMode)(uRayTracedBias != 0 ? RTXDI_BIAS_CORRECTION_RAY_TRACED : RTXDI_BIAS_CORRECTION_BASIC);
        temporal.maxReservoirAge = 30;
        temporal.enablePermutationSampling = 1;
        temporal.uniformRandomNumber = uint(uPermutationRandom);

        RTXDI_RandomSamplerState rng = RTXDI_InitRandomSampler(id.xy, uint(uFrame), 3);
        float3 motion = ScreenMotion(surface, uVelocity.Load(int3(pixel, 0)).xy);
        result = RTXDI_GITemporalResampling(id.xy, surface, motion, uint(uBufferTemporalInput), initial, rng, RuntimeParameters(), reservoirs, temporal);
    }
    RTXDI_StoreGIReservoir(result, reservoirs, id.xy, uint(uBufferTemporalOutput));
}
