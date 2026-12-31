// What RTXDI's ReSTIR GI asks the application for (the RAB_ functions of its integration guide), on the path tracer's scene. Needs restir_common.slang.
// A sample is a point some light comes from : where the path's diffuse ray landed, and what leaves it towards the pixel.

#include "restir_surface_bridge.slang"
#include "Rtxdi/GI/ReSTIRGIParameters.h"

[[vk::binding(44, 1)]] RWStructuredBuffer<RTXDI_PackedGIReservoir> uGIReservoirs;
#define RTXDI_GI_RESERVOIR_BUFFER uGIReservoirs
#define RTXDI_GI_ALLOWED_BIAS_CORRECTION 3  // RTXDI_BIAS_CORRECTION_RAY_TRACED

// What the diffuse lobe sends towards the camera of the radiance coming from a point, before visibility
float3 Reflected(RAB_Surface surface, float3 samplePosition, float3 radiance)
{
    float3 d = samplePosition - surface.position;
    float3 toSample = d / max(length(d), 1e-6);
    float cosine = dot(surface.normal, toSample);
    if (cosine <= 0.0 || dot(surface.geometricNormal, toSample) <= 0.0)
        return float3(0.0);

    Surface s = (Surface)0;
    s.albedo = surface.albedo;
    s.metallic = surface.metallic;
    float through = 1.0 - surface.coat.x * FresnelSchlick(max(dot(surface.geometricNormal, surface.viewDir), 0.0), float3(0.04)).x;
    return DiffuseBrdf(s, lerp(float3(0.04), surface.albedo, surface.metallic)) * cosine * through * radiance;
}

float RAB_GetGISampleTargetPdfForSurface(float3 samplePosition, float3 sampleRadiance, RAB_Surface surface)
{
    float target = dot(Reflected(surface, samplePosition, sampleRadiance), LUMINANCE);
    return target > 0.0 && !isinf(target) ? target : 0.0;
}

// A sample seen from very differently by the two surfaces is not reused
bool RAB_ValidateGISampleWithJacobian(inout float jacobian)
{
    if (!(jacobian > 0.1 && jacobian < 10.0))
        return false;
    jacobian = clamp(jacobian, 1.0 / 3.0, 3.0);
    return true;
}

bool RAB_GetConservativeVisibility(RAB_Surface surface, float3 samplePosition)
{
    float offset = 1e-3 + 1e-4 * length(surface.position - uCameraPosition);
    float3 origin = surface.position + surface.geometricNormal * offset;
    float3 d = samplePosition - origin;
    float distance = length(d);
    return distance < 1e-4 || !Occluded(origin, d / distance, distance * 0.999 - 2e-3);
}

bool RAB_GetTemporalConservativeVisibility(RAB_Surface surface, RAB_Surface previousSurface, float3 samplePosition)
{
    return RAB_GetConservativeVisibility(previousSurface, samplePosition);
}
