// What the reservoir passes share : the uniforms, the surfaces of this frame and of the last one, and the scene. Built with SHARD_RTXDI only : it is copied
// next to the engine's shaders (compute/rtxdi) with the headers of NVIDIA's RTXDI library (cmake/ShardRTXDI.cmake).

#include "../pt/pt_glsl.slang"
#include "../pt/pt_scene.slang"
#include "../pt/pt_lights.slang"
#include "../pt/pt_secondary.slang"

[[vk::binding(0, 3)]] cbuffer Uniforms
{
    float4x4 uInvViewProjection;        // jittered as the G-buffer was drawn
    float3 uCameraPosition;
    float uMipBias;
    float3 uCameraForward;
    int uFrame;                         // seeds the noise
    float3 uPreviousCameraPosition;
    int uStandOnTraced;
    float3 uPreviousCameraForward;
    int uHistory;                       // 0 : the last frame's surfaces and reservoirs are not to be reused
    int uWidth;                         // of the picture traced
    int uHeight;
    int uTerms;                         // LIGHTING_TERM_* of the lighting drawn
    int uSurfaceSlot;                   // which half of the surfaces is this frame's
    int uLocalLights;                   // analytic lights with a position : the first of uLights
    int uDirectionalLights;             // the ones after them
    int uEmitterCount;
    float uEmitterPower;
    int uRayTracedBias;                 // reuse checks visibility with rays

    // RTXDI_RuntimeParameters, RTXDI_ReservoirBufferParameters and the buffers of the frame
    int uNeighborOffsetMask;
    int uReservoirRowPitch;
    int uReservoirArrayPitch;
    int uBufferTemporalInput;
    int uBufferTemporalOutput;          // the input of the spatial pass
    int uBufferSpatialOutput;           // what shading reads, and the next frame
    int uPermutationRandom;
    float uFireflyClamp;                // 0 : none
    float uIndirectIntensity;           // cvar pt.indirect_intensity
    int uSample;                        // frames already in the average

    // cvars pt.restir_*
    int uCandidates;                    // lights, and emissive triangles, a pixel tries each frame
    int uSpatialSamples;                // neighbours taken in the spatial passes
    float uSpatialRadius;               // and how far, in pixels
    int uHistoryLength;                 // frames a reservoir of ReSTIR DI is reused over at most
};

#define uSize int2(uWidth, uHeight)

// A surface as the next frame finds it again
struct StoredSurface
{
    float3 position;
    float viewDepth;                    // 0 : no surface
    uint normal;                        // octahedral, 2 x 16 bits
    uint geometricNormal;
    uint albedoRoughness;               // the albedo's square root, then the roughness : 4 x 8 bits
    uint metallicCoat;                  // metallic, coat, coat roughness : 3 x 8 bits
};
[[vk::binding(40, 1)]] RWStructuredBuffer<StoredSurface> uSurfaces;     // two pictures one after the other

uint PackUnorm4(float4 v)
{
    uint4 u = uint4(saturate(v) * 255.0 + 0.5);
    return u.x | (u.y << 8) | (u.z << 16) | (u.w << 24);
}

float4 UnpackUnorm4(uint v)
{
    return float4(v & 0xFF, (v >> 8) & 0xFF, (v >> 16) & 0xFF, v >> 24) / 255.0;
}
