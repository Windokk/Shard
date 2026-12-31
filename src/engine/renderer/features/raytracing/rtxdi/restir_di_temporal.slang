// ReSTIR DI, first half : each pixel draws candidates among the lights and the emissive triangles, keeps one, and combines it with what the same surface
// kept the frame before (RTXDI_DITemporalResampling).

#include "restir_common.slang"
#include "restir_di_bridge.slang"
#include "Rtxdi/DI/TemporalResampling.hlsli"

[[vk::binding(69, 0)]] Sampler2D uVelocity;     // uv(current) - uv(previous)


// One candidate streamed : its source density is that of the light, the point on it being uniform in its square
void Stream(inout RTXDI_DIReservoir reservoir, RAB_Surface surface, uint index, float probability, inout RTXDI_RandomSamplerState rng)
{
    float2 uv = float2(RTXDI_GetNextRandom(rng), RTXDI_GetNextRandom(rng));
    RAB_LightSample candidate = RAB_SamplePolymorphicLight(RAB_LoadLightInfo(index, false), surface, uv);
    float target = RAB_GetLightSampleTargetPdfForSurface(candidate, surface);
    RTXDI_StreamSample(reservoir, index, uv, RTXDI_GetNextRandom(rng), target, probability > 0.0 ? 1.0 / probability : 0.0);
}

// The analytic lights, picked uniformly, and the emissive triangles, picked by their power : two sets apart, resampled each then together
RTXDI_DIReservoir SampleLights(RAB_Surface surface, inout RTXDI_RandomSamplerState rng)
{
    RTXDI_DIReservoir state = RTXDI_EmptyDIReservoir();

    int candidates = max(uCandidates, 1);
    int analytic = uLocalLights + uDirectionalLights;
    if (analytic > 0)
    {
        RTXDI_DIReservoir reservoir = RTXDI_EmptyDIReservoir();
        for (int i = 0; i < candidates; i++)
        {
            int picked = min(int((float(i) + RTXDI_GetNextRandom(rng)) / float(candidates) * float(analytic)), analytic - 1);
            uint index = uint(picked < uLocalLights ? picked : picked + uEmitterCount);
            Stream(reservoir, surface, index, 1.0 / float(analytic), rng);
        }
        RTXDI_FinalizeResampling(reservoir, 1.0, float(candidates));
        reservoir.M = 1;
        RTXDI_CombineDIReservoirs(state, reservoir, RTXDI_GetNextRandom(rng), reservoir.targetPdf);
    }

    if (uEmitterCount > 0 && uEmitterPower > 0.0)
    {
        RTXDI_DIReservoir reservoir = RTXDI_EmptyDIReservoir();
        for (int i = 0; i < candidates; i++)
        {
            float pick = (float(i) + RTXDI_GetNextRandom(rng)) / float(candidates);
            int low = 0, high = uEmitterCount - 1;
            while (low < high)
            {
                int middle = (low + high) >> 1;
                if (uEmitters[middle].v0.w >= pick)
                    high = middle;
                else
                    low = middle + 1;
            }
            float probability = uEmitters[low].v0.w - (low > 0 ? uEmitters[low - 1].v0.w : 0.0);
            Stream(reservoir, surface, uint(uLocalLights + low), probability, rng);
        }
        RTXDI_FinalizeResampling(reservoir, 1.0, float(candidates));
        reservoir.M = 1;
        RTXDI_CombineDIReservoirs(state, reservoir, RTXDI_GetNextRandom(rng), reservoir.targetPdf);
    }

    RTXDI_FinalizeResampling(state, 1.0, 1.0);
    state.M = 1;
    return state;
}

[numthreads(8, 8, 1)]
[shader("compute")]
void computeMain(uint3 id : SV_DispatchThreadID)
{
    if (int(id.x) >= uSize.x || int(id.y) >= uSize.y)
        return;
    int2 pixel = int2(id.xy);

    RTXDI_ReservoirBufferParameters reservoirs = ReservoirLayout(uReservoirRowPitch, uReservoirArrayPitch);

    RTXDI_DIReservoir result = RTXDI_EmptyDIReservoir();
    RAB_Surface surface = RAB_GetGBufferSurface(pixel, false);
    if (RAB_IsSurfaceValid(surface))
    {
        RTXDI_RandomSamplerState rng = RTXDI_InitRandomSampler(id.xy, uint(uFrame), 1);
        RTXDI_DIReservoir initial = SampleLights(surface, rng);

        // A candidate in shadow is not worth passing on
        if (RTXDI_IsValidDIReservoir(initial))
        {
            RAB_LightSample chosen = RAB_SamplePolymorphicLight(RAB_LoadLightInfo(RTXDI_GetDIReservoirLightIndex(initial), false), surface, RTXDI_GetDIReservoirSampleUV(initial));
            if (!RAB_GetConservativeVisibility(surface, chosen))
                RTXDI_StoreVisibilityInDIReservoir(initial, float3(0.0), true);
        }

        result = initial;
        if (uHistory != 0)
        {
            RTXDI_DITemporalResamplingParameters temporal = (RTXDI_DITemporalResamplingParameters)0;
            temporal.maxHistoryLength = max(uHistoryLength, 1);
            temporal.biasCorrectionMode = uRayTracedBias != 0 ? RTXDI_BIAS_CORRECTION_RAY_TRACED : RTXDI_BIAS_CORRECTION_BASIC;
            temporal.depthThreshold = 0.1;
            temporal.normalThreshold = 0.5;
            temporal.enablePermutationSampling = 1;
            temporal.uniformRandomNumber = uint(uPermutationRandom);
            temporal.enableFallbackSampling = 1;

            float3 motion = ScreenMotion(surface, uVelocity.Load(int3(pixel, 0)).xy);

            int2 previousPixel;
            RAB_LightSample selected = RAB_EmptyLightSample();
            result = RTXDI_DITemporalResampling(id.xy, surface, initial, rng, RuntimeParameters(), reservoirs, motion, uint(uBufferTemporalInput), temporal, previousPixel, selected);
        }
    }
    RTXDI_StoreDIReservoir(result, reservoirs, id.xy, uint(uBufferTemporalOutput));
}
