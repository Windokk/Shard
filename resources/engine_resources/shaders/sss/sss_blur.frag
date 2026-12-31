#version 430 core

// Screen-space subsurface scattering, in three draws :
//   0  the diffuse light of the subsurface pixels, taken out of the lit colour and divided by the albedo, everything that needs several reads done once a pixel ;
//   1  blur along x ;
//   2  blur along y, then the colour is put back together.
// A tap of the two blurs is two reads (the light and its depth).

in vec2 texCoords;
out vec4 fragColor;

#include "../common/depth.glsl"
#include "../common/tonemap.glsl"

#ifdef SHARD_GBUFFER_MS
#define G_SAMPLER sampler2DMS
#else
#define G_SAMPLER sampler2D
#endif

layout(binding = 0) uniform sampler2D sceneTexture;
layout(binding = 1) uniform G_SAMPLER gSubsurfaceTex;
layout(binding = 2) uniform G_SAMPLER gAlbedoTex;
layout(binding = 3) uniform G_SAMPLER gDepthTex;
layout(binding = 4) uniform sampler2D lightTexture;    // what the step before wrote : the light to blur, alpha below 0 where there is none

uniform int sssStep;
uniform int sssFrame;           // below 0 without a temporal anti-aliasing : the taps stay where they are
uniform mat4 projection;
uniform float blurStrength;     // 0..1, the weight of the blur over the lit colour, times what the material scatters

const int kTaps = 12;                   // on each side of the pixel, at most
const float kSpreadOfRadius = 0.08;     // d of a channel as a part of subsurfaceRadius (meters)
const float kSupport = 12.0;            // the kernel reaches this many d
const float kMaxRadiusPx = 72.0;
const float kChannelFloor = 0.35;       // the narrowest channel keeps this share of the widest one : a ratio too large between them leaves a colour fringe on a lit edge
const float kMinAlbedo = 0.01;          // linear

const float kNotScattering = -1.0;
const float kSilhouette = -2.0;

vec4 FetchG(G_SAMPLER tex, ivec2 pixel)
{
    return texelFetch(tex, pixel, 0);
}

// The light is what is blurred, not the picture : dividing by the albedo keeps the texture sharp. The G-buffer holds it sRGB encoded.
vec3 AlbedoOf(ivec2 pixel)
{
    return max(SRGBToLinear(FetchG(gAlbedoTex, pixel).rgb), vec3(kMinAlbedo));
}

float Amount(vec3 encoded)
{
    return max(encoded.r, max(encoded.g, encoded.b));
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
    return !IsSubsurface(pixel + ivec2(2, 0), size) || !IsSubsurface(pixel - ivec2(2, 0), size)
        || !IsSubsurface(pixel + ivec2(0, 2), size) || !IsSubsurface(pixel - ivec2(0, 2), size)
        || !IsSubsurface(pixel + ivec2(1, 1), size) || !IsSubsurface(pixel - ivec2(1, 1), size)
        || !IsSubsurface(pixel + ivec2(1, -1), size) || !IsSubsurface(pixel - ivec2(1, -1), size);
}

// The alpha of the lit colour is the share of it that is diffuse light (lit.frag, deferred). The rest, highlights and reflections, stays where it is.
vec3 SharpLight(vec4 scene)
{
    float luma = dot(scene.rgb, vec3(0.2126, 0.7152, 0.0722));
    return min(scene.rgb, vec3(luma * (1.0 - clamp(scene.a, 0.0, 1.0))));
}

void Prepare(ivec2 pixel, ivec2 size)
{
    float depth = FetchG(gDepthTex, pixel).r;
    if (Amount(FetchG(gSubsurfaceTex, pixel).rgb) <= 0.0 || IsEmptyDepth(depth))
    {
        fragColor = vec4(0.0, 0.0, 0.0, kNotScattering);
        return;
    }
    if (OnSilhouette(pixel, size))
    {
        fragColor = vec4(0.0, 0.0, 0.0, kSilhouette);
        return;
    }

    vec4 scene = texelFetch(sceneTexture, pixel, 0);
    vec3 light = (scene.rgb - SharpLight(scene)) / AlbedoOf(pixel);
    fragColor = vec4(min(light, vec3(65000.0)), 1.0);
}

// The radial distribution of Burley's normalized diffusion, exp(-r / d) + exp(-r / 3d) : a sharp core, which keeps the shapes, and a long tail, which carries the colour.
// `r` is the distance in the scene, not on the screen : the depth between two pixels keeps the light from jumping a gap, and narrows the blur on a slope.
vec3 Profile(float r, vec3 falloff)
{
    vec3 wide = exp(-r * falloff);      // exp(-r / 3d)
    return wide + wide * wide * wide;
}

vec3 Blur(ivec2 pixel, ivec2 size, ivec2 axis, vec3 center, vec3 tint)
{
    int flags = int(FetchG(gAlbedoTex, pixel).a * 255.0 + 0.5);
    float radius = 0.001 * exp2(float(flags >> 3) / 3.1);      // 5 bits, 1 mm to 1 m on a log scale (lit.frag, EncodeSubsurfaceRadius)

    float viewZ = LinearViewDepth(FetchG(gDepthTex, pixel).r, projection);
    float pixelsPerMeter = 0.5 * projection[0][0] * float(size.x) / (projection[3][3] != 0.0 ? 1.0 : max(viewZ, 1e-4));

    vec3 d = radius * kSpreadOfRadius * mix(vec3(kChannelFloor), vec3(1.0), tint);
    float reach = min(kSupport * max(d.r, max(d.g, d.b)) * pixelsPerMeter, kMaxRadiusPx);
    if (reach < 0.75)
        return center;

    int taps = clamp(int(ceil(reach * 0.5)), 3, kTaps);
    vec3 falloff = 1.0 / (3.0 * d);

    // With a temporal anti-aliasing the taps move every frame, and what falls between two of them is filled over time
    float jitter = sssFrame < 0 ? 0.0 : fract(InterleavedGradientNoise(vec2(pixel)) + float(sssFrame) * 0.618034 + float(axis.y) * 0.5) - 0.5;

    // Taps closer together near the pixel : offset(u) = reach * u * (0.25 + 0.75 u), each one weighed by the length it stands for, offset'(u) / taps
    float centerLength = 0.25 + 0.375 / float(taps);
    vec3 sum = center * (2.0 * centerLength);
    vec3 weightSum = vec3(2.0 * centerLength);

    for (int i = 1; i <= taps; ++i)
    {
        float u = (float(i) + jitter) / float(taps);
        int offset = int(reach * u * (0.25 + 0.75 * u) + 0.5);
        float len = 0.25 + 1.5 * u;
        float across = float(offset) / pixelsPerMeter;

        for (int side = -1; side <= 1; side += 2)
        {
            ivec2 tap = clamp(pixel + axis * (offset * side), ivec2(0), size - 1);
            vec4 light = texelFetch(lightTexture, tap, 0);
            if (light.a < 0.0)
                continue;

            float dz = LinearViewDepth(FetchG(gDepthTex, tap).r, projection) - viewZ;
            vec3 weight = Profile(sqrt(across * across + dz * dz), falloff) * len;
            sum += light.rgb * weight;
            weightSum += weight;
        }
    }

    return sum / weightSum;
}

void main()
{
    ivec2 size = textureSize(sceneTexture, 0);
    ivec2 pixel = ivec2(gl_FragCoord.xy);

    if (sssStep == 0)
    {
        Prepare(pixel, size);
        return;
    }

    vec4 light = texelFetch(lightTexture, pixel, 0);
    if (light.a < 0.0)
    {
        if (sssStep == 1)
        {
            fragColor = light;
            return;
        }
        vec4 scene = texelFetch(sceneTexture, pixel, 0);
        fragColor = vec4(scene.rgb, light.a == kSilhouette ? 1.0 : scene.a);
        return;
    }

    vec3 encoded = FetchG(gSubsurfaceTex, pixel).rgb;
    float amount = Amount(encoded);
    vec3 blurred = Blur(pixel, size, sssStep == 1 ? ivec2(1, 0) : ivec2(0, 1), light.rgb, encoded / amount);

    if (sssStep == 1)
    {
        fragColor = vec4(blurred, 1.0);
        return;
    }

    vec4 scene = texelFetch(sceneTexture, pixel, 0);
    vec3 sharp = SharpLight(scene);
    vec3 diffuse = mix(scene.rgb - sharp, blurred * AlbedoOf(pixel), clamp(amount * blurStrength, 0.0, 1.0));
    fragColor = vec4(diffuse + sharp, 1.0);
}
