#version 430 core

#include "../common/light.glsl"

#define MAX_DIRECTIONAL_LIGHTS 3
#define NUM_CASCADES (MAX_DIRECTIONAL_LIGHTS * 3)
#define MAX_SPOT_LIGHTS 10

#include "../common/depth.glsl"

in vec2 texCoords;
out vec4 fragColor;

layout(std430, binding = 0) buffer LightBuffer {
    Light lights[];
};

layout(binding = 0) uniform sampler2D depthTexture;
layout(binding = 7) uniform sampler2DArray dirShadowMapArray;
layout(binding = 8) uniform sampler2DArray spotShadowMapArray;

uniform mat4 invViewProjection;
uniform mat4 viewMatrix;
uniform vec3 cameraPosition;

uniform mat4 dirLightSpaceMatrices[NUM_CASCADES];
uniform float dirCascadeSplits[NUM_CASCADES];
uniform int dirCascadeCount;
uniform mat4 spotLightSpaceMatrices[MAX_SPOT_LIGHTS];
uniform int shadowsEnabled;
uniform float shadowDistance;

uniform int lightCount;
uniform int noiseFrame;

uniform float density;
uniform vec3 albedo;
uniform float anisotropy;
uniform float baseHeight;
uniform float heightFalloff;
uniform float maxDistance;
uniform vec3 ambient;

const int kSteps = 48;
const float PI = 3.141592653589793;

float Phase(float cosTheta)
{
    float g2 = anisotropy * anisotropy;
    return (1.0 - g2) / (4.0 * PI * pow(max(1.0 + g2 - 2.0 * anisotropy * cosTheta, 1e-4), 1.5));
}

float SunVisibility(int shadowIndex, vec3 p)
{
    float viewDepth = abs((viewMatrix * vec4(p, 1.0)).z);
    int base = shadowIndex * dirCascadeCount;
    int cascade = base + dirCascadeCount - 1;
    for (int i = 0; i < dirCascadeCount; ++i) {
        if (viewDepth < dirCascadeSplits[base + i]) {
            cascade = base + i;
            break;
        }
    }

    vec4 ls = dirLightSpaceMatrices[cascade] * vec4(p, 1.0);
    vec3 proj = ls.xyz / ls.w;
    proj.xy = proj.xy * 0.5 + 0.5;   // shadow maps : z is the NDC z
    if (any(lessThan(proj.xy, vec2(0.0))) || any(greaterThan(proj.xy, vec2(1.0))) || proj.z > 1.0)
        return 1.0;

    return proj.z - 0.002 <= textureLod(dirShadowMapArray, vec3(proj.xy, float(cascade)), 0.0).r ? 1.0 : 0.0;
}

float SpotVisibility(int slot, vec3 p)
{
    vec4 ls = spotLightSpaceMatrices[slot] * vec4(p, 1.0);
    if (ls.w <= 0.0)
        return 1.0;
    vec3 proj = ls.xyz / ls.w;
    proj.xy = proj.xy * 0.5 + 0.5;   // shadow maps : z is the NDC z
    if (any(lessThan(proj.xy, vec2(0.0))) || any(greaterThan(proj.xy, vec2(1.0))) || proj.z > 1.0)
        return 1.0;

    return proj.z - 0.0005 <= textureLod(spotShadowMapArray, vec3(proj.xy, float(slot)), 0.0).r ? 1.0 : 0.0;
}

float ShadowRangeWeight(vec3 p)
{
    if (shadowDistance <= 0.0)
        return 1.0;
    return 1.0 - smoothstep(0.9 * shadowDistance, shadowDistance, abs((viewMatrix * vec4(p, 1.0)).z));
}

vec3 InScatter(vec3 p, vec3 rayDir)
{
    vec3 radiance = ambient;
    float shadowWeight = shadowsEnabled != 0 ? ShadowRangeWeight(p) : 0.0;

    for (int i = 0; i < lightCount; ++i) {
        Light l = lights[i];
        bool shadowed = shadowWeight > 0.0 && l.castShadow == 1 && l.shadowIndex >= 0;
        vec3 L;
        float attenuation = 1.0;
        float visibility = 1.0;

        if (l.type == 0) {
            L = -normalize(l.direction.xyz);
            if (shadowed)
                visibility = mix(1.0, SunVisibility(l.shadowIndex, p), shadowWeight);
        } else {
            vec3 toLight = l.position.xyz - p;
            float dist = length(toLight);
            if (l.radius > 0.0 && dist >= l.radius)
                continue;
            L = toLight / max(dist, 1e-4);
            attenuation = LightRangeFalloff(l.radius, dist) / max(dist * dist, 0.25);

            if (l.type >= LIGHT_TYPE_RECT)
                attenuation *= max(dot(-L, normalize(l.direction.xyz)), 0.0);

            if (l.type == 2) {
                float cosTheta = dot(L, normalize(-l.direction.xyz));
                attenuation *= clamp((cosTheta - l.outerCutoff) / (l.innerCutoff - l.outerCutoff), 0.0, 1.0);
                if (shadowed && attenuation > 0.0)
                    visibility = mix(1.0, SpotVisibility(l.shadowIndex, p), shadowWeight);
            }
        }

        radiance += l.color.rgb * (l.intensity * attenuation * visibility * Phase(dot(rayDir, L)));
    }

    return radiance;
}

void main()
{
    ivec2 full = textureSize(depthTexture, 0);
    ivec2 pixel = min(ivec2(gl_FragCoord.xy) * 2, full - 1);
    float depth = texelFetch(depthTexture, pixel, 0).r;

    vec2 uv = (vec2(pixel) + 0.5) / vec2(full);
    vec3 toSurface = PositionFromDepth(uv, depth, invViewProjection) - cameraPosition;
    float surfaceDistance = length(toSurface);
    vec3 rayDir = toSurface / max(surfaceDistance, 1e-4);
    float rayLength = IsEmptyDepth(depth) ? maxDistance : min(surfaceDistance, maxDistance);

    float stepLength = rayLength / float(kSteps);
    float jitter = fract(52.9829189 * fract(dot(gl_FragCoord.xy + 5.588238 * float(noiseFrame), vec2(0.06711056, 0.00583715))));

    vec3 scattered = vec3(0.0);
    float transmittance = 1.0;

    for (int i = 0; i < kSteps; ++i) {
        vec3 p = cameraPosition + rayDir * ((float(i) + jitter) * stepLength);
        float extinction = density * exp(-heightFalloff * max(p.y - baseHeight, 0.0));
        float stepTransmittance = exp(-extinction * stepLength);

        scattered += transmittance * (1.0 - stepTransmittance) * albedo * InScatter(p, rayDir);
        transmittance *= stepTransmittance;
    }

    fragColor = vec4(scattered, transmittance);
}
