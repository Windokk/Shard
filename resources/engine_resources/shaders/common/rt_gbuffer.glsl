// The pixel of the G-buffer the ray traced GI lights (compute/rt/*.comp). SHARD_GBUFFER_MS : the first sample of a multisampled G-buffer.
#include "depth.glsl"
#include "octahedral.glsl"

#ifdef SHARD_GBUFFER_MS
layout(binding = 40) uniform sampler2DMS uDepth;
layout(binding = 41) uniform sampler2DMS uNormals;
#else
layout(binding = 40) uniform sampler2D uDepth;
layout(binding = 41) uniform sampler2D uNormals;
#endif

uniform mat4 uInvViewProjection;      // the one the deferred lighting rebuilds its positions with
uniform vec3 uCameraPosition;

struct PixelSurface
{
    vec3 position;
    vec3 normal;                // shading
    vec3 geometricNormal;
};

// False : nothing was drawn there
bool LoadSurface(ivec2 pixel, ivec2 size, out PixelSurface surface)
{
    float depth = texelFetch(uDepth, pixel, 0).r;
    if (IsEmptyDepth(depth))
        return false;

    surface.position = PositionFromDepth((vec2(pixel) + 0.5) / vec2(size), depth, uInvViewProjection);
    vec4 normals = texelFetch(uNormals, pixel, 0);
    // A degenerate triangle writes a NaN normal : averaged by the filter, one such pixel would spread to its neighbours and stay in the history
    if (any(isnan(normals)) || any(isinf(normals)))
        return false;
    surface.normal = OctDecode(normals.xy);
    surface.geometricNormal = OctDecode(normals.zw);
    return true;
}
