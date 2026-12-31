// ReSTIR DI, second half : each pixel combines what its neighbours kept (RTXDI_DISpatialResampling), then is lit by the sample left. The light goes to
// an image the path tracer adds to its first surface.

#include "restir_common.slang"
#include "restir_di_bridge.slang"
#include "Rtxdi/DI/SpatialResampling.hlsli"

[[vk::binding(6, 2)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> uDirect;

static const int TERM_DIRECT = 0;           // the analytic lights
static const int TERM_DIFFUSE = 1;          // the emissive triangles

[numthreads(8, 8, 1)]
[shader("compute")]
void computeMain(uint3 id : SV_DispatchThreadID)
{
    if (int(id.x) >= uSize.x || int(id.y) >= uSize.y)
        return;
    int2 pixel = int2(id.xy);

    RTXDI_ReservoirBufferParameters reservoirs = ReservoirLayout(uReservoirRowPitch, uReservoirArrayPitch);

    float3 radiance = float3(0.0);
    RTXDI_DIReservoir result = RTXDI_EmptyDIReservoir();
    RAB_Surface surface = RAB_GetGBufferSurface(pixel, false);
    if (RAB_IsSurfaceValid(surface))
    {
        RTXDI_RandomSamplerState rng = RTXDI_InitRandomSampler(id.xy, uint(uFrame), 2);

        RTXDI_DISpatialResamplingParameters spatial = (RTXDI_DISpatialResamplingParameters)0;
        spatial.numSamples = uSpatialSamples;
        spatial.numDisocclusionBoostSamples = uSpatialSamples > 0 ? 8 : 0;
        spatial.targetHistoryLength = 10;
        spatial.samplingRadius = uSpatialRadius;
        spatial.biasCorrectionMode = uRayTracedBias != 0 ? RTXDI_BIAS_CORRECTION_RAY_TRACED : RTXDI_BIAS_CORRECTION_BASIC;
        spatial.depthThreshold = 0.1;
        spatial.normalThreshold = 0.5;
        spatial.enableMaterialSimilarityTest = 1;
        spatial.neighborOffsetSamplingMode = RTXDI_DI_NEIGHBOR_OFFSET_SAMPLING_MODE_STRATIFIED_LOW_DISCREPANCY;

        RTXDI_DIReservoir center = RTXDI_LoadDIReservoir(reservoirs, id.xy, uint(uBufferTemporalOutput));
        RAB_LightSample selected = RAB_EmptyLightSample();
        result = RTXDI_DISpatialResampling(id.xy, surface, center, rng, RuntimeParameters(), reservoirs, uint(uBufferTemporalOutput), spatial, selected);

        if (RTXDI_IsValidDIReservoir(result))
        {
            uint index = RTXDI_GetDIReservoirLightIndex(result);
            RAB_LightSample chosen = RAB_SamplePolymorphicLight(RAB_LoadLightInfo(index, false), surface, RTXDI_GetDIReservoirSampleUV(result));
            if (RAB_GetConservativeVisibility(surface, chosen))
            {
                int term = chosen.emitter != 0 ? TERM_DIFFUSE : TERM_DIRECT;
                if ((uTerms & (1 << term)) != 0)
                    radiance = Contribution(surface, chosen) * RTXDI_GetDIReservoirInvPdf(result);
            }
            else
                RTXDI_StoreVisibilityInDIReservoir(result, float3(0.0), true);
        }
    }
    RTXDI_StoreDIReservoir(result, reservoirs, id.xy, uint(uBufferSpatialOutput));

    if (any(isnan(radiance)) || any(isinf(radiance)))
        radiance = float3(0.0);
    uDirect[id.xy] = float4(radiance, 1.0);
}
