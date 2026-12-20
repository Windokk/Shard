#version 430 core

in vec2 texCoords;
out vec4 fragColor;

#include "../common/depth.glsl"

#ifdef SHARD_GBUFFER_MS
#define G_SAMPLER sampler2DMS
#else
#define G_SAMPLER sampler2D
#endif

layout(binding = 0) uniform sampler2D sceneTexture;
layout(binding = 1) uniform G_SAMPLER gSubsurfaceTex;
layout(binding = 2) uniform G_SAMPLER gAlbedoTex;
layout(binding = 3) uniform G_SAMPLER gDepthTex;

uniform vec2 blurDirection;     // (1, 0) then (0, 1) : two passes of a separable blur
uniform mat4 projection;
uniform float blurStrength;     // 0..1, the weight of the blur over the lit colour, times what the material scatters

const int kTaps = 12;
const float kSpreadOfRadius = 0.25;     // the width of a channel as a part of subsurfaceRadius : Gaussian sigma, in meters
const float kMaxSigmaPx = 24.0;
const float kChannelFloor = 0.35;      // the narrowest channel keeps this share of the widest one : a ratio too large between them leaves a colour fringe on a lit edge

vec4 FetchG(G_SAMPLER tex, ivec2 pixel)
{
#ifdef SHARD_GBUFFER_MS
    return texelFetch(tex, pixel, 0);
#else
    return texelFetch(tex, pixel, 0);
#endif
}

// The blur works on the light, not on the picture : dividing by the albedo keeps the texture sharp (a blur of the colour smears the veins and the freckles, and the
// channels that blur at different widths turn the edges of an albedo detail cyan).
const float kMinAlbedo = 0.04;

vec3 AlbedoOf(ivec2 pixel)
{
    return max(FetchG(gAlbedoTex, pixel).rgb, vec3(kMinAlbedo));
}

float Amount(vec3 encoded)
{
    return max(encoded.r, max(encoded.g, encoded.b));
}

// The radius is in the 6 high bits of the albedo alpha of the G-buffer, 1 mm to 1 m on a log scale (lit.frag, EncodeSubsurfaceRadius).
float RadiusOf(ivec2 pixel)
{
    int flags = int(FetchG(gAlbedoTex, pixel).a * 255.0 + 0.5);
    return 0.001 * exp2(float(flags >> 2) / 6.3);
}

bool IsSubsurface(ivec2 pixel, ivec2 size)
{
    if (any(lessThan(pixel, ivec2(0))) || any(greaterThanEqual(pixel, size)))
        return false;
    return Amount(FetchG(gSubsurfaceTex, pixel).rgb) > 0.0;
}

// The resolved colour of a pixel on the silhouette holds what is behind it (a window, the sky) : it is not light of the surface, and the channels that blur wider
// would take it away from the red first and leave a cyan fringe. Those pixels are left alone and never gathered.
bool OnSilhouette(ivec2 pixel, ivec2 size)
{
    ivec2 along = ivec2(round(blurDirection));
    // Two pixels : the anti-aliasing resolve spreads the background over about as many.
    return !IsSubsurface(pixel + along, size) || !IsSubsurface(pixel - along, size)
        || !IsSubsurface(pixel + 2 * along, size) || !IsSubsurface(pixel - 2 * along, size);
}

void main()
{
    ivec2 size = textureSize(sceneTexture, 0);
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec4 center = texelFetch(sceneTexture, pixel, 0);

    vec3 encoded = FetchG(gSubsurfaceTex, pixel).rgb;
    float amount = Amount(encoded);
    float depth = FetchG(gDepthTex, pixel).r;
    if (amount <= 0.0 || blurStrength <= 0.0 || IsEmptyDepth(depth) || OnSilhouette(pixel, size))
    {
        fragColor = center;
        return;
    }

    vec3 tint = encoded / amount;
    vec3 albedo = AlbedoOf(pixel);
    float radius = RadiusOf(pixel);
    float viewZ = LinearViewDepth(depth, projection);
    float pixelsPerMeter = 0.5 * projection[0][0] * float(size.x) / max(viewZ, 1e-4);

    vec3 sigma = clamp(radius * kSpreadOfRadius * mix(vec3(kChannelFloor), vec3(1.0), tint) * pixelsPerMeter, vec3(0.0), vec3(kMaxSigmaPx));
    float widest = max(sigma.r, max(sigma.g, sigma.b));
    if (widest < 0.5)
    {
        fragColor = center;
        return;
    }

    float step_ = max(3.0 * widest / float(kTaps), 0.5);
    float depthRange = max(radius * 3.0, 1e-4);

    vec3 sum = center.rgb / albedo;
    vec3 weightSum = vec3(1.0);
    for (int i = -kTaps; i <= kTaps; ++i)
    {
        if (i == 0)
            continue;

        float offset = float(i) * step_;
        ivec2 tap = clamp(pixel + ivec2(round(blurDirection * offset)), ivec2(0), size - 1);

        float tapDepth = FetchG(gDepthTex, tap).r;
        if (IsEmptyDepth(tapDepth) || Amount(FetchG(gSubsurfaceTex, tap).rgb) <= 0.0 || OnSilhouette(tap, size))
            continue;

        float dz = (LinearViewDepth(tapDepth, projection) - viewZ) / depthRange;
        float reach = exp(-dz * dz);
        vec3 weight = exp(-0.5 * (offset * offset) / max(sigma * sigma, vec3(1e-4))) * reach;

        sum += texelFetch(sceneTexture, tap, 0).rgb / AlbedoOf(tap) * weight;
        weightSum += weight;
    }

    vec3 blurred = sum / weightSum * albedo;
    fragColor = vec4(mix(center.rgb, blurred, clamp(amount * blurStrength, 0.0, 1.0)), center.a);
}
