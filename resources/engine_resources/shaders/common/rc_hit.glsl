// Lights a ray that hit the BVH, for the radiance cascades (rc_trace.comp) and their traced reflections (rc_reflect.comp) : direct light, shadows, materials, plus the bounce read in cascade 0.
// The includer declares the images it reads the probes from : uSH (rgba16f) and uDist0 (r16f).

layout(binding = 46) uniform samplerCube uSkyRadiance;
uniform bool uHasSky;
uniform float uSkyIntensity;

#include "light.glsl"
#include "raytracing_types.glsl"
#include "normal_map.glsl"

layout(std430, binding = 8)  readonly buffer BVHNodes          { BVHNode bvhNodes[]; };
layout(std430, binding = 9)  readonly buffer TrianglePositions { TrianglePos triPos[]; };
layout(std430, binding = 10) readonly buffer TriangleAttribs   { TriangleAttrib triAttrib[]; };
layout(std430, binding = 11) readonly buffer Materials         { GPUMaterial materials[]; };
layout(std430, binding = 12) readonly buffer Lights            { Light lights[]; };

#define SHARD_HIT_BACKFACES
#define SHARD_ALPHA_TEST
#include "raytracing_trace.glsl"

uniform int uLightCount;
uniform bool uUseBounce;
uniform float uBounceGain;

// Cascade 0 as the bounce reads it
uniform int uGrid0;
uniform int uTile0;
uniform float uSpacing0;
uniform int uBase0X, uBase0Y, uBase0Z;
uniform int uShRow0, uDistRow0;
// The far field, for the hits the grid above does not cover (0 : none)
uniform int uFarGrid;
uniform float uFarSpacing;
uniform int uFarBaseX, uFarBaseY, uFarBaseZ;
uniform int uFarShRow, uFarDistRow;

const float PI = 3.14159265359;

#define RC_FETCH_SH(t) imageLoad(uSH, t)
#define RC_FETCH_DIST(t) imageLoad(uDist0, t)
#include "rc_common.glsl"
#include "pbr_direct.glsl"

vec3 SkyRadiance(vec3 rd)
{
    return uHasSky ? textureLod(uSkyRadiance, rd, 2.0).rgb * uSkyIntensity : vec3(0.0);
}

// Shades a hit : radiance leaving the surface towards -rd. Returns false when the ray ends inside a solid (a back face of a single-sided material).
bool ShadeHit(vec3 ro, vec3 rd, HitInfo hit, out vec3 radiance)
{
    TriangleAttrib attrib = triAttrib[hit.triIndex];
    float w0 = 1.0 - hit.bary.x - hit.bary.y;
    vec3 n = normalize(attrib.n0.xyz * w0 + attrib.n1.xyz * hit.bary.x + attrib.n2.xyz * hit.bary.y);
    GPUMaterial mat = materials[uint(attrib.uvMatID.w)];

    vec3 hitPos = ro + rd * hit.t;

    bool backface = dot(n, rd) > 0.0;
    if (backface && (mat.flags & MAT_DOUBLE_SIDED_BIT) == 0u)
    {
        radiance = vec3(0.0);
        return false;
    }
    if (backface)
        n = -n;

    vec3 albedo = mat.albedo.rgb;
    float roughness = mat.roughness;
    float metallic = mat.metallic;
    radiance = mat.emissive.rgb;

    if (mat.textureFlags != 0u)
    {
        vec2 uv = vec2(attrib.n0.w, attrib.uvMatID.x) * w0
                + vec2(attrib.n1.w, attrib.uvMatID.y) * hit.bary.x
                + vec2(attrib.n2.w, attrib.uvMatID.z) * hit.bary.y;

        if ((mat.textureFlags & TEX_ALBEDO_BIT) != 0u)
            albedo = texture(sampler2D(mat.albedoTex), uv).rgb;
        if ((mat.textureFlags & TEX_METALLIC_BIT) != 0u)
            metallic *= texture(sampler2D(mat.metallicTex), uv).r;
        if ((mat.textureFlags & TEX_ROUGHNESS_BIT) != 0u)
            roughness *= texture(sampler2D(mat.roughnessTex), uv).r;
        if ((mat.textureFlags & TEX_EMISSIVE_BIT) != 0u)
            radiance *= texture(sampler2D(mat.emissiveTex), uv).rgb;

        if ((mat.textureFlags & TEX_NORMAL_BIT) != 0u)
        {
            vec3 tangent = normalize(attrib.t0.xyz * w0 + attrib.t1.xyz * hit.bary.x + attrib.t2.xyz * hit.bary.y);
            tangent = normalize(tangent - n * dot(tangent, n));
            vec3 bitangent = cross(n, tangent);
            TrianglePos corners = triPos[hit.triIndex];
            bitangent *= TangentHandedness(bitangent, corners.v1.xyz - corners.v0.xyz, corners.v2.xyz - corners.v0.xyz,
                vec2(attrib.n1.w - attrib.n0.w, attrib.uvMatID.y - attrib.uvMatID.x), vec2(attrib.n2.w - attrib.n0.w, attrib.uvMatID.z - attrib.uvMatID.x));
            mat3 TBN = mat3(tangent, bitangent, n);

            vec3 sampledNormal = DecodeTangentNormal(texture(sampler2D(mat.normalTex), uv), mat.attenuation.w);
            n = normalize(TBN * sampledNormal);
        }
    }

    vec3 viewDir = normalize(-rd);
    vec3 F0 = mix(vec3(0.04), albedo, metallic);

    for (int li = 0; li < uLightCount; li++)
    {
        Light light = lights[li];

        vec3 toLight;
        float dist;
        vec3 incomingRadiance;

        if (light.type == 0)
        {
            toLight = normalize(-light.direction.xyz);
            dist = 1e30;
            incomingRadiance = light.color.rgb * light.intensity;
        }
        else
        {
            vec3 d = light.position.xyz - hitPos;
            float dist2 = dot(d, d);
            if (light.radius > 0.0 && dist2 > light.radius * light.radius)
                continue;

            dist = sqrt(dist2);
            toLight = d / max(dist, 1e-6);
            float atten = LightRangeFalloff(light.radius, dist) / max(dist2, 1e-4);
            incomingRadiance = light.color.rgb * light.intensity * atten;

            if (light.type >= LIGHT_TYPE_RECT)
            {
                float emitted = max(dot(-toLight, normalize(light.direction.xyz)), 0.0);
                if (emitted <= 0.0)
                    continue;
                incomingRadiance *= emitted;
            }

            if (light.type == 2)
            {
                float cosAngle = dot(-toLight, normalize(light.direction.xyz));
                float t = clamp((cosAngle - light.outerCutoff) / max(light.innerCutoff - light.outerCutoff, 1e-4), 0.0, 1.0);
                if (t <= 0.0)
                    continue;
                incomingRadiance *= t;
            }
        }

        float NdotL = dot(n, toLight);
        if (NdotL > 0.0)
        {
            bool occluded = (light.castShadow != 0) && TraceRayAny(hitPos + n * 1e-3, toLight, dist - 2e-3);
            if (!occluded)
            {
                vec3 h = normalize(viewDir + toLight);
                vec3 F = FresnelSchlick(max(dot(h, viewDir), 0.0), F0);
                float D = DistributionGGX(n, h, roughness);
                float G = GeometrySmith(n, viewDir, toLight, roughness);
                vec3 specular = (D * G * F) / max(4.0 * max(dot(n, viewDir), 0.0) * NdotL, 1e-4) * EnergyCompensation(F0, GGXDirectionalAlbedo(dot(n, viewDir), roughness));
                vec3 kd = (vec3(1.0) - F) * (1.0 - metallic);
                radiance += (kd * albedo / PI + specular) * incomingRadiance * NdotL;
            }
        }
    }

    if (uUseBounce)
    {
        RCGrid grid0;
        grid0.base = ivec3(uBase0X, uBase0Y, uBase0Z);
        grid0.g = uGrid0;
        grid0.tile = uTile0;
        grid0.spacing = uSpacing0;
        grid0.shRow = uShRow0;
        grid0.distRow = uDistRow0;

        float weight;
        vec3 irradiance = RC_SampleIrradiance(grid0, hitPos, n, weight);
        float confidence = smoothstep(0.02, 0.35, weight);   // a point the probes barely cover reads their weights back normalised : noise, fed back

        float outside = uFarGrid > 0 ? RC_Outside(grid0, hitPos) : 0.0;
        if (outside > 0.0)
        {
            RCGrid far;
            far.base = ivec3(uFarBaseX, uFarBaseY, uFarBaseZ);
            far.g = uFarGrid;
            far.tile = 8;
            far.spacing = uFarSpacing;
            far.shRow = uFarShRow;
            far.distRow = uFarDistRow;

            float farWeight;
            vec3 farIrradiance = RC_SampleIrradiance(far, hitPos, n, farWeight);
            float nearShare = confidence * (1.0 - outside);
            float farShare = smoothstep(0.02, 0.35, farWeight) * outside * (1.0 - nearShare);
            confidence = nearShare + farShare;
            irradiance = (irradiance * nearShare + farIrradiance * farShare) / max(confidence, 1e-5);
        }

        // Capped below 1 : the feedback runs across frames, a geometric series that only converges for a gain < 1.
        vec3 kD = (vec3(1.0) - F0) * (1.0 - metallic);
        irradiance *= confidence;
        radiance += irradiance * min(albedo * kD * uBounceGain, vec3(0.95));
    }

    return true;
}
