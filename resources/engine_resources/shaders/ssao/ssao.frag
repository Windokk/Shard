#version 430 core

// Ground-truth ambient occlusion in R, screen-space contact shadows of the sun in G, the view depth they were computed at in B (ssao_blur.frag). Samplers have no layout(binding): this runs through RenderPass::overridePipeline and BindPassData assigns units to customSamplers at run time.

#include "../common/depth.glsl"

in vec2 texCoords;
out vec4 FragAO;

uniform sampler2D gDepth;
uniform sampler2D gNormal;

uniform mat4 projection;
uniform mat4 invProjection;
uniform float radius;
uniform float bias;
uniform float power;
uniform int noiseFrame;
uniform vec3 contactDirection;
uniform float contactLength;
uniform int stepCount;          // samples on each side of a slice (render.ssao_steps)

const float PI = 3.141592653589793;
const int SLICES = 3;
const int CONTACT_STEPS = 16;

vec3 ViewPos(vec2 uv, float depth)
{
    return PositionFromDepth(uv, depth, invProjection);
}

vec3 FetchViewPos(vec2 uv, vec2 size)
{
    ivec2 pixel = clamp(ivec2(uv * size), ivec2(0), ivec2(size) - 1);
    return ViewPos((vec2(pixel) + 0.5) / size, texelFetch(gDepth, pixel, 0).r);
}

float AmbientOcclusion(vec2 center, vec3 P, vec3 N, vec2 size, float sliceNoise, float stepNoise)
{
    bool orthographic = projection[3][3] > 0.5;
    vec3 V = orthographic ? vec3(0.0, 0.0, 1.0) : normalize(-P);

    float radiusPixels = radius * projection[1][1] * 0.5 * size.y / (orthographic ? 1.0 : max(-P.z, 1e-3));
    radiusPixels = min(radiusPixels, 0.25 * size.y);
    if (radiusPixels < 1.5)
        return 1.0;

    float visibility = 0.0;

    for (int slice = 0; slice < SLICES; slice++)
    {
        float phi = (float(slice) + sliceNoise) * PI / float(SLICES);
        vec2 omega = vec2(cos(phi), sin(phi));

        vec3 direction = vec3(omega, 0.0);
        vec3 ortho = direction - V * dot(direction, V);
        vec3 axis = normalize(cross(direction, V));
        vec3 projected = N - axis * dot(N, axis);
        float projectedLength = length(projected);
        if (projectedLength < 1e-4)
            continue;

        float n = sign(dot(ortho, projected)) * acos(clamp(dot(projected, V) / projectedLength, -1.0, 1.0));

        float horizon[2];
        for (int side = 0; side < 2; side++)
        {
            float s = side == 0 ? -1.0 : 1.0;
            float lowest = cos(n + s * 0.5 * PI);
            float highest = lowest;

            for (int i = 0; i < stepCount; i++)
            {
                float t = (float(i) + stepNoise) / float(stepCount);
                float distancePixels = max(t * t * radiusPixels, float(i) + 1.0);
                vec2 uv = center + s * omega * distancePixels / size;
                if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
                    break;

                vec3 delta = FetchViewPos(uv, size) - P;
                float distanceView = length(delta);
                if (distanceView < 1e-5)
                    continue;

                float falloff = clamp((1.0 - distanceView / radius) * 2.5, 0.0, 1.0);
                highest = max(highest, mix(lowest, dot(delta / distanceView, V), falloff));
            }

            horizon[side] = s * acos(clamp(highest, -1.0, 1.0));
        }

        float h0 = n + max(horizon[0] - n, -0.5 * PI);
        float h1 = n + min(horizon[1] - n, 0.5 * PI);
        float cosN = cos(n);
        float sinN = sin(n);
        float arc0 = 0.25 * (cosN + 2.0 * h0 * sinN - cos(2.0 * h0 - n));
        float arc1 = 0.25 * (cosN + 2.0 * h1 * sinN - cos(2.0 * h1 - n));
        visibility += projectedLength * (arc0 + arc1);
    }

    return clamp(visibility / float(SLICES), 0.0, 1.0);
}

float ContactShadow(vec3 P, vec3 N, vec2 size, float noise)
{
    if (contactLength <= 0.0 || dot(contactDirection, contactDirection) < 0.5 || dot(N, contactDirection) <= 0.0)
        return 1.0;

    float pixelWorld = 2.0 * max(-P.z, 0.0) / (projection[1][1] * size.y);
    vec3 origin = P + N * (2.0 * pixelWorld);
    float thickness = 0.5 * contactLength;

    for (int i = 0; i < CONTACT_STEPS; i++)
    {
        float t = (float(i) + noise) / float(CONTACT_STEPS);
        vec3 Q = origin + contactDirection * (t * contactLength);

        vec4 clip = projection * vec4(Q, 1.0);
        if (clip.w <= 0.0)
            break;
        vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
        if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
            break;

        float behind = FetchViewPos(uv, size).z - Q.z;
        if (behind > pixelWorld && behind < thickness)
            return smoothstep(0.75, 1.0, t);
    }

    return 1.0;
}

void main()
{
    // The centre of a texel of the depth : at half resolution this pixel falls between four of them, and a position made of one and the depth of another would occlude itself
    vec2 size = vec2(textureSize(gDepth, 0));
    ivec2 center = clamp(ivec2(texCoords * size), ivec2(0), ivec2(size) - 1);
    vec2 uv = (vec2(center) + 0.5) / size;

    float depth = texelFetch(gDepth, center, 0).r;
    if (IsEmptyDepth(depth))
    {
        FragAO = vec4(1.0, 1.0, 65000.0, 1.0);
        return;
    }

    vec3 P = ViewPos(uv, depth);
    vec3 N = normalize(texelFetch(gNormal, center, 0).rgb);

    ivec2 pixel = ivec2(gl_FragCoord.xy);
    const float rotations[6] = float[](60.0, 300.0, 180.0, 240.0, 120.0, 0.0);
    float sliceNoise = float((((pixel.x + pixel.y) & 3) << 2) + (pixel.x & 3)) / 16.0;
    float stepNoise = 0.25 * float((pixel.y - pixel.x) & 3);
    sliceNoise = fract(sliceNoise + rotations[noiseFrame % 6] / 360.0);
    stepNoise = fract(stepNoise + 0.25 * float((noiseFrame / 6) % 4) + 0.125);

    float ao = AmbientOcclusion(uv, P + N * bias * 0.1, N, size, sliceNoise, stepNoise);

    FragAO = vec4(pow(ao, power), ContactShadow(P, N, size, sliceNoise), min(LinearViewDepth(depth, projection), 65000.0), 1.0);
}
