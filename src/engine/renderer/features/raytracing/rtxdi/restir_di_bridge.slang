// What RTXDI's ReSTIR DI asks the application for (the RAB_ functions of its integration guide), on the path tracer's scene. Needs restir_common.slang.
// The lights, by index : the analytic ones with a position, the emissive triangles, then the directional ones.

#include "restir_surface_bridge.slang"
#include "Rtxdi/DI/ReSTIRDIParameters.h"

[[vk::binding(41, 1)]] RWStructuredBuffer<RTXDI_PackedDIReservoir> uReservoirs;

#define RTXDI_LIGHT_RESERVOIR_BUFFER uReservoirs

// --- lights ---

struct RAB_LightInfo
{
    uint index;
};

struct RAB_LightSample
{
    float3 toLight;
    float distance;
    float3 incoming;            // what arrives, over the density of the point on the light in its square of random numbers
    int emitter;                // an emissive triangle : lights the diffuse lobe alone
    int castsShadow;
    int valid;
};

RAB_LightInfo RAB_EmptyLightInfo() { RAB_LightInfo info; info.index = 0; return info; }
RAB_LightSample RAB_EmptyLightSample() { return (RAB_LightSample)0; }

// The lists are those of this frame for both : a frame whose lights are not laid out as the last one's drops its history (uHistory)
RAB_LightInfo RAB_LoadLightInfo(uint index, bool previousFrame)
{
    RAB_LightInfo info;
    info.index = index;
    return info;
}

int RAB_TranslateLightIndex(uint index, bool currentToPrevious)
{
    return index < uint(uLocalLights + uEmitterCount + uDirectionalLights) ? int(index) : -1;
}

bool IsEmitterIndex(uint index)
{
    return index >= uint(uLocalLights) && index < uint(uLocalLights + uEmitterCount);
}

RAB_LightSample RAB_SamplePolymorphicLight(RAB_LightInfo info, RAB_Surface surface, float2 uv)
{
    RAB_LightSample result = RAB_EmptyLightSample();
    uint index = info.index;

    if (IsEmitterIndex(index))
    {
        Emitter emitter = uEmitters[index - uint(uLocalLights)];
        float root = sqrt(uv.x);
        float b1 = 1.0 - root;
        float b2 = uv.y * root;
        float3 p = emitter.v0.xyz * (1.0 - b1 - b2) + emitter.v1.xyz * b1 + emitter.v2.xyz * b2;
        float3 normal = cross(emitter.v1.xyz - emitter.v0.xyz, emitter.v2.xyz - emitter.v0.xyz);
        float doubleArea = length(normal);
        float3 d = p - surface.position;
        float distance2 = dot(d, d);
        if (doubleArea < 2e-10 || distance2 < 1e-8)
            return result;

        float distance = sqrt(distance2);
        float cosEmitter = abs(dot(normal / doubleArea, d / distance));
        if (cosEmitter < 1e-4)
            return result;

        result.toLight = d / distance;
        result.distance = distance * 0.999 - 2e-3;
        result.incoming = emitter.emission.rgb * (0.5 * doubleArea) * cosEmitter / distance2;
        result.emitter = 1;
        result.castsShadow = 1;
        result.valid = 1;
        return result;
    }

    uint analytic = index < uint(uLocalLights) ? index : index - uint(uEmitterCount);
    if (analytic >= uint(uLocalLights + uDirectionalLights))
        return result;
    Light light = uLights[analytic];

    float3 toLight;
    float distance;
    result.incoming = SampleLight(light, surface.position, uv, toLight, distance);
    result.toLight = toLight;
    result.distance = distance - 2e-3;
    result.castsShadow = light.castShadow;
    result.valid = 1;
    return result;
}

// The light the sample leaves towards the camera, before visibility : what shading multiplies by the reservoir's weight
float3 Contribution(RAB_Surface surface, RAB_LightSample lightSample)
{
    if (lightSample.valid == 0 || dot(surface.normal, lightSample.toLight) <= 0.0 || dot(surface.geometricNormal, lightSample.toLight) <= 0.0)
        return float3(0.0);

    Surface s = (Surface)0;
    s.position = surface.position;
    s.normal = surface.normal;
    s.geometricNormal = surface.geometricNormal;
    s.coatNormal = surface.geometricNormal;
    s.albedo = surface.albedo;
    s.roughness = surface.roughness;
    s.metallic = surface.metallic;
    s.coat = surface.coat;
    float3 F0 = lerp(float3(0.04), surface.albedo, surface.metallic);

    if (lightSample.emitter != 0)
    {
        float through = 1.0 - surface.coat.x * FresnelSchlick(max(dot(surface.geometricNormal, surface.viewDir), 0.0), float3(0.04)).x;
        return DiffuseBrdf(s, F0) * dot(surface.normal, lightSample.toLight) * through * lightSample.incoming;
    }
    return ReflectedLight(s, surface.viewDir, F0, lightSample.toLight) * lightSample.incoming;
}

float RAB_GetLightSampleTargetPdfForSurface(RAB_LightSample lightSample, RAB_Surface surface)
{
    float target = dot(Contribution(surface, lightSample), LUMINANCE);
    return target > 0.0 && !isinf(target) ? target : 0.0;
}

// --- visibility ---

bool RAB_GetConservativeVisibility(RAB_Surface surface, RAB_LightSample lightSample)
{
    if (lightSample.valid == 0)
        return false;
    if (lightSample.castsShadow == 0)
        return true;
    float offset = 1e-3 + 1e-4 * length(surface.position - uCameraPosition);
    return !Occluded(surface.position + surface.geometricNormal * offset, lightSample.toLight, lightSample.distance);
}

// The sample is the one seen from `previousSurface`. The last frame's structures are gone : this frame's stand for them.
bool RAB_GetTemporalConservativeVisibility(RAB_Surface surface, RAB_Surface previousSurface, RAB_LightSample lightSample)
{
    return RAB_GetConservativeVisibility(previousSurface, lightSample);
}
