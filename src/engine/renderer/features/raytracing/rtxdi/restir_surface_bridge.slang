// What RTXDI asks the application for about surfaces, the same for ReSTIR DI and GI. Needs restir_common.slang.

// No presampled tiles of lights ; temporal reuse defaults to no bias correction unless told
#define RTXDI_ENABLE_PRESAMPLING 0
#define RTXDI_ALLOWED_BIAS_CORRECTION 3     // RTXDI_BIAS_CORRECTION_RAY_TRACED

#include "Rtxdi/RtxdiParameters.h"
#include "Rtxdi/Utils/RandomSamplerState.hlsli"

[[vk::binding(42, 1)]] StructuredBuffer<float2> uNeighborOffsets;
#define RTXDI_NEIGHBOR_OFFSETS_BUFFER uNeighborOffsets

static const float3 LUMINANCE = float3(0.2126, 0.7152, 0.0722);

// --- surfaces ---

struct RAB_Surface
{
    float3 position;
    float3 normal;
    float3 geometricNormal;
    float3 viewDir;             // towards the camera
    float3 albedo;
    float roughness;
    float metallic;
    float2 coat;
    float viewDepth;            // 0 : no surface
};

struct RAB_Material
{
    float3 albedo;
    float roughness;
    float metallic;
};

RAB_Surface RAB_EmptySurface()
{
    return (RAB_Surface)0;
}

bool RAB_IsSurfaceValid(RAB_Surface surface)
{
    return surface.viewDepth > 0.0;
}

RAB_Surface RAB_GetGBufferSurface(int2 pixel, bool previousFrame)
{
    RAB_Surface surface = RAB_EmptySurface();
    if (any(pixel < 0) || any(pixel >= uSize) || (previousFrame && uHistory == 0))
        return surface;

    int slot = previousFrame ? 1 - uSurfaceSlot : uSurfaceSlot;
    StoredSurface stored = uSurfaces[slot * uSize.x * uSize.y + pixel.y * uSize.x + pixel.x];
    if (stored.viewDepth <= 0.0)
        return surface;

    surface.position = stored.position;
    surface.viewDepth = stored.viewDepth;
    surface.normal = UnpackNormal(stored.normal);
    surface.geometricNormal = UnpackNormal(stored.geometricNormal);
    surface.viewDir = normalize((previousFrame ? uPreviousCameraPosition : uCameraPosition) - stored.position);
    float4 albedoRoughness = UnpackUnorm4(stored.albedoRoughness);
    float4 metallicCoat = UnpackUnorm4(stored.metallicCoat);
    surface.albedo = albedoRoughness.rgb * albedoRoughness.rgb;
    surface.roughness = albedoRoughness.a;
    surface.metallic = metallicCoat.x;
    surface.coat = metallicCoat.yz;
    return surface;
}

float3 RAB_GetSurfaceWorldPos(RAB_Surface surface) { return surface.position; }
float3 RAB_GetSurfaceNormal(RAB_Surface surface) { return surface.normal; }
float RAB_GetSurfaceLinearDepth(RAB_Surface surface) { return surface.viewDepth; }

RAB_Material RAB_GetMaterial(RAB_Surface surface)
{
    RAB_Material material;
    material.albedo = surface.albedo;
    material.roughness = surface.roughness;
    material.metallic = surface.metallic;
    return material;
}

bool RAB_AreMaterialsSimilar(RAB_Material a, RAB_Material b)
{
    if (abs(a.roughness - b.roughness) > 0.5 * max(a.roughness, b.roughness) || abs(a.metallic - b.metallic) > 0.25)
        return false;
    return abs(dot(a.albedo, LUMINANCE) - dot(b.albedo, LUMINANCE)) <= 0.25;
}

int2 RAB_ClampSamplePositionIntoView(int2 pixel, bool previousFrame)
{
    // Mirrored back inside : clamping would pile the neighbours up on the edge
    if (pixel.x < 0) pixel.x = -pixel.x;
    if (pixel.y < 0) pixel.y = -pixel.y;
    if (pixel.x >= uSize.x) pixel.x = 2 * uSize.x - pixel.x - 1;
    if (pixel.y >= uSize.y) pixel.y = 2 * uSize.y - pixel.y - 1;
    return pixel;
}

RTXDI_RuntimeParameters RuntimeParameters()
{
    RTXDI_RuntimeParameters runtime;
    runtime.neighborOffsetMask = uint(uNeighborOffsetMask);
    runtime.activeCheckerboardField = 0;
    runtime.frameIndex = uint(uFrame);
    return runtime;
}

RTXDI_ReservoirBufferParameters ReservoirLayout(int rowPitch, int arrayPitch)
{
    RTXDI_ReservoirBufferParameters layout;
    layout.reservoirBlockRowPitch = uint(rowPitch);
    layout.reservoirArrayPitch = uint(arrayPitch);
    return layout;
}

// Where the surface was, in pixels, and by how much its depth differed
float3 ScreenMotion(RAB_Surface surface, float2 velocity)
{
    return float3(-velocity * float2(uSize), dot(surface.position - uPreviousCameraPosition, uPreviousCameraForward) - surface.viewDepth);
}
