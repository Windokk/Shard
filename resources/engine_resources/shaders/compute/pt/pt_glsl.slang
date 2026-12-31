// The GLSL the path tracer shares with the raster and with the offline reference, compiled as Slang : one source for the material, the lights and the sampling.
// Only files that hold no resource declaration and no matrix product can be listed here (GLSL's `*` on matrices is component wise in Slang).

#define vec2 float2
#define vec3 float3
#define vec4 float4
#define uvec2 uint2
#define mix lerp

static const float PI = 3.14159265359;

// A GLSL global constant is a Slang `static const`
#define const static const
#include "../../common/pbr_direct.glsl"
#include "../../common/light.glsl"
#include "../../common/raytracing_types.glsl"
#include "../../common/normal_map.glsl"
#include "../../common/octahedral.glsl"
#include "../../common/path_sampling.glsl"
#undef const
