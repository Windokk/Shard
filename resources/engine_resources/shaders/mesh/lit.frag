#version 430 core
// Engine-owned textures that change per frame or per volume are bindless handles, so they cost no sampler units (32 on some drivers).
#extension GL_ARB_bindless_texture : enable

#include "../common/light.glsl"
#include "../common/cluster.glsl"
#include "../common/normal_map.glsl"
#include "../common/tonemap.glsl"
#include "../common/depth.glsl"

layout(std430, binding = 0) buffer LightBuffer {
    Light lights[];
};

layout(std430, binding = 2) readonly buffer LightGrid {
    uvec2 clusters[];
};
layout(std430, binding = 3) readonly buffer LightIndexList {
    uint lightIndices[];
};

uniform uvec2 clusterGridSizeXY;
uniform float clusterScaleZ;
uniform float clusterBiasZ;

// Three programs from one file (Shader::GetVariant): forward, SHARD_GBUFFER (material half, writes the G-buffer), SHARD_DEFERRED_LIGHTING (lighting half, same ShadeSurface).
// And a fourth, SHARD_SURFACE_BAKE : the material half again, drawn flat into the atlas the hits of the traced scene read (lit.vert places it). Its first two
// outputs hold that instead : albedo (sRGB encoded) and roughness, how the normal is bent and metallic.
#ifdef SHARD_SURFACE_BAKE
#define SHARD_GBUFFER
#endif
#ifdef SHARD_GBUFFER
layout(location = 0) out vec4 gAlbedo;
layout(location = 1) out vec4 gNormals;
#ifndef SHARD_SURFACE_BAKE
layout(location = 2) out vec4 gMaterial;
layout(location = 3) out vec4 gBaked;
layout(location = 4) out vec4 gExtra;
layout(location = 5) out vec4 gSubsurface;
#endif
#else
out vec4 fragColor;
#endif

#ifdef SHARD_DEFERRED_LIGHTING
vec3 worldPos;
uniform mat4 uView;
uniform mat4 uInvViewProjection;
#define viewMatrix uView
#else
in vec2 texCoord;
in vec2 lightmapUV;
in vec4 color;
in vec3 worldPos;
in mat4 viewMatrix;
in vec3 T;
in vec3 B;
in vec3 N_in;
#if defined(INSTANCED) && !defined(SHARD_CUSTOM_SURFACE)
flat in vec4 vInstance;
flat in float vLodFade;
flat in float vSway;
flat in vec3 vGround;
in float vBlade;
flat in vec4 vInstanceData;
uniform bool uFoliageCheap;
#endif
#include "../common/tiled_surface_material.glsl"
#endif

#if defined(INSTANCED) && !defined(SHARD_CUSTOM_SURFACE) && !defined(SHARD_DEFERRED_LIGHTING)
// The crossfade between two LODs of an instance : each of the two keeps its half of a screen-space dither
void LodFadeDiscard(float fade) {
    if (fade < 1.5) {
        float dither = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
        float a = fade >= 0.0 ? fade : -1.0 - fade;
        if (fade >= 0.0 ? dither >= a : dither < a)
            discard;
    }
}
#endif

// The depth sweep of a masked material has a program of its own (Shader::HasDepthOnlyVariant), with nothing but what decides whether a pixel exists :
// the big program below costs several times more to run, even returning early. The shaded sweep tests for the very same depth (lit.vert's gl_Position
// is invariant). The OpenGL driver does not always read the same mip level in two programs : there this one alone decides which pixels exist, the
// shaded sweep not testing the alpha again. Vulkan tests it in both, and so do the draws without a depth sweep : keep this test and the one further
// down the same. Not for a shader that writes its own surface, whose alpha may come from CustomSurface. It stays below the inputs above : Vulkan
// numbers them in the order they are declared, so a program that declared only the ones it reads would read the wrong ones.
#if defined(SHARD_DEPTH_ONLY) && !defined(SHARD_CUSTOM_SURFACE)

layout(binding = 0) uniform sampler2D albedo;
layout(binding = 15) uniform sampler2D opacityMask;
uniform float opacity;
uniform float alphaCutoff;
uniform bool masked;

void main() {
#ifdef INSTANCED
    LodFadeDiscard(vLodFade);
#endif
    float alpha = texture(albedo, texCoord).a;
    alpha *= texture(opacityMask, texCoord).r * opacity;
    if (masked && alpha < alphaCutoff)
        discard;
}

#else

// A shader of its own blends its materials and keeps everything else of this one, in every pass : it defines SHARD_CUSTOM_SURFACE, includes this file
// ("engine:mesh/lit.frag") and writes CustomSurface. `surface` comes in filled from the material's parameters ; texCoord, worldPos (render space), the
// geometric normal N and the functions of common/tiled_surface_material.glsl are there to read. Texture units 20 to 29 are free for its own textures.
#if defined(SHARD_CUSTOM_SURFACE) && !defined(SHARD_DEFERRED_LIGHTING)
struct SurfaceMaterial {
    vec4 baseColor;          // linear ; a is the opacity
    vec3 normal;             // in tangent space
    float metallic;
    float roughness;
    float occlusion;
    vec3 emission;
};
void CustomSurface(inout SurfaceMaterial surface);
#endif

vec3 N;

uniform int lightNB;

uniform vec3 camPos;

uniform bool masked;

uniform bool depthPrepass;

uniform int viewMode;
uniform bool showLighting;
uniform bool showShadows;
uniform int excludedLightingTerms;

uniform bool shadowsEnabled;
// The material does not receive shadows. Deferred lighting reads it from the G-buffer.
#ifdef SHARD_DEFERRED_LIGHTING
bool ignoreShadows;
#else
uniform bool ignoreShadows;
#endif
uniform float shadowDistance;
uniform int dirShadowFilterRadius;
uniform float dirShadowFilterSpread;
uniform float dirShadowNormalBias;
uniform float dirShadowDepthBias;
uniform float dirShadowSlopeBias;
uniform int spotShadowFilterRadius;
uniform float spotShadowFilterSpread;
uniform float spotShadowDepthBias;
uniform float spotShadowMinDepthBias;
uniform int pointShadowFilterSamples;
uniform float pointShadowFilterRadius;
uniform float pointShadowDepthBias;

#define MAX_DIRECTIONAL_LIGHTS 3
#define MAX_CASCADES_PER_LIGHT 6
#define NUM_CASCADES (MAX_DIRECTIONAL_LIGHTS * 3)

uniform int dirCascadeCount;
uniform vec3 dirCascadeColors[MAX_CASCADES_PER_LIGHT];

uniform mat4 dirLightSpaceMatrices[NUM_CASCADES];
uniform float dirCascadeSplits[NUM_CASCADES];

uniform mat4 spotLightSpaceMatrices[10];

uniform float pointLightFarPlanes[10];

#ifdef SHARD_DEFERRED_LIGHTING
#ifdef SHARD_GBUFFER_MS
#define GBUFFER_SAMPLER sampler2DMS
// Reading gl_SampleID makes the whole draw run once per sample. With SHARD_GBUFFER_SPLIT the draw is cut in two, using the edge mask (gbuffer_edge_mask.frag) :
//   SHARD_GBUFFER_INTERIOR : the pixels whose samples show one surface, lit once from sample 0 (the colour goes to every sample).
//   otherwise              : the edge pixels, lit once per sample.
// Without SHARD_GBUFFER_SPLIT every pixel is lit once per sample.
#ifdef SHARD_GBUFFER_INTERIOR
#define GBUFFER_SAMPLE_INDEX 0
#else
#define GBUFFER_SAMPLE_INDEX gl_SampleID
#endif
#define GBUFFER_FETCH(tex, pixel) texelFetch(tex, pixel, GBUFFER_SAMPLE_INDEX)
#define GBUFFER_SIZE(tex) textureSize(tex)
#else
#define GBUFFER_SAMPLER sampler2D
#define GBUFFER_FETCH(tex, pixel) texelFetch(tex, pixel, 0)
#define GBUFFER_SIZE(tex) textureSize(tex, 0)
#endif
layout(binding = 0) uniform GBUFFER_SAMPLER gAlbedoTex;
layout(binding = 1) uniform GBUFFER_SAMPLER gNormalsTex;
layout(binding = 2) uniform GBUFFER_SAMPLER gMaterialTex;
layout(binding = 3) uniform GBUFFER_SAMPLER gBakedTex;
layout(binding = 15) uniform GBUFFER_SAMPLER gExtraTex;
layout(binding = 36) uniform GBUFFER_SAMPLER gSubsurfaceTex;
#ifdef SHARD_GBUFFER_SPLIT
// 1 where the samples of the pixel do not all show the same surface.
layout(binding = 11) uniform sampler2D gEdgeMaskTex;
#endif
#else
layout(binding = 0) uniform sampler2D albedo;
layout(binding = 1) uniform sampler2D metallicMap;
layout(binding = 2) uniform sampler2D roughnessMap;
layout(binding = 3) uniform sampler2D normalMap;
layout(binding = 11) uniform sampler2D aoMap;
layout(binding = 15) uniform sampler2D opacityMask;
uniform float opacity;
uniform float alphaCutoff;
uniform float normalStrength;
// @group Clear coat
uniform float clearcoat;
uniform float clearcoatRoughness;
// @group

uniform float translucency;         // 0..1 : how much of the light on the back of a thin surface comes through
// @group Foliage
uniform float instanceVariation;    // 0..1 : each instance a little lighter or darker and off in hue
uniform float foliageNormal;        // 0..1 : the normals bent towards the up of the instance, lit like the ground
uniform float foliageGradient;      // 0..1 : the root of a blade darker and richer, its tip lighter and yellower
uniform float foliageRootShade;     // 0..1 : how dark the foot of a blade is, in place of the occlusion the screen-space pass no longer gives it
uniform float foliageGroundBlend;   // 0..1 : how much the foot of a blade takes the colour of the ground
// @group
// @group Subsurface
uniform float subsurface;           // 0..1 : how much of the diffuse light scatters inside the surface
uniform vec3 subsurfaceColor;       // The colour the light takes in the surface (skin : red goes furthest)
uniform float subsurfaceRadius;     // Meters : how far the light spreads, and the unit of thickness for the light that comes through
uniform float thickness;            // Meters : thickness of the part where the thickness map is 1 (also read by the glass)
// Units 34 and 35 : 16-19 and 30-31 belong to the tiled surfaces, 20-22 to the landscape and the impostors.
layout(binding = 34) uniform sampler2D subsurfaceMap;   // rgb tints the scattering, alpha weights it
layout(binding = 35) uniform sampler2D thicknessMap;    // Red scales the thickness
// @group Transmission
uniform float transmission;
uniform float ior;
uniform vec3 attenuationColor;
uniform float attenuationDistance;
// @group
uniform uvec2 transmissionHandle;
uniform mat4 transmissionViewProjection;
uniform float transmissionMaxLod;
#endif

layout(binding = 4) uniform samplerCube ibl_irradianceMap;
layout(binding = 5) uniform samplerCube ibl_prefilteredEnvMap;

// MUST equal ProbeManager::kMaxProbeVolumes. DDGI_PickVolume takes the smallest volume containing the point, -1 falls back to IBL diffuse.
#define MAX_PROBE_VOLUMES 2

#define DDGI_MIN_TAP_WEIGHT 0.004

uniform uvec2 ddgi_irradianceAtlasHandle[MAX_PROBE_VOLUMES];
uniform uvec2 ddgi_distanceAtlasHandle[MAX_PROBE_VOLUMES];

// ---- Sampler units : what still takes one (11 of the 32 some drivers allow a fragment stage) ----
//   0-3   the material's textures (forward) or the G-buffer (deferred lighting)
//   4-5   the sky's irradiance and prefiltered environment
//   6     the reflection probe
//   7-9   the shadow maps : one array per kind of light, a light's map is a layer of it
//   10    the emission map (forward) or the G-buffer's depth (deferred lighting)
//   11    the occlusion map (forward) or the edge mask of the multisampled G-buffer (deferred lighting, SHARD_GBUFFER_SPLIT)
//   15    the G-buffer's occlusion and clear coat (deferred lighting)

#define MAX_REFLECTION_PROBES 4
layout(binding = 6) uniform samplerCube rp_prefilter0;
layout(binding = 12) uniform samplerCube rp_prefilter1;
layout(binding = 13) uniform samplerCube rp_prefilter2;
layout(binding = 14) uniform samplerCube rp_prefilter3;
uniform int rp_count;
uniform vec3 rp_center[MAX_REFLECTION_PROBES];
uniform vec3 rp_halfExtent[MAX_REFLECTION_PROBES];
uniform int rp_shape[MAX_REFLECTION_PROBES];
uniform vec3 rp_params[MAX_REFLECTION_PROBES];

uniform bool ddgi_enabled;
uniform int  ddgi_volumeCount;
uniform vec3 ddgi_gridOrigin[MAX_PROBE_VOLUMES];
uniform vec3 ddgi_gridSpacing[MAX_PROBE_VOLUMES];
uniform vec3 ddgi_probeCounts[MAX_PROBE_VOLUMES];
uniform int  ddgi_tileSize[MAX_PROBE_VOLUMES];
uniform int  ddgi_atlasProbesPerRow[MAX_PROBE_VOLUMES];
uniform int  ddgi_atlasSize[MAX_PROBE_VOLUMES];

// One named SSBO block per volume (14, 15) because GLSL 4.3 cannot portably put an unsized array in an arrayed block. .w = active flag, .xyz = relocation offset.
layout(std430, binding = 14) readonly buffer DDGIProbeState0 { vec4 ddgi_probeState0[]; };
layout(std430, binding = 15) readonly buffer DDGIProbeState1 { vec4 ddgi_probeState1[]; };

vec4 DDGI_ProbeState(int v, int probeIndex) {
    if (v == 0) return ddgi_probeState0[probeIndex];
    return ddgi_probeState1[probeIndex];
}

// Layers: sun k cascade c is layer k * dirCascadeCount + c of the first array, spot s is layer s of the second, point p is cube p of the third.
layout(binding = 7) uniform sampler2DArray dirShadowMapArray;
layout(binding = 8) uniform sampler2DArray spotShadowMapArray;
layout(binding = 9) uniform samplerCubeArray pointShadowMapArray;

#ifdef SHARD_DEFERRED_LIGHTING
layout(binding = 10) uniform GBUFFER_SAMPLER gDepthTex;
#else
layout(binding = 10) // @group Emissive
uniform sampler2D emissiveMap;
// @group
#endif

const float PI = 3.141592653589793;

// The deferred lighting has a program for what the scene draws (Renderer::LightingFeatures) : what a program cannot do is left out of it at compile time.
// A smaller one runs much faster, registers being what this shader is short of. Without the define, as in the forward pass, everything is there.
#ifdef SHARD_LIGHTING_FEATURES
const bool kLocalLights = (SHARD_LIGHTING_FEATURES & 1) != 0;        // point, spot and area lights
const bool kSurfaceExtras = (SHARD_LIGHTING_FEATURES & 2) != 0;      // subsurface scattering, clear coat, translucency
const bool kSceneReflections = (SHARD_LIGHTING_FEATURES & 4) != 0;   // probe volumes, radiance cascades, reflection probes, screen reflections
const bool kSoftSun = (SHARD_LIGHTING_FEATURES & 8) != 0;            // a sun with a size : shadows that widen away from what casts them
// no debug view either
#define viewMode 0
#define excludedLightingTerms 0
#else
const bool kLocalLights = true;
const bool kSurfaceExtras = true;
const bool kSceneReflections = true;
const bool kSoftSun = true;
#endif
float diffuseShare = 1.0;
#include "../common/pbr_direct.glsl"
#include "../common/area_light.glsl"
uniform uvec2 brdfLutHandle;
uniform float metallic;
uniform float roughness;
uniform vec3 ambientColor;
uniform float skyIntensity;

// glTF-style emissiveMap.rgb * emissive. Default map is white, so a map alone shows nothing. Reset to 0 before every draw by GLRendererAPI::BindLevelState or it leaks between materials.
// @group Emissive
uniform vec3 emissive;
// @group

uniform bool ssaoEnabled;
uniform float ssaoIntensity;
uniform uvec2 ssaoTextureHandle;

uniform int noiseFrame;
uniform vec3 contactDirection;

float materialAO = 1.0;
float coatAmount = 0.0;
bool foliageCheap = false;         // foliage instances (grass) : no specular from the environment, reflection probes or SSR
float translucencyAmount = 0.0;     // thin leaves : the share of the light on the back that comes through
float sssAmount = 0.0;              // subsurface scattering : 0 for a surface that does not scatter
vec3 sssTint = vec3(1.0);           // its colour, brightest channel 1
vec3 sssWrap = vec3(0.0);           // per channel, how far past the terminator the diffuse light reaches
float sssLightVisibility = 1.0;     // the shadow of the light being summed, looked up from the other side of the surface when the light is behind it (what comes through a thin surface : subsurface and translucency)
float sssRadius = 0.01;             // meters, the unit of the thickness the shadow map measures
float sssShadowThickness = -1.0;    // meters between the first occluder the light meets and this point, 0 where the light reaches it, below 0 where no shadow map says
float sssDepth = 0.0;               // thickness over radius : the optical depth the light crosses to come out of the back
#ifdef SHARD_DEFERRED_LIGHTING
// The screen-space blur runs after : the alpha of a subsurface pixel tells it which part of the colour is diffuse light, the only part it blurs
uniform bool sssSplit;
float sssSharpLight = 0.0;          // luminance of the direct highlights
const vec3 kSssLuma = vec3(0.2126, 0.7152, 0.0722);
#endif
float coatRoughness = 0.1;
vec3 coatN;

// G-buffer : rgb is the amount times the tint (the amount is its brightest channel), a is the optical depth over 8.
vec4 EncodeSubsurface() {
    return vec4(sssAmount * sssTint, clamp(sssDepth / 8.0, 0.0, 1.0));
}

// 5 bits next to the three flags of the G-buffer's albedo alpha : 1 mm to 1 m on a log scale.
float EncodeSubsurfaceRadius() {
    return sssAmount > 0.0 ? clamp(floor(log2(sssRadius / 0.001) * 3.1 + 0.5), 0.0, 31.0) : 0.0;
}

float DecodeSubsurfaceRadius(int code) {
    return 0.001 * exp2(float(code) / 3.1);
}

void DecodeSubsurface(vec4 encoded) {
    sssAmount = max(encoded.r, max(encoded.g, encoded.b));
    if (sssAmount <= 0.002) {
        sssAmount = 0.0;
        return;
    }
    sssTint = encoded.rgb / sssAmount;
    sssWrap = 0.5 * encoded.rgb;
    sssDepth = encoded.a * 8.0;
}

#ifndef SHARD_DEFERRED_LIGHTING
void SetupSubsurface(vec2 uv) {
    sssAmount = 0.0;
    sssWrap = vec3(0.0);
    sssDepth = 0.0;
    if (subsurface <= 0.0)
        return;

    vec4 map = texture(subsurfaceMap, uv);
    float radius = max(subsurfaceRadius, 1e-4);
    // A radius under a centimeter spreads the light too little to show, so it weighs less.
    float amount = clamp(subsurface, 0.0, 1.0) * map.a * (1.0 - exp(-radius * 100.0));
    if (amount <= 0.002)
        return;

    vec3 c = max(subsurfaceColor * map.rgb, vec3(1e-3));
    sssTint = c / max(max(c.r, c.g), c.b);
    sssAmount = amount;
    sssRadius = radius;
    sssWrap = 0.5 * amount * sssTint;
    sssDepth = clamp(thickness * texture(thicknessMap, uv).r / radius, 0.0, 8.0);
}
#endif

float CoatFresnel(float cosTheta) {
    return 0.04 + 0.96 * pow(1.0 - clamp(cosTheta, 0.0, 1.0), 5.0);
}

// One read of the occlusion texture a fragment, however many times the lighting asks for it : a bindless read costs more than it looks
vec2 screenOcclusion = vec2(1.0);
bool screenOcclusionLoaded = false;
vec2 SampleScreenOcclusion() {
    if (!screenOcclusionLoaded) {
        screenOcclusionLoaded = true;
        screenOcclusion = texture(sampler2D(ssaoTextureHandle), gl_FragCoord.xy / vec2(textureSize(sampler2D(ssaoTextureHandle), 0))).rg;
    }
    return screenOcclusion;
}

float ContactVisibility(vec3 L) {
    if (ignoreShadows || !ssaoEnabled || ssaoTextureHandle == uvec2(0) || dot(contactDirection, L) < 0.999)
        return 1.0;
    return SampleScreenOcclusion().g;
}

float Occlusion(bool screenSpace) {
    if (!screenSpace || !ssaoEnabled || ssaoTextureHandle == uvec2(0))
        return materialAO;

    // Build sampler2D(handle) at the read, never store it in a variable. The Vulkan build (shaderc) turns it into a bindless array read.
    float ao = SampleScreenOcclusion().r;
    return min(materialAO, clamp(mix(1.0, ao, ssaoIntensity), 0.0, 1.0));
}

float SpecularOcclusion(float NdotV, float roughnessValue, bool screenSpace) {
    float ao = Occlusion(screenSpace);
    if (ao >= 1.0)
        return 1.0;
    return clamp(pow(NdotV + ao, exp2(-16.0 * roughnessValue - 1.0)) - 1.0 + ao, 0.0, 1.0);
}

vec3 OccludeDiffuse(vec3 ambient, vec3 albedoColor, bool screenSpace) {
    float ao = Occlusion(screenSpace);
    if (ao >= 1.0)
        return ambient;

    // Light bounces inside the crevice, more on bright surfaces (Jimenez et al. 2016).
    vec3 a = 2.0404 * albedoColor - 0.3324;
    vec3 b = -4.7951 * albedoColor + 0.6417;
    vec3 c = 2.7552 * albedoColor + 0.6903;
    vec3 occluded = max(vec3(ao), ((ao * a + b) * ao + c) * ao);
    // The light that scatters inside the surface comes back out of the crevices.
    return ambient * mix(occluded, vec3(1.0), clamp(sssWrap * 1.5, 0.0, 1.0));
}

// @group SSR
uniform bool ssrEnabled;
uniform float ssrIntensity;
uniform float ssrMaxRoughness;
uniform float ssrRoughnessBlur;
uniform float ssrMaxLod;
uniform uvec2 ssrHitHandle;
uniform uvec2 ssrColorHandle;
uniform bool ssrResolved;
// @group

vec4 SampleSSR(float roughnessValue)
{
    if (!ssrEnabled || ssrHitHandle == uvec2(0) || ssrColorHandle == uvec2(0))
        return vec4(0.0);

    float roughnessFade = 1.0 - smoothstep(0.6 * ssrMaxRoughness, ssrMaxRoughness, roughnessValue);
    if (roughnessFade <= 0.0)
        return vec4(0.0);

    vec4 hit = textureLod(sampler2D(ssrHitHandle), gl_FragCoord.xy / vec2(textureSize(sampler2D(ssrHitHandle), 0)), 0.0);
    if (hit.w <= 0.0)
        return vec4(0.0);

    if (ssrResolved)
    {
        if (hit.a <= 0.001)
            return vec4(0.0);
        return vec4(hit.rgb / hit.a, hit.a * roughnessFade * clamp(ssrIntensity, 0.0, 1.0));
    }

    float lobePixels = 2.0 * hit.z * roughnessValue * roughnessValue * ssrRoughnessBlur;
    float lod = clamp(log2(max(lobePixels, 1.0)), 0.0, ssrMaxLod);

    vec3 color = textureLod(sampler2D(ssrColorHandle), hit.xy, lod).rgb;
    return vec4(color, hit.w * roughnessFade * clamp(ssrIntensity, 0.0, 1.0));
}

vec3 sampleOffsetDirections[20] = vec3[]
(
   vec3( 1,  1,  1), vec3( 1, -1,  1), vec3(-1, -1,  1), vec3(-1,  1,  1), 
   vec3( 1,  1, -1), vec3( 1, -1, -1), vec3(-1, -1, -1), vec3(-1,  1, -1),
   vec3( 1,  1,  0), vec3( 1, -1,  0), vec3(-1, -1,  0), vec3(-1,  1,  0),
   vec3( 1,  0,  1), vec3(-1,  0,  1), vec3( 1,  0, -1), vec3(-1,  0, -1),
   vec3( 0,  1,  1), vec3( 0, -1,  1), vec3( 0, -1, -1), vec3( 0,  1, -1)
);

#ifdef SHARD_DEFERRED_LIGHTING
bool useEnvReflections;
#else
uniform bool useEnvReflections;
#endif

uniform bool outputDisplayColors;

uniform bool lightmapEnabled;
// The world's GI model ignores the lightmaps (off, or a model that does not use them) : false when the uniform is never set
// @group RC
uniform bool gi_disableLightmap;
// @group
uniform uvec2 lightmapHandle;
uniform vec4 lightmapScaleOffset;
uniform bool lightmapTiled;
uniform uvec2 lightmapHandle1;
uniform uvec2 lightmapHandle2;
uniform uvec2 lightmapHandle3;

vec3 SampleLightmap(vec2 uv)
{
    if (!lightmapTiled)
        return textureLod(sampler2D(lightmapHandle), uv * lightmapScaleOffset.xy + lightmapScaleOffset.zw, 0.0).rgb;

    vec2 tile = clamp(floor(uv * 2.0), 0.0, 1.0);
    vec2 pageUV = (uv * 2.0 - tile) * lightmapScaleOffset.xy + lightmapScaleOffset.zw;
    if (tile.y < 0.5)
    {
        if (tile.x < 0.5)
            return textureLod(sampler2D(lightmapHandle), pageUV, 0.0).rgb;
        return textureLod(sampler2D(lightmapHandle1), pageUV, 0.0).rgb;
    }
    if (tile.x < 0.5)
        return textureLod(sampler2D(lightmapHandle2), pageUV, 0.0).rgb;
    return textureLod(sampler2D(lightmapHandle3), pageUV, 0.0).rgb;
}

float ShadowRangeWeight() {
    if (shadowDistance <= 0.0)
        return 1.0;
    float depth = abs((viewMatrix * vec4(worldPos, 1.0)).z);
    return 1.0 - smoothstep(0.9 * shadowDistance, shadowDistance, depth);
}

int selectCascade(int lightIndex){
    vec4 viewPos = viewMatrix * vec4(worldPos, 1.0);
    float depth = abs(viewPos.z);

    int base = lightIndex * dirCascadeCount;

    for (int i = 0; i < dirCascadeCount; ++i) {
        if (depth < dirCascadeSplits[base + i])
            return base + i;
    }

    return base + dirCascadeCount - 1;
}

float DirShadowTap(vec2 uv, int layer, float compareDepth) {
    vec2 mapSize = vec2(textureSize(dirShadowMapArray, 0).xy);
    vec2 f = fract(uv * mapSize - 0.5);
    vec4 lit = step(vec4(compareDepth), textureGather(dirShadowMapArray, vec3(uv, float(layer))));
    return mix(mix(lit.w, lit.z, f.x), mix(lit.x, lit.y, f.x), f.y);
}

// The box of (2r+1) x (2r+1) bilinear taps one texel apart weighs a footprint of (2r+2) x (2r+2) texels, its border by the position inside the texel :
// (r+1)^2 gathers give the same as (2r+1)^2 taps, and every texel is compared with the surface at its own place.
float DirShadowBox(vec2 uv, int layer, int radius, vec2 mapSize, vec2 depthSlope, float compareDepth) {
    vec2 texel = uv * mapSize - 0.5;
    vec2 base = floor(texel);
    vec2 f = texel - base;
    vec2 texelSize = 1.0 / mapSize;

    float visibility = 0.0;
    for (int y = 0; y <= radius; ++y) {
        vec2 wy = vec2(y == 0 ? 1.0 - f.y : 1.0, y == radius ? f.y : 1.0);
        for (int x = 0; x <= radius; ++x) {
            vec2 wx = vec2(x == 0 ? 1.0 - f.x : 1.0, x == radius ? f.x : 1.0);
            vec2 first = base + vec2(2 * x - radius, 2 * y - radius);
            vec4 depths = textureGather(dirShadowMapArray, vec3((first + 1.0) * texelSize, float(layer)));
            vec2 lo = (first + 0.5) * texelSize - uv;
            vec2 hi = lo + texelSize;
            vec4 surface = compareDepth + vec4(dot(depthSlope, vec2(lo.x, hi.y)), dot(depthSlope, hi), dot(depthSlope, vec2(hi.x, lo.y)), dot(depthSlope, lo));
            visibility += dot(step(surface, depths), vec4(wx.x * wy.y, wx.y * wy.y, wx.y * wy.x, wx.x * wy.x));
        }
    }

    float width = float(2 * radius + 1);
    return visibility / (width * width);
}

vec2 VogelDisk(int i, int count, float rotation) {
    float r = sqrt((float(i) + 0.5) / float(count));
    float theta = float(i) * 2.39996323 + rotation;
    return r * vec2(cos(theta), sin(theta));
}

// worldNormal must be the geometric normal. A normal-mapped one makes the bias flicker per texel of the cloth.
float ShadowCalculationDir(int cascade, mat4 lightSpaceMatrix, vec3 lightDir, vec3 worldPos, vec3 worldNormal, float sourceAngle){
    mat3 M = mat3(lightSpaceMatrix);
    float scaleX = length(vec3(M[0][0], M[1][0], M[2][0]));
    float scaleZ = length(vec3(M[0][2], M[1][2], M[2][2]));
    vec2 mapSize = vec2(textureSize(dirShadowMapArray, 0).xy);
    float texelWorld = 2.0 / (scaleX * mapSize.x);
    float zPerWorld = scaleZ;   // a shadow map stores the NDC z

    vec3 n = normalize(worldNormal);
    float NdotL = dot(n, lightDir);
    if (NdotL < 0.0) { n = -n; NdotL = -NdotL; }
    float sinTheta = sqrt(max(1.0 - NdotL * NdotL, 0.0));

    vec3 biasedPos = worldPos + n * (texelWorld * dirShadowNormalBias * sinTheta);

    vec4 fragLS = lightSpaceMatrix * vec4(biasedPos, 1.0);
    vec3 proj = fragLS.xyz / fragLS.w;

    proj.xy = proj.xy * 0.5 + 0.5;

    if (proj.x < 0.0 || proj.x > 1.0 ||
        proj.y < 0.0 || proj.y > 1.0 ||
        proj.z > 1.0)
        return 1.0;

    // Receiver-plane bias: each PCF tap is compared with the surface depth at that tap. A constant bias gives acne or detached shadows on slants. Slope comes from M^-T n.
    // the cofactors are the inverse transposed up to a scale, which the ratios below do not see
    vec3 nLS = mat3(cross(M[1], M[2]), cross(M[2], M[0]), cross(M[0], M[1])) * n;
    vec2 depthSlope = vec2(0.0);
    if (abs(nLS.z) > 1e-4)
        // Depth per unit of uv : uv is half the NDC xy, the depth is the NDC z
        depthSlope = clamp(-2.0 * nLS.xy / nLS.z, vec2(-8.0), vec2(8.0)) * dirShadowSlopeBias;

    float constBias = texelWorld * dirShadowDepthBias * zPerWorld;

    vec2 texelSize = 1.0 / mapSize;

    float visibility = 0.0;

    // PCSS: the penumbra widens with the distance to the occluder, from the angular radius of the sun.
    if (kSoftSun && sourceAngle > 0.0) {
        float uvPerWorld = 0.5 * scaleX;
        float slope = tan(radians(min(sourceAngle, 20.0)));
        float noise = fract(52.9829189 * fract(dot(gl_FragCoord.xy + 5.588238 * float(noiseFrame), vec2(0.06711056, 0.00583715))));
        float rotation = noise * 6.2831853;

        float searchRadius = clamp(slope * 10.0 * uvPerWorld, 2.0 * texelSize.x, 48.0 * texelSize.x);
        float blockerSum = 0.0;
        int blockers = 0;
        for (int i = 0; i < 16; ++i) {
            vec2 offset = VogelDisk(i, 16, rotation) * searchRadius;
            float planeDepth = dot(depthSlope, offset);
            float d = textureLod(dirShadowMapArray, vec3(proj.xy + offset, float(cascade)), 0.0).r - planeDepth;
            if (d < proj.z - constBias) {
                blockerSum += d;
                blockers++;
            }
        }
        if (blockers == 0)
            return 1.0;

        float blockerDistance = max(proj.z - blockerSum / float(blockers), 0.0) / zPerWorld;
        float filterRadius = clamp(slope * blockerDistance * uvPerWorld, texelSize.x * dirShadowFilterSpread, 48.0 * texelSize.x);
        for (int i = 0; i < 24; ++i) {
            vec2 offset = VogelDisk(i, 24, rotation) * filterRadius;
            visibility += DirShadowTap(proj.xy + offset, cascade, proj.z + dot(depthSlope, offset) - constBias);
        }
        return visibility / 24.0;
    }

    int radius = clamp(dirShadowFilterRadius, 0, foliageCheap ? 1 : 4);
    if (dirShadowFilterSpread == 1.0)
        return DirShadowBox(proj.xy, cascade, radius, mapSize, depthSlope, proj.z - constBias);

    for (int x = -radius; x <= radius; ++x) {
        for (int y = -radius; y <= radius; ++y) {
            vec2 offset = vec2(x, y) * texelSize * dirShadowFilterSpread;
            float planeDepth = dot(depthSlope, offset);
            visibility += DirShadowTap(proj.xy + offset, cascade, proj.z + planeDepth - constBias);
        }
    }

    float taps = float(2 * radius + 1);
    return visibility / (taps * taps);
}

float SpotShadowTap(vec2 uv, int slot, float compareDepth) {
    vec2 mapSize = vec2(textureSize(spotShadowMapArray, 0).xy);
    vec2 f = fract(uv * mapSize - 0.5);
    vec4 lit = step(vec4(compareDepth), textureGather(spotShadowMapArray, vec3(uv, float(slot))));
    return mix(mix(lit.w, lit.z, f.x), mix(lit.x, lit.y, f.x), f.y);
}

float ShadowCalculationSpot(int slot, vec3 lightDir, mat4 lightSpaceMatrix, vec3 worldNormal) {
    vec4 fragPosLightSpace = lightSpaceMatrix * vec4(worldPos, 1.0);
    vec3 projCoords = fragPosLightSpace.xyz / fragPosLightSpace.w;
    projCoords.xy = projCoords.xy * 0.5 + 0.5;

    if (projCoords.x < 0.0 || projCoords.x > 1.0 ||
        projCoords.y < 0.0 || projCoords.y > 1.0 ||
        projCoords.z > 1.0 || projCoords.z < 0.0)
        return 1.0;

    float bias = max(spotShadowDepthBias * (1.0 - dot(normalize(worldNormal), lightDir)), spotShadowMinDepthBias);

    float shadow = 0.0;
    vec2 texelSize = 1.0 / vec2(textureSize(spotShadowMapArray, 0).xy);

    int radius = clamp(spotShadowFilterRadius, 0, 4);
    for (int x = -radius; x <= radius; ++x) {
        for (int y = -radius; y <= radius; ++y) {
            shadow += SpotShadowTap(projCoords.xy + vec2(x, y) * texelSize * spotShadowFilterSpread, slot, projCoords.z - bias);
        }
    }

    float taps = float(2 * radius + 1);
    return shadow / (taps * taps);
}

// Must match the flattening in cluster_build.comp and cluster_light_cull.comp: x + y*gridWidth + z*gridWidth*gridHeight.
uint GetClusterIndex(vec3 fragWorldPos){
    vec4 viewPosForCluster = viewMatrix * vec4(fragWorldPos, 1.0);
    float viewZ = max(-viewPosForCluster.z, 1e-4);

    uint zSlice = uint(clamp(log2(viewZ) * clusterScaleZ + clusterBiasZ, 0.0, float(CLUSTER_Z_SLICES - 1)));

    uvec2 tileXY = uvec2(gl_FragCoord.xy) / uint(CLUSTER_TILE_PX);
    tileXY = min(tileXY, clusterGridSizeXY - uvec2(1, 1));

    return tileXY.x + tileXY.y * clusterGridSizeXY.x + zSlice * (clusterGridSizeXY.x * clusterGridSizeXY.y);
}

float ShadowCalculationPoint(int index,vec3 lightPos,vec3 fragPos,float farPlane,vec3 worldNormal){
    vec3 n = normalize(worldNormal);
    if (dot(n, lightPos - fragPos) < 0.0)
        n = -n;
    float texelWorld = 2.0 * length(fragPos - lightPos) / float(textureSize(pointShadowMapArray, 0).x);
    vec3 fragToLight = fragPos + n * (2.0 * texelWorld) - lightPos;
    float currentDepth = length(fragToLight);

    float shadow = 0.0;
    float bias   = pointShadowDepthBias;
    int samples  = clamp(pointShadowFilterSamples, 1, 20);
    float viewDistance = length(camPos - fragPos);
    float diskRadius = pointShadowFilterRadius;
    for(int i = 0; i < samples; ++i)
    {
        vec3 tapOffset = samples > 1 ? sampleOffsetDirections[i] * diskRadius : vec3(0.0);
        vec3 tapDir = fragToLight + tapOffset;
        float closestDepth = texture(pointShadowMapArray, vec4(tapDir, index)).r;
        closestDepth *= farPlane;
        // Depth of the receiver's plane along this tap : comparing every tap to the centre's depth self-shadows slanted surfaces.
        float facing = dot(normalize(tapDir), n);
        float planeDepth = facing < -1e-3 ? dot(fragToLight, n) / facing : currentDepth;
        float receiverDepth = clamp(planeDepth, currentDepth - 4.0 * diskRadius, currentDepth + 4.0 * diskRadius);
        if(receiverDepth - bias > closestDepth)
            shadow += 1.0;
    }
    shadow /= float(samples);

    return 1.0 - shadow;
}

// How far the light travels inside what shadows the point, in meters : the distance between the first surface the light meets and the point. The four texels around the
// point are weighed by where it falls between them (one gather), so the thickness has no steps of one shadow texel.
vec4 ShadowGatherWeights(vec2 uv, vec2 mapSize) {
    vec2 f = fract(uv * mapSize - 0.5);
    return vec4((1.0 - f.x) * f.y, f.x * f.y, f.x * (1.0 - f.y), (1.0 - f.x) * (1.0 - f.y));    // the order of textureGather
}

float ShadowThicknessDir(int cascade, mat4 lightSpaceMatrix, vec3 pos) {
    mat3 M = mat3(lightSpaceMatrix);
    float scaleX = length(vec3(M[0][0], M[1][0], M[2][0]));
    float scaleZ = length(vec3(M[0][2], M[1][2], M[2][2]));
    vec2 mapSize = vec2(textureSize(dirShadowMapArray, 0).xy);
    float texelWorld = 2.0 / (scaleX * mapSize.x);

    vec4 fragLS = lightSpaceMatrix * vec4(pos, 1.0);
    vec3 proj = fragLS.xyz / fragLS.w;
    proj.xy = proj.xy * 0.5 + 0.5;
    if (proj.x < 0.0 || proj.x > 1.0 || proj.y < 0.0 || proj.y > 1.0 || proj.z > 1.0)
        return -1.0;

    vec4 closest = textureGather(dirShadowMapArray, vec3(proj.xy, float(cascade)));
    vec4 thickness = max((proj.z - closest) / max(scaleZ, 1e-6) - 2.0 * texelWorld, vec4(0.0));
    return dot(thickness, ShadowGatherWeights(proj.xy, mapSize));
}

float ShadowThicknessSpot(int slot, mat4 lightSpaceMatrix, vec3 lightPos, vec3 pos) {
    vec4 fragLS = lightSpaceMatrix * vec4(pos, 1.0);
    vec3 proj = fragLS.xyz / fragLS.w;
    proj.xy = proj.xy * 0.5 + 0.5;
    if (proj.x < 0.0 || proj.x > 1.0 || proj.y < 0.0 || proj.y > 1.0 || proj.z > 1.0 || proj.z < 0.0)
        return -1.0;

    // A perspective shadow map stores z = b / w - a, w the distance along the axis of the light : a and b come from two rows of the matrix
    mat4 m = lightSpaceMatrix;
    vec3 axis = vec3(m[0][3], m[1][3], m[2][3]);
    float a = -dot(vec3(m[0][2], m[1][2], m[2][2]), axis) / max(dot(axis, axis), 1e-8);
    float b = m[3][2] + a * m[3][3];

    vec4 closest = textureGather(spotShadowMapArray, vec3(proj.xy, float(slot)));
    // along the ray from the light, the occluder is at w(occluder) / w(point) of the way to the point
    vec4 occluderW = vec4(b) / (closest + a);
    float dist = length(pos - lightPos);
    vec4 thickness = max(dist * (1.0 - occluderW / fragLS.w) - 0.01 * dist, vec4(0.0));
    thickness = mix(thickness, vec4(0.0), greaterThanEqual(closest, vec4(proj.z)));
    return dot(thickness, ShadowGatherWeights(proj.xy, vec2(textureSize(spotShadowMapArray, 0).xy)));
}

float ShadowThicknessPoint(int index, vec3 lightPos, vec3 pos, float farPlane) {
    vec3 toPos = pos - lightPos;
    float dist = length(toPos);
    vec4 closest = textureGather(pointShadowMapArray, vec4(toPos, float(index))) * farPlane;
    float texelWorld = 2.0 * dist / float(textureSize(pointShadowMapArray, 0).x);
    return dot(max(vec4(dist - 2.0 * texelWorld) - closest, vec4(0.0)), vec4(0.25));     // not the depth bias of the shadows : it is as thick as an ear
}

vec3 IBL_Diffuse(vec3 N, vec3 albedo, float metallic) {
    vec3 kS = mix(vec3(0.04), albedo, metallic);
    vec3 kD = (1.0 - kS) * (1.0 - metallic);

    vec3 irradiance = texture(ibl_irradianceMap, N).rgb * skyIntensity;
    return irradiance * albedo * kD;
}

#include "../common/octahedral.glsl"
#include "../common/ddgi_atlas.glsl"
#include "../common/ddgi_visibility.glsl"

// Constant volume index, so every handle is uniform. textureLod 0 because the atlases have no mips and the select is non-uniform control flow.
vec3 DDGI_SampleIrradianceAtlas(int v, vec2 uv) {
    vec3 value = vec3(0.0);
    for (int i = 0; i < MAX_PROBE_VOLUMES; i++)
        if (i == v)
            value = textureLod(sampler2D(ddgi_irradianceAtlasHandle[i]), uv, 0.0).rgb;
    return value;
}
vec2 DDGI_SampleDistanceAtlas(int v, vec2 uv) {
    vec2 value = vec2(0.0);
    for (int i = 0; i < MAX_PROBE_VOLUMES; i++)
        if (i == v)
            value = textureLod(sampler2D(ddgi_distanceAtlasHandle[i]), uv, 0.0).rg;
    return value;
}

vec3 DDGI_SampleProbe(int v, int probeIndex, vec3 N) {
    vec2 uv = DDGI_AtlasUV(probeIndex, N, ddgi_tileSize[v], ddgi_atlasProbesPerRow[v], ddgi_atlasSize[v]);
    return DDGI_SampleIrradianceAtlas(v, uv);
}

vec2 DDGI_SampleDistance(int v, int probeIndex, vec3 dir) {
    vec2 uv = DDGI_AtlasUV(probeIndex, dir, ddgi_tileSize[v], ddgi_atlasProbesPerRow[v], ddgi_atlasSize[v]);
    return DDGI_SampleDistanceAtlas(v, uv);
}

// Box is the volume's full halfExtent, not the probe lattice AABB. The lattice is inset by half a cell, so testing it rejected walls, floor and ceiling (no GI there).
int DDGI_PickVolume(vec3 p) {
    int best = -1;
    float bestCell = 1e30;
    for (int v = 0; v < ddgi_volumeCount; v++) {
        vec3 gmin = ddgi_gridOrigin[v] - ddgi_gridSpacing[v] * 0.5;
        vec3 gmax = ddgi_gridOrigin[v] + ddgi_gridSpacing[v] * (max(ddgi_probeCounts[v] - 1.0, vec3(0.0)) + 0.5);
        if (all(greaterThanEqual(p, gmin)) && all(lessThanEqual(p, gmax))) {
            float cell = ddgi_gridSpacing[v].x * ddgi_gridSpacing[v].y * ddgi_gridSpacing[v].z;
            if (cell < bestCell) { bestCell = cell; best = v; }
        }
    }
    return best;
}

void DDGI_SampleVolume(int v, vec3 worldPos, vec3 N, vec3 specDir, out vec3 outDiffuse, out vec3 outSpecular) {
    vec3 biasedPos = worldPos + N * (0.25 * min(min(ddgi_gridSpacing[v].x, ddgi_gridSpacing[v].y), ddgi_gridSpacing[v].z));

    vec3 gridPos = (biasedPos - ddgi_gridOrigin[v]) / max(ddgi_gridSpacing[v], vec3(1e-4));

    // Quadratic B-spline over 3x3x3 probes around the nearest node. Trilinear is only C0 (creases), smoothstep easing gives plateaus. Weights (0.5(.5-d)^2, .75-d^2, 0.5(.5+d)^2).
    vec3 nearest = floor(gridPos + 0.5);
    vec3 d = gridPos - nearest;
    vec3 tapWeights[3] = vec3[](0.5 * (0.5 - d) * (0.5 - d), 0.75 - d * d, 0.5 * (0.5 + d) * (0.5 + d));

    vec3 maxCoord = max(ddgi_probeCounts[v] - 1.0, 0.0);
    int rowStride = int(ddgi_probeCounts[v].x);
    int layerStride = int(ddgi_probeCounts[v].x) * int(ddgi_probeCounts[v].y);

    vec3 irradiance = vec3(0.0);
    vec3 specRadiance = vec3(0.0);
    float totalWeight = 0.0;

    for (int i = 0; i < 27; i++) {
        ivec3 tap = ivec3(i % 3, (i / 3) % 3, i / 9);
        float kernelWeight = tapWeights[tap.x].x * tapWeights[tap.y].y * tapWeights[tap.z].z;
        // Outermost taps weigh a fraction of a percent. Skipping them (rest renormalized) is under one 8-bit level (PSNR 67 dB on Sponza) and about 20% faster.
        if (kernelWeight < DDGI_MIN_TAP_WEIGHT)
            continue;

        vec3 probeCoord = clamp(nearest + vec3(tap - 1), vec3(0.0), maxCoord);
        int probeIndex = int(probeCoord.x) + int(probeCoord.y) * rowStride + int(probeCoord.z) * layerStride;

        vec4 state = DDGI_ProbeState(v, probeIndex);
        if (state.w <= 0.0)
            continue;

        vec3 probeWorldPos = ddgi_gridOrigin[v] + probeCoord * ddgi_gridSpacing[v] + state.xyz;
        vec3 toPoint = biasedPos - probeWorldPos;
        float distToPoint = length(toPoint);
        vec3 dirToPoint = toPoint / max(distToPoint, 1e-5);

        float visWeight = DDGI_VisibilityWeight(DDGI_SampleDistance(v, probeIndex, dirToPoint), distToPoint);

        // Smooth back-face weight, measured from the unbiased point. Do not fade taps behind an embedded probe instead: that flips as the point crosses the probe's plane and shows a hard seam. Size the volume to fit the room.
        vec3 toProbe = probeWorldPos - worldPos;
        float facing = dot(toProbe, N) / max(length(toProbe), 1e-5);
        float backfaceWeight = (facing * 0.5 + 0.5) * (facing * 0.5 + 0.5);

        float weight = kernelWeight * visWeight * backfaceWeight;
        if (weight <= 0.0)
            continue;

        irradiance   += DDGI_SampleProbe(v, probeIndex, N) * weight;
        specRadiance += DDGI_SampleProbe(v, probeIndex, specDir) * weight;
        totalWeight += weight;
    }

    if (totalWeight > 0.0) {
        irradiance /= totalWeight;
        specRadiance /= totalWeight;
    }

    outDiffuse = irradiance;
    outSpecular = specRadiance;
}

vec3 DDGI_Diffuse(vec3 irradiance, vec3 albedo, float metallic) {
    vec3 kS = mix(vec3(0.04), albedo, metallic);
    vec3 kD = (1.0 - kS) * (1.0 - metallic);

    return irradiance * albedo * kD;
}

vec3 EnvSpecular(vec3 F0, float roughness, float NdotV) {
    vec2 AB;
    if (brdfLutHandle != uvec2(0)) {
        AB = textureLod(sampler2D(brdfLutHandle), clamp(vec2(NdotV, roughness), vec2(0.002), vec2(0.998)), 0.0).rg;
    } else {
        const vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022);
        const vec4 c1 = vec4(1.0, 0.0425, 1.04, -0.04);
        vec4 r = roughness * c0 + c1;
        float a004 = min(r.x * r.x, exp2(-9.28 * NdotV)) * r.x + r.y;
        AB = vec2(-1.04, 1.04) * a004 + r.zw;
        AB *= GGXDirectionalAlbedo(NdotV, roughness) / max(AB.x + AB.y, 1e-3);
    }
    return (F0 * AB.x + AB.y) * EnergyCompensation(F0, AB.x + AB.y);
}


vec3 DDGI_SpecularDirection(vec3 N, vec3 V, float roughness) {
    vec3 R = reflect(-V, N);
    vec3 dir = mix(R, N, roughness * roughness);
    // R and N antiparallel gives a zero-length blend, normalizing it is NaN. Fall back to N.
    float len = length(dir);
    return len > 1e-4 ? dir / len : N;
}

vec3 DDGI_Specular(vec3 radiance, vec3 N, vec3 V, vec3 albedo, float metallic, float roughness) {
    vec3 F0 = mix(vec3(0.04), albedo, metallic);
    return radiance * EnvSpecular(F0, roughness, max(dot(N, V), 0.0));
}

vec3 LightmapSpecular(vec3 irradiance, vec3 N, vec3 V, vec3 albedo, float metallic, float roughness) {
    vec3 F0 = mix(vec3(0.04), albedo, metallic);
    return irradiance * EnvSpecular(F0, roughness, max(dot(N, V), 0.0));
}

float RP_Weight(int i, vec3 P) {
    vec3 halfExtent = rp_halfExtent[i];
    int shape = rp_shape[i];
    vec3 d = P - rp_center[i];
    vec3 inside = halfExtent - abs(d);
    float depth = min(inside.x, min(inside.y, inside.z));
    float minXZ = min(halfExtent.x, halfExtent.z);

    if (shape == 1) {
        depth = (1.0 - length(d / halfExtent)) * min(minXZ, halfExtent.y);
    } else if (shape == 2) {
        depth = min((1.0 - length(d.xz / halfExtent.xz)) * minXZ, inside.y);
    } else if (shape >= 3) {
        float narrow = 1.0 - (d.y + halfExtent.y) / (2.0 * halfExtent.y);
        float radial = shape == 3 ? length(d.xz / halfExtent.xz) : max(abs(d.x) / halfExtent.x, abs(d.z) / halfExtent.z);
        depth = min((narrow - radial) * minXZ, inside.y);
    }
    return clamp(depth / max(rp_params[i].y, 1e-3), 0.0, 1.0);
}

vec3 RP_BoxProject(int i, vec3 P, vec3 R) {
    if (rp_shape[i] == 1) {
        vec3 o = (P - rp_center[i]) / rp_halfExtent[i];
        vec3 r = R / rp_halfExtent[i];
        float a = dot(r, r);
        float b = dot(o, r);
        float disc = max(b * b - a * (dot(o, o) - 1.0), 0.0);
        float t = (-b + sqrt(disc)) / max(a, 1e-8);
        return normalize(P + R * max(t, 0.0) - rp_center[i]);
    }
    vec3 safeR = mix(R, vec3(1e-5), lessThan(abs(R), vec3(1e-5)));
    vec3 toMax = (rp_center[i] + rp_halfExtent[i] - P) / safeR;
    vec3 toMin = (rp_center[i] - rp_halfExtent[i] - P) / safeR;
    float t = min(min(max(toMax.x, toMin.x), max(toMax.y, toMin.y)), max(toMax.z, toMin.z));
    return normalize(P + R * max(t, 0.0) - rp_center[i]);
}

vec3 RP_Prefiltered(int i, vec3 dir, float lod) {
    if (i == 0) return textureLod(rp_prefilter0, dir, lod).rgb;
    if (i == 1) return textureLod(rp_prefilter1, dir, lod).rgb;
    if (i == 2) return textureLod(rp_prefilter2, dir, lod).rgb;
    return textureLod(rp_prefilter3, dir, lod).rgb;
}

// Probes come smallest first : each one takes what the smaller ones left.
vec3 RP_Specular(vec3 P, vec3 N, vec3 V, vec3 albedo, float metallic, float roughness, out float weight) {
    const float MAX_REFLECTION_LOD = 5.0;
    vec3 R = reflect(-V, N);
    vec3 radiance = vec3(0.0);
    weight = 0.0;

    for (int i = 0; i < rp_count && weight < 1.0; i++) {
        float share = RP_Weight(i, P) * (1.0 - weight);
        if (share <= 0.0)
            continue;

        vec3 dir = rp_params[i].z > 0.5 ? RP_BoxProject(i, P, R) : R;
        radiance += RP_Prefiltered(i, dir, roughness * MAX_REFLECTION_LOD) * rp_params[i].x * share;
        weight += share;
    }

    if (weight <= 0.0)
        return vec3(0.0);

    vec3 F0 = mix(vec3(0.04), albedo, metallic);
    return radiance / weight * EnvSpecular(F0, roughness, max(dot(N, V), 0.0));
}

vec3 IBL_Specular(vec3 N, vec3 V, vec3 albedo, float metallic, float roughness){
    vec3 R = reflect(-V, N);
    vec3 F0 = mix(vec3(0.04), albedo, metallic);

    float NdotV = max(dot(N, V), 0.0);

    const float MAX_REFLECTION_LOD = 5.0;
    vec3 prefilteredColor = textureLod(ibl_prefilteredEnvMap, R, roughness * MAX_REFLECTION_LOD).rgb * skyIntensity;

    return prefilteredColor * EnvSpecular(F0, roughness, NdotV);
}

vec3 ComputeLightDisney(Light light, vec3 L, vec3 V, vec3 N, vec3 baseColor, float roughness, float metallic, float visibility, float attenuation) {
    vec3 Nn = normalize(N);
    vec3 Ln = normalize(L);
    vec3 Vn = normalize(V);
    vec3 H = normalize(Vn + Ln);

    float NdotL = max(dot(Nn, Ln), 0.0);
    float NdotV = max(dot(Nn, Vn), 0.0);
    float NdotH = max(dot(Nn, H), 0.0);
    float VdotH = max(dot(Vn, H), 0.0);

    vec3 F0 = mix(vec3(0.04), baseColor, metallic);

    // Roughness 0 makes GGX 0/0 at the highlight (NaN, once hidden by an 8-bit clamp). Clamp to the lowest finite value.
    roughness = max(roughness, 0.045);
    float a = roughness * roughness;
    float a2 = a * a;
    float denom = (NdotH * NdotH) * (a2 - 1.0) + 1.0;
    float D = a2 / (PI * denom * denom);

    vec3 F = F0 + (1.0 - F0) * pow(clamp(1.0 - VdotH, 0.0, 1.0), 5.0);

    vec3 specular = D * VisibilitySmithGGX(NdotV, NdotL, roughness) * F * EnergyCompensation(F0, GGXDirectionalAlbedo(NdotV, roughness));

    vec3 kS = F;
    vec3 kD = vec3(1.0) - kS;
    kD *= 1.0 - metallic;
    vec3 diffuse = kD * baseColor / 3.14159265359 * diffuseShare;

    vec3 reflected = (diffuse + specular) * NdotL;

    vec3 wrapLight = vec3(0.0);
    vec3 transLight = vec3(0.0);
    if (kSurfaceExtras && sssAmount > 0.0) {
        // Diffusion : the light wraps past the terminator, the further for the channels that scatter the furthest (Filament's wrapped diffuse, normalised).
        vec3 wrapped = clamp((vec3(dot(Nn, Ln)) + sssWrap) / ((1.0 + sssWrap) * (1.0 + sssWrap)), 0.0, 1.0);
        // Past the terminator the shadow map only holds the object's own back : the wrapped light ignores it, up to where the surface faces the light.
        // Only near the terminator : further in, a shadow is a real occluder, and ignoring it would light it red.
        float relief = 1.0 - smoothstep(0.0, max(0.5 * max(sssWrap.r, max(sssWrap.g, sssWrap.b)), 1e-3), dot(Nn, Ln));
        wrapLight = diffuse * (wrapped - vec3(NdotL)) * (relief * (1.0 - visibility));
        reflected += diffuse * (wrapped - vec3(NdotL));

        // Light that comes through : tinted by the depth it crossed, the larger of the thickness the material says and the one the shadow map measures.
        if (sssDepth > 0.0 || sssShadowThickness >= 0.0) {
            float through = max(dot(-Nn, Ln), 0.0);
            float lobe = 0.5 + 0.5 * pow(max(dot(Vn, -Ln), 0.0), 3.0);
            float crossed = max(sssShadowThickness, 0.0) / max(sssRadius, 1e-4);
            float depth = max(sssDepth, crossed);
            vec3 passed = exp(-depth * (vec3(0.2) - log(max(sssTint, vec3(0.01)))));
            // From the shadow of the light to the thickness it measures, over a quarter of the radius : a switch at the first thickness draws an arc on a round object
            float gate = mix(sssLightVisibility, 1.0, smoothstep(0.0, 0.25, crossed));
            transLight += baseColor / PI * passed * (sssAmount * through * lobe * diffuseShare * gate);
        }
    }

    if (kSurfaceExtras && coatAmount > 0.0) {
        float coatNdotL = max(dot(coatN, Ln), 0.0);
        float coatNdotV = max(dot(coatN, Vn), 1e-4);
        float coatRough = max(coatRoughness, 0.045);
        float Fc = CoatFresnel(VdotH);
        float coat = DistributionGGX(coatN, H, coatRough) * VisibilitySmithGGX(coatNdotV, coatNdotL, coatRough) * Fc;
        reflected = reflected * (1.0 - coatAmount * Fc) + vec3(coatAmount * coat * coatNdotL);
    }

    if (kSurfaceExtras && translucencyAmount > 0.0) {
        // light from behind a thin surface, brighter when looking into it. Its own visibility : the one of the front is 0 for a light behind.
        float through = max(dot(-Nn, Ln), 0.0);
        float lobe = 0.6 + 0.4 * pow(max(dot(Vn, -Ln), 0.0), 4.0);
        transLight += baseColor / PI * (translucencyAmount * through * lobe * sssLightVisibility);
    }

#ifdef SHARD_DEFERRED_LIGHTING
    if (kSurfaceExtras && sssAmount > 0.0) {
        vec3 highlight = specular * NdotL;
        if (coatAmount > 0.0) {
            float coatNdotL = max(dot(coatN, Ln), 0.0);
            float Fc = CoatFresnel(VdotH);
            float coat = DistributionGGX(coatN, H, max(coatRoughness, 0.045)) * VisibilitySmithGGX(max(dot(coatN, Vn), 1e-4), coatNdotL, max(coatRoughness, 0.045)) * Fc;
            highlight = highlight * (1.0 - coatAmount * Fc) + vec3(coatAmount * coat * coatNdotL);
        }
        sssSharpLight += dot(highlight * light.color.xyz, kSssLuma) * (visibility * light.intensity * attenuation);
    }
#endif

    vec3 Lo = (reflected * visibility + wrapLight + transLight) * light.color.xyz * light.intensity * attenuation;

    return Lo;
}

// Narrow on purpose. At 0..0.3 it darkened every grazed surface, about a third of Sponza's direct light against the path tracer (scripts/compare_frames.py).
float TerminatorSoften(vec3 geoNormal, vec3 L){
    return smoothstep(0.0, 0.05, dot(normalize(geoNormal), L));
}

vec3 TerminatorNormal(vec3 geoNormal, vec3 mappedNormal, vec3 L){
    float t = smoothstep(0.0, 0.5, dot(normalize(geoNormal), L));
    return normalize(mix(normalize(geoNormal), mappedNormal, t));
}

float SkyVisibility(vec3 irradiance, vec3 direction) {
    float localLum = dot(irradiance, vec3(0.2126, 0.7152, 0.0722));
    float skyLum = dot(texture(ibl_irradianceMap, direction).rgb, vec3(0.2126, 0.7152, 0.0722)) * skyIntensity;
    float visibility = clamp(localLum / max(skyLum, 1e-3), 0.0, 1.0);
    return visibility * visibility;
}

float transmissionAmount = 0.0;
// The material's own roughness : the specular anti-aliasing would blur what is seen through curved glass.
float transmissionRoughness = 0.0;

#ifndef SHARD_DEFERRED_LIGHTING
// Light seen through the surface : the scene behind it, bent over `thickness` (0 : a thin wall, nothing bends), blurred by roughness and tinted.
vec3 TransmittedLight(vec3 albedoColor, float metallicValue, float roughnessValue, vec3 shadingNormal, vec3 V) {
    float index = max(ior, 1.0);
    vec3 inside = refract(-V, shadingNormal, 1.0 / index);
    vec2 size = vec2(textureSize(sampler2D(transmissionHandle), 0));
    vec2 uv = gl_FragCoord.xy / size;
    if (thickness > 0.0) {
        vec4 clip = transmissionViewProjection * vec4(worldPos + inside * thickness, 1.0);
        if (clip.w > 0.0)
            uv = clip.xy / clip.w * 0.5 + 0.5;
    }
    float lod = log2(size.x) * roughnessValue * clamp(index * 2.0 - 2.0, 0.0, 1.0);
    vec3 behind = textureLod(sampler2D(transmissionHandle), uv, min(lod, transmissionMaxLod)).rgb;

    if (attenuationDistance > 0.0 && thickness > 0.0)
        behind *= pow(max(attenuationColor, vec3(1e-4)), vec3(thickness / attenuationDistance));

    float f0 = (index - 1.0) / (index + 1.0);
    vec3 reflected = EnvSpecular(vec3(f0 * f0), roughnessValue, max(dot(shadingNormal, V), 0.0));
    return behind * albedoColor * (1.0 - reflected) * (1.0 - metallicValue) * transmissionAmount;
}
#endif

#include "../common/gi.glsl"

vec4 ShadeSurface(vec4 baseColor, float metallicValue, float roughnessValue, vec3 worldNormal, bool hasLightmap, vec3 bakedIrradiance, vec3 emission, vec3 V)
{
    vec3 result = vec3(0.0);
    coatN = normalize(N);

    float shadowWeight = showShadows && shadowsEnabled && !ignoreShadows ? ShadowRangeWeight() : 0.0;

    if (viewMode == 10) {
        if (ShadowRangeWeight() <= 0.0)
            return vec4(1.0);

        for (int i = 0; i < lightNB; ++i) {
            Light l = lights[i];
            if (l.type != 0 || l.castShadow != 1 || l.shadowIndex < 0)
                continue;

            int cascadeIdx = selectCascade(l.shadowIndex);
            vec3 L = -normalize(l.direction.xyz);
            float visibility = ShadowCalculationDir(cascadeIdx, dirLightSpaceMatrices[cascadeIdx], L, worldPos, normalize(N), l.sourceSize);

            vec4 ls = dirLightSpaceMatrices[cascadeIdx] * vec4(worldPos, 1.0);
            vec3 proj = ls.xyz / ls.w;
            proj.xy = proj.xy * 0.5 + 0.5;
            if (proj.x < 0.0 || proj.x > 1.0 || proj.y < 0.0 || proj.y > 1.0 || proj.z > 1.0)
                return vec4(1.0);

            return vec4(dirCascadeColors[cascadeIdx - l.shadowIndex * dirCascadeCount] * (0.15 + 0.85 * visibility), 1.0);
        }
        return vec4(1.0, 0.0, 1.0, 1.0);
    }

    if (!showLighting) {
        float facing = 0.25 + 0.75 * max(dot(worldNormal, V), 0.0);
        return vec4(baseColor.rgb * facing + emission, baseColor.a);
    }

    for (int i = 0; i < lightNB; ++i) {
        Light l = lights[i];
        if (l.type != 0)
            continue;

        // Static lights are already in the lightmap, lighting them again would count them twice.
        if (hasLightmap && l.bakeMode == LIGHT_BAKE_STATIC)
            continue;

        vec3 L = -normalize(l.direction.xyz);
        float visibility = 1.0;
        sssLightVisibility = 1.0;
        sssShadowThickness = -1.0;

        if (shadowWeight > 0.0 && l.castShadow == 1 && l.shadowIndex >= 0) {
            int cascadeIdx = selectCascade(l.shadowIndex);
            visibility = ShadowCalculationDir(cascadeIdx, dirLightSpaceMatrices[cascadeIdx], L, worldPos, normalize(N), l.sourceSize);
            sssLightVisibility = visibility;
            if (kSurfaceExtras && (sssDepth > 0.0 || translucencyAmount > 0.0) && dot(normalize(N), L) < 0.0)
                sssLightVisibility = mix(1.0, ShadowCalculationDir(cascadeIdx, dirLightSpaceMatrices[cascadeIdx], L, worldPos, -normalize(N), l.sourceSize), shadowWeight);
            if (kSurfaceExtras && sssAmount > 0.0 && dot(normalize(N), L) < 0.0)
                sssShadowThickness = ShadowThicknessDir(cascadeIdx, dirLightSpaceMatrices[cascadeIdx], worldPos) * shadowWeight;
            visibility = mix(1.0, min(visibility, ContactVisibility(L)), shadowWeight);
        }

        result += ComputeLightDisney(l, L, V, TerminatorNormal(N, worldNormal, L), baseColor.rgb, roughnessValue, metallicValue, visibility * TerminatorSoften(N, L), 1.0);
    }

    uint clusterIndex = GetClusterIndex(worldPos);
    uvec2 clusterEntry = clusters[clusterIndex];
    uint clusterLightOffset = clusterEntry.x;
    uint clusterLightCount = kLocalLights ? min(clusterEntry.y, uint(MAX_LIGHTS_PER_CLUSTER)) : 0u;

    for (uint k = 0; k < clusterLightCount; ++k) {
        Light l = lights[lightIndices[clusterLightOffset + k]];

        if (hasLightmap && l.bakeMode == LIGHT_BAKE_STATIC)
            continue;

        float visibility = 1.0;
        float attenuation = 1.0;
        vec3 L = vec3(0.0);
        sssLightVisibility = 1.0;
        sssShadowThickness = -1.0;

        if (l.type >= LIGHT_TYPE_RECT) {
            if (shadowWeight > 0.0 && l.castShadow == 1 && l.shadowIndex >= 0)
                visibility = mix(1.0, ShadowCalculationPoint(l.shadowIndex, l.position.xyz, worldPos, pointLightFarPlanes[l.shadowIndex], worldNormal), shadowWeight);
            vec3 areaLight = ShadeAreaLight(l, worldPos, worldNormal, V, baseColor.rgb, roughnessValue, metallicValue);
            if (coatAmount > 0.0) {
                areaLight = areaLight * (1.0 - coatAmount * CoatFresnel(dot(coatN, V)))
                          + coatAmount * ShadeAreaLight(l, worldPos, coatN, V, vec3(0.0), coatRoughness, 0.0);
            }
            result += areaLight * visibility;
            continue;
        }

        if (l.type == 1) {
            vec3 toLight = l.position.xyz - worldPos;

            float dist = length(toLight);

            L = normalize(toLight);

            attenuation = LightRangeFalloff(l.radius, dist) / max(dist * dist, 1e-4);

            if (shadowWeight > 0.0 && l.castShadow == 1 && l.shadowIndex >= 0){
                visibility = mix(1.0, ShadowCalculationPoint(l.shadowIndex, l.position.xyz, worldPos, pointLightFarPlanes[l.shadowIndex], worldNormal), shadowWeight);
                sssLightVisibility = visibility;
                if ((sssDepth > 0.0 || translucencyAmount > 0.0) && dot(worldNormal, L) < 0.0)
                    sssLightVisibility = mix(1.0, ShadowCalculationPoint(l.shadowIndex, l.position.xyz, worldPos, pointLightFarPlanes[l.shadowIndex], -worldNormal), shadowWeight);
                if (sssAmount > 0.0 && dot(worldNormal, L) < 0.0)
                    sssShadowThickness = ShadowThicknessPoint(l.shadowIndex, l.position.xyz, worldPos, pointLightFarPlanes[l.shadowIndex]) * shadowWeight;
            }
        }
        else if (l.type == 2) {
            vec3 toFrag = worldPos - l.position.xyz;

            float dist = length(toFrag);

            L = normalize(l.position.xyz - worldPos);

            attenuation = LightRangeFalloff(l.radius, dist) / max(dist * dist, 1e-4);

            float cosTheta = dot(L, normalize(-l.direction.xyz));

            float epsilon = l.innerCutoff - l.outerCutoff;
            float spotIntensity = clamp((cosTheta - l.outerCutoff) / epsilon, 0.0, 1.0);

            attenuation *= spotIntensity;

            if (shadowWeight > 0.0 && l.castShadow == 1 && l.shadowIndex >= 0) {
                visibility = mix(1.0, ShadowCalculationSpot(l.shadowIndex, L, spotLightSpaceMatrices[l.shadowIndex], worldNormal), shadowWeight);
                sssLightVisibility = visibility;
                if ((sssDepth > 0.0 || translucencyAmount > 0.0) && dot(worldNormal, L) < 0.0)
                    sssLightVisibility = mix(1.0, ShadowCalculationSpot(l.shadowIndex, L, spotLightSpaceMatrices[l.shadowIndex], -worldNormal), shadowWeight);
                if (sssAmount > 0.0 && dot(worldNormal, L) < 0.0)
                    sssShadowThickness = ShadowThicknessSpot(l.shadowIndex, spotLightSpaceMatrices[l.shadowIndex], l.position.xyz, worldPos) * shadowWeight;
            }
        }

        result += ComputeLightDisney(l, L, V, TerminatorNormal(N, worldNormal, L), baseColor.rgb, roughnessValue, metallicValue, visibility * TerminatorSoften(N, L), attenuation);
    }

    // GI lookups use a mostly geometric normal (30% normal map). Probes hold no detail at weave scale, the full normal map only makes GI flicker per texel.
    vec3 giNormal = normalize(mix(normalize(N), worldNormal, 0.3));

    GISurface giSurface;
    giSurface.P = worldPos;
    giSurface.N = giNormal;
    giSurface.V = V;
    giSurface.albedo = baseColor.rgb;
    giSurface.roughness = roughnessValue;
    giSurface.metallic = metallicValue;
    giSurface.screenUV = gl_FragCoord.xy;
    giSurface.bakedIrradiance = bakedIrradiance;
    giSurface.hasBaked = hasLightmap;
    giSurface.isTransparent = baseColor.a < 1.0;

    GIResult gi = GI_Evaluate(giSurface);
    vec3 ambientDiffuse = gi.diffuse;
    vec3 specularIBL = gi.specular;
    float skySpecularOcclusion = gi.skyVisibility;

    if (foliageCheap)
        specularIBL = vec3(0.0);
    if (kSceneReflections && !foliageCheap && useEnvReflections && rp_count > 0) {
        float rpWeight;
        vec3 rpSpecular = RP_Specular(worldPos, giNormal, V, baseColor.rgb, metallicValue, roughnessValue, rpWeight);
        specularIBL = mix(specularIBL, rpSpecular, rpWeight);
    }

    // The reflections of the second pass are those of what lies behind the glass, not of the glass.
    if (kSceneReflections && !foliageCheap && useEnvReflections && ssrEnabled && !(transmissionAmount > 0.0 && ssrResolved)) {
        vec4 ssr = SampleSSR(roughnessValue);
        if (ssr.a > 0.0) {
            vec3 ssrF0 = mix(vec3(0.04), baseColor.rgb, metallicValue);
            vec3 ssrSpecular = ssr.rgb * EnvSpecular(ssrF0, roughnessValue, max(dot(giNormal, V), 0.0));
            specularIBL = mix(specularIBL, ssrSpecular, ssr.a);
        }
    }

    ambientDiffuse += baseColor.rgb * ambientColor;
    ambientDiffuse *= diffuseShare;
    vec3 ambientConstant = baseColor.rgb * ambientColor * diffuseShare;

    if (viewMode == 7) {
        return vec4(ambientDiffuse + specularIBL, 1.0);
    }
    if (viewMode == 8) {
        float ao = 1.0;
        if (ssaoEnabled && ssaoTextureHandle != uvec2(0)) {
            ao = SampleScreenOcclusion().r;
            ao = clamp(mix(1.0, ao, ssaoIntensity), 0.0, 1.0);
        }
        return vec4(vec3(ao), 1.0);
    }
    // Screen-space occlusion, unless the lightmap or the GI model already accounts for it
    bool screenAO = !hasLightmap && gi.occlusion >= 1.0;
    ambientDiffuse = OccludeDiffuse(ambientDiffuse, baseColor.rgb, screenAO);
    specularIBL *= SpecularOcclusion(max(dot(giNormal, V), 0.0), roughnessValue, screenAO);

    if (kSurfaceExtras && coatAmount > 0.0) {
        float coatNdotV = max(dot(coatN, V), 0.0);
        vec3 coatSpecular = vec3(0.0);
        if (useEnvReflections)
            coatSpecular = IBL_Specular(coatN, V, vec3(0.0), 0.0, coatRoughness) * skySpecularOcclusion;
        else if (hasLightmap)
            coatSpecular = LightmapSpecular(bakedIrradiance, coatN, V, vec3(0.0), 0.0, coatRoughness);
        if (kSceneReflections && useEnvReflections && rp_count > 0) {
            float coatWeight;
            vec3 rpCoat = RP_Specular(worldPos, coatN, V, vec3(0.0), 0.0, coatRoughness, coatWeight);
            coatSpecular = mix(coatSpecular, rpCoat, coatWeight);
        }
        float through = 1.0 - coatAmount * CoatFresnel(coatNdotV);
        ambientDiffuse *= through;
        specularIBL = specularIBL * through + coatAmount * coatSpecular * SpecularOcclusion(coatNdotV, coatRoughness, screenAO);
        emission *= through;
    }

    if ((excludedLightingTerms & LIGHTING_TERM_DIRECT) != 0)
        result = vec3(0.0);
    if ((excludedLightingTerms & LIGHTING_TERM_INDIRECT_DIFFUSE) != 0)
        ambientDiffuse = vec3(0.0);
    if ((excludedLightingTerms & LIGHTING_TERM_INDIRECT_SPECULAR) != 0)
        specularIBL = vec3(0.0);
    if ((excludedLightingTerms & LIGHTING_TERM_EMISSION) != 0)
        emission = vec3(0.0);

    vec3 lighting = result + ambientDiffuse + specularIBL + emission;
    float outAlpha = baseColor.a;
#ifndef SHARD_DEFERRED_LIGHTING
    if (transmissionAmount > 0.0) {
        if (transmissionHandle != uvec2(0)) {
            vec3 through = TransmittedLight(baseColor.rgb, metallicValue, transmissionRoughness, worldNormal, V);
            if (coatAmount > 0.0)
                through *= 1.0 - coatAmount * CoatFresnel(dot(coatN, V));
            lighting += through;
            outAlpha = 1.0;
        } else {
            outAlpha *= 1.0 - 0.9 * transmissionAmount;
        }
    }
#endif
    // Drop non-finite or huge samples here, while the pixel is a single sample, so the multisample resolve does not spread them.
    lighting = clamp(lighting, vec3(0.0), vec3(60000.0));
    if (any(isnan(lighting)))
        lighting = vec3(0.0);
#ifdef SHARD_DEFERRED_LIGHTING
    // Reflections and emission are not scattered light either
    if (kSurfaceExtras && sssSplit && sssAmount > 0.0) {
        float total = dot(lighting, kSssLuma);
        float sharp = sssSharpLight + dot(specularIBL + emission, kSssLuma);
        outAlpha = total > 1e-6 ? clamp(1.0 - sharp / total, 0.0, 1.0) : 1.0;
    }
#endif
    if (outputDisplayColors)
        lighting = DisplayTransform(lighting, TONEMAP_ACES, 1.0);
    return vec4(lighting, outAlpha);
}

#if defined(INSTANCED) && !defined(SHARD_CUSTOM_SURFACE) && !defined(SHARD_GBUFFER) && !defined(SHARD_DEFERRED_LIGHTING)
// The lighting of foliage batches (grass), where thousands of thin layers overlap : the sun with its cascade shadows, the point and spot lights, the sky diffuse.
// No normal map, no reflections (probes, SSR, sky specular), no screen-space occlusion or contact shadow, no area lights.
bool GrassPathApplies() {
    return foliageCheap && viewMode == 0 && showLighting && excludedLightingTerms == 0 && !ddgi_enabled
        && metallic <= 0.0 && clearcoat <= 0.0 && transmission <= 0.0 && emissive == vec3(0.0)
        && !(lightmapEnabled && !gi_disableLightmap && lightmapHandle != uvec2(0));
}

vec4 ShadeGrass(vec4 baseColor, vec3 n, vec3 V, float roughnessValue) {
    vec3 result = vec3(0.0);
    coatN = n;
    translucencyAmount = clamp(translucency, 0.0, 1.0);
    float shadowWeight = showShadows && shadowsEnabled && !ignoreShadows ? ShadowRangeWeight() : 0.0;

    for (int i = 0; i < lightNB; ++i) {
        Light l = lights[i];
        if (l.type != 0)
            continue;
        vec3 L = -normalize(l.direction.xyz);
        float visibility = 1.0;
        if (shadowWeight > 0.0 && l.castShadow == 1 && l.shadowIndex >= 0) {
            int cascadeIdx = selectCascade(l.shadowIndex);
            float sunVisibility = ShadowCalculationDir(cascadeIdx, dirLightSpaceMatrices[cascadeIdx], L, worldPos, normalize(N), l.sourceSize);
            // a NaN from the shadow sampling must not reach the pixel : the full shading hides it behind a min() with the contact shadow
            visibility = mix(1.0, sunVisibility >= 0.0 ? min(sunVisibility, 1.0) : 1.0, shadowWeight);
        }
        sssLightVisibility = visibility * TerminatorSoften(N, L);
        result += ComputeLightDisney(l, L, V, n, baseColor.rgb, roughnessValue, 0.0, visibility * TerminatorSoften(N, L), 1.0);
    }

    uint clusterIndex = GetClusterIndex(worldPos);
    uvec2 clusterEntry = clusters[clusterIndex];
    uint clusterLightCount = min(clusterEntry.y, uint(MAX_LIGHTS_PER_CLUSTER));
    for (uint k = 0; k < clusterLightCount; ++k) {
        Light l = lights[lightIndices[clusterEntry.x + k]];
        if (l.type != 1 && l.type != 2)
            continue;
        vec3 toLight = l.position.xyz - worldPos;
        float dist = length(toLight);
        vec3 L = toLight / max(dist, 1e-4);
        float attenuation = LightRangeFalloff(l.radius, dist) / max(dist * dist, 1e-4);
        float visibility = 1.0;
        if (l.type == 2) {
            float epsilon = l.innerCutoff - l.outerCutoff;
            attenuation *= clamp((dot(L, normalize(-l.direction.xyz)) - l.outerCutoff) / epsilon, 0.0, 1.0);
            if (shadowWeight > 0.0 && l.castShadow == 1 && l.shadowIndex >= 0)
                visibility = mix(1.0, ShadowCalculationSpot(l.shadowIndex, L, spotLightSpaceMatrices[l.shadowIndex], n), shadowWeight);
        } else if (shadowWeight > 0.0 && l.castShadow == 1 && l.shadowIndex >= 0)
            visibility = mix(1.0, ShadowCalculationPoint(l.shadowIndex, l.position.xyz, worldPos, pointLightFarPlanes[l.shadowIndex], n), shadowWeight);
        sssLightVisibility = visibility * TerminatorSoften(N, L);
        result += ComputeLightDisney(l, L, V, n, baseColor.rgb, roughnessValue, 0.0, visibility * TerminatorSoften(N, L), attenuation);
    }

    vec3 lighting = result + (useEnvReflections ? IBL_Diffuse(n, baseColor.rgb, 0.0) : vec3(0.0)) + baseColor.rgb * ambientColor;
    lighting = clamp(lighting, vec3(0.0), vec3(60000.0));
    if (any(isnan(lighting)))
        lighting = vec3(0.0);
    if (outputDisplayColors)
        lighting = DisplayTransform(lighting, TONEMAP_ACES, 1.0);
    return vec4(lighting, baseColor.a);
}
#endif

bool IsVertexDebugView() {
    return viewMode == 2 || viewMode == 3 || viewMode == 6 || viewMode == 9;
}

bool SurfaceDebugColor(vec4 baseColor, vec3 emission, vec3 worldNormal, out vec4 color) {
    color = vec4(0.0);
    if (viewMode == 1) { color = vec4(baseColor.rgb + emission, baseColor.a); return true; }
    if (viewMode == 4) { color = vec4(worldNormal * 0.5 + 0.5, 1.0); return true; }
    if (viewMode == 5) {
        float d = length(camPos - worldPos);
        color = vec4(vec3(1.0 - d / (d + 20.0)), 1.0);
        return true;
    }
    return false;
}

#ifndef SHARD_DEFERRED_LIGHTING
vec3 VertexDebugColor(bool hasLightmap) {
    if (viewMode == 2) return vec3(0.85, 0.9, 1.0);
    if (viewMode == 3) return vec3(0.02, 0.02, 0.03);
    if (viewMode == 6) return vec3(fract(texCoord), 0.0);

    vec2 lmUV = hasLightmap ? lightmapUV * lightmapScaleOffset.xy + lightmapScaleOffset.zw : lightmapUV;
    vec2 cell = floor(lmUV * 64.0);
    float checker = mod(cell.x + cell.y, 2.0);
    vec3 col = vec3(fract(lmUV), 0.35) * mix(0.55, 1.0, checker);
    return hasLightmap ? col : col * 0.4;
}
#endif

#ifdef SHARD_DEFERRED_LIGHTING

void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);

#ifdef SHARD_GBUFFER_SPLIT
    bool edgePixel = texelFetch(gEdgeMaskTex, pixel, 0).r > 0.5;
#ifdef SHARD_GBUFFER_INTERIOR
    if (edgePixel)
        discard;
#else
    if (!edgePixel)
        discard;
#endif
#endif

    float depth = GBUFFER_FETCH(gDepthTex, pixel).r;
    if (IsEmptyDepth(depth))
        discard;

    vec4 clip = vec4(gl_FragCoord.xy / vec2(GBUFFER_SIZE(gDepthTex)) * 2.0 - 1.0, FiniteDepth(depth), 1.0);
    vec4 world = uInvViewProjection * clip;
    worldPos = world.xyz / world.w;

    vec4 albedoRaw = GBUFFER_FETCH(gAlbedoTex, pixel);
    albedoRaw.rgb = SRGBToLinear(albedoRaw.rgb);
    vec4 normals = GBUFFER_FETCH(gNormalsTex, pixel);
    vec4 material = GBUFFER_FETCH(gMaterialTex, pixel);
    vec4 baked = GBUFFER_FETCH(gBakedTex, pixel);
    vec4 extra = GBUFFER_FETCH(gExtraTex, pixel);
    materialAO = extra.r;
    coatAmount = extra.g;
    coatRoughness = extra.b;
    translucencyAmount = extra.a;
    DecodeSubsurface(GBUFFER_FETCH(gSubsurfaceTex, pixel));

    int flags = int(albedoRaw.a * 255.0 + 0.5);
    sssRadius = DecodeSubsurfaceRadius(flags >> 3);
    ignoreShadows = (flags & 4) != 0;
    flags &= 3;
    useEnvReflections = (flags & 2) != 0;

    vec3 worldNormal = OctDecode(normals.xy);
    N = OctDecode(normals.zw);
    vec3 V = normalize(camPos - worldPos);
    gl_FragDepth = depth;

    if (IsVertexDebugView()) {
        fragColor = vec4(albedoRaw.rgb, 1.0);
        return;
    }
    vec4 debugColor;
    if (SurfaceDebugColor(vec4(albedoRaw.rgb, 1.0), material.rgb, worldNormal, debugColor)) {
        fragColor = debugColor;
        return;
    }

    fragColor = ShadeSurface(vec4(albedoRaw.rgb, 1.0), material.a, baked.a, worldNormal, (flags & 1) != 0, baked.rgb, material.rgb, V);
}

#else

void main() {
#if defined(INSTANCED) && !defined(SHARD_CUSTOM_SURFACE)
    foliageCheap = uFoliageCheap && vSway > 0.5;
    LodFadeDiscard(vLodFade);
#endif
#ifdef SHARD_SURFACE_BAKE
    N = N_in;       // the side the atlas sees says nothing of the surface's
#else
    N = gl_FrontFacing ? N_in : -N_in;
#endif

    // The depth sweep : nothing but what decides whether the pixel exists. An opaque material is done here ; a masked one goes on to its alpha test, the
    // one of the shaded sweep, so that both keep the same pixels.
    if (depthPrepass && !masked) {
#ifndef SHARD_GBUFFER
        fragColor = vec4(0.0);
#endif
        return;
    }

    vec4 baseColor = texture(albedo, texCoord);

    baseColor.a *= texture(opacityMask, texCoord).r * opacity;

#ifndef SHARD_CUSTOM_SURFACE
    // Masked only, from the test above. Nothing below changes the alpha of the engine's own surface, so the rest of its textures can wait.
    if (depthPrepass) {
        if (baseColor.a < alphaCutoff)
            discard;
#ifndef SHARD_GBUFFER
        fragColor = vec4(0.0);
#endif
        return;
    }
#endif

#if defined(INSTANCED) && !defined(SHARD_CUSTOM_SURFACE)
    if (instanceVariation > 0.0) {
        // each instance a little lighter or darker, and a little off in hue
        float seed = vInstance.w;
        vec3 tint = vec3(1.0 + (seed - 0.5) * 0.6, 1.0 + (fract(seed * 7.31) - 0.5) * 0.3, 1.0 + (fract(seed * 13.7) - 0.5) * 0.5);
        baseColor.rgb *= mix(vec3(1.0), tint, clamp(instanceVariation, 0.0, 1.0));
    }
    if (vSway > 0.5) {
        float t = clamp(vBlade, 0.0, 1.0);
        vec3 c = baseColor.rgb;
        if (foliageGradient > 0.0) {
            float grey = dot(c, vec3(0.2126, 0.7152, 0.0722));
            vec3 root = mix(vec3(grey), c, 1.35) * 0.7;
            vec3 tip = c * vec3(1.15, 1.12, 0.8);
            c = mix(c, mix(root, tip, t), clamp(foliageGradient, 0.0, 1.0));
        }
        if (foliageGroundBlend > 0.0 && dot(vGround, vGround) > 0.0) {
            float grey = max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1e-3);
            vec3 ground = vGround * (grey / max(dot(vGround, vec3(0.2126, 0.7152, 0.0722)), 1e-3));
            c = mix(c, mix(vGround, ground, 0.5), clamp(foliageGroundBlend, 0.0, 1.0) * (1.0 - smoothstep(0.0, 0.4, t)));
        }
        if (foliageRootShade > 0.0)
            c *= mix(1.0 - clamp(foliageRootShade, 0.0, 1.0), 1.0, pow(t, 0.6));
        baseColor.rgb = c;
    }
#endif

#if defined(INSTANCED) && !defined(SHARD_CUSTOM_SURFACE) && !defined(SHARD_GBUFFER)
    if (GrassPathApplies()) {
        if (masked && baseColor.a < alphaCutoff)
            discard;
        if (foliageNormal > 0.0)
            N = normalize(mix(N, normalize(vInstance.xyz), clamp(foliageNormal, 0.0, 1.0)));
        fragColor = ShadeGrass(baseColor, N, normalize(camPos - worldPos), clamp(roughness, 0.4, 1.0));
        return;
    }
#endif

    float metallicValue = texture(metallicMap, texCoord).r * metallic;
    float roughnessValue = texture(roughnessMap, texCoord).r * roughness;

    vec3 normalFromMap = DecodeTangentNormal(texture(normalMap, texCoord), normalStrength);
    vec3 emission = texture(emissiveMap, texCoord).rgb * emissive;
    materialAO = texture(aoMap, texCoord).r;

#ifdef SHARD_CUSTOM_SURFACE
    SurfaceMaterial surface = SurfaceMaterial(baseColor, normalFromMap, metallicValue, roughnessValue, materialAO, emission);
    CustomSurface(surface);
    baseColor = surface.baseColor;
    normalFromMap = normalize(surface.normal);
    metallicValue = surface.metallic;
    roughnessValue = surface.roughness;
    materialAO = surface.occlusion;
    emission = surface.emission;
#endif

    if (masked && baseColor.a < alphaCutoff)
        discard;

#ifdef SHARD_CUSTOM_SURFACE
    // CustomSurface may have changed the alpha : the depth sweep of a masked material comes down to here
    if (depthPrepass) {
#ifndef SHARD_GBUFFER
        fragColor = vec4(0.0);
#endif
        return;
    }
#endif

    float handedness = TangentHandedness(B, dFdx(worldPos), dFdy(worldPos), dFdx(texCoord), dFdy(texCoord));
    mat3 TBN = mat3(T, B * handedness, N);
    vec3 worldNormal = normalize(TBN * normalFromMap);
#if defined(INSTANCED) && !defined(SHARD_CUSTOM_SURFACE)
    if (foliageNormal > 0.0) {
        // grass and leaf cards lit like the ground around them, not like their flat faces
        vec3 up = normalize(vInstance.xyz);
        N = normalize(mix(N, up, clamp(foliageNormal, 0.0, 1.0)));
        worldNormal = normalize(mix(worldNormal, up, clamp(foliageNormal, 0.0, 1.0)));
    }
#endif

    vec3 normalDx = dFdx(worldNormal);
    vec3 normalDy = dFdy(worldNormal);
    float normalVariance = min(0.5 * (dot(normalDx, normalDx) + dot(normalDy, normalDy)), 0.18);
    transmissionRoughness = roughnessValue;
    float alpha = roughnessValue * roughnessValue;
    roughnessValue = sqrt(sqrt(clamp(alpha * alpha + normalVariance, 0.0, 1.0)));

    vec3 V = normalize(camPos - worldPos);

    bool hasLightmap = lightmapEnabled && !gi_disableLightmap && lightmapHandle != uvec2(0);
    vec3 bakedIrradiance = vec3(0.0);
    if (hasLightmap)
    {
        bakedIrradiance = SampleLightmap(lightmapUV);
    }

    coatAmount = clamp(clearcoat, 0.0, 1.0);
    coatRoughness = clamp(clearcoatRoughness, 0.045, 1.0);
    translucencyAmount = clamp(translucency, 0.0, 1.0);
    SetupSubsurface(texCoord);
    transmissionAmount = clamp(transmission, 0.0, 1.0);
    diffuseShare = 1.0 - transmissionAmount;

#ifdef SHARD_SURFACE_BAKE
    gAlbedo = vec4(LinearToSRGB(baseColor.rgb), transmissionRoughness);    // the roughness before the raster's specular antialiasing
    // The normal as the material bends it from the vertices', in the frame (tangent, normal x tangent, normal) : the relief stays the geometry's, whatever
    // the atlas's resolution
    vec3 up = normalize(N);
    vec3 along = normalize(T - up * dot(up, T));
    gNormals = vec4(vec3(dot(worldNormal, along), dot(worldNormal, cross(up, along)), dot(worldNormal, up)) * 0.5 + 0.5, metallicValue);
    return;
#elif defined(SHARD_GBUFFER)
    gExtra = vec4(materialAO, coatAmount, coatRoughness, translucencyAmount);
    gSubsurface = EncodeSubsurface();
    gAlbedo = vec4(baseColor.rgb, ((hasLightmap ? 1.0 : 0.0) + (useEnvReflections ? 2.0 : 0.0) + (ignoreShadows ? 4.0 : 0.0) + 8.0 * EncodeSubsurfaceRadius()) / 255.0);
    gNormals = vec4(OctEncode(worldNormal), OctEncode(N));
    gMaterial = vec4(emission, metallicValue);
    gBaked = vec4(bakedIrradiance, roughnessValue);
    if (IsVertexDebugView())
        gAlbedo.rgb = VertexDebugColor(hasLightmap);
    gAlbedo.rgb = LinearToSRGB(gAlbedo.rgb);
    return;
#else
    if (IsVertexDebugView()) {
        fragColor = vec4(VertexDebugColor(hasLightmap), 1.0);
        return;
    }
    vec4 debugColor;
    if (SurfaceDebugColor(baseColor, emission, worldNormal, debugColor)) {
        fragColor = debugColor;
        return;
    }

    fragColor = ShadeSurface(baseColor, metallicValue, roughnessValue, worldNormal, hasLightmap, bakedIrradiance, emission, V);
#endif
}

#endif

#endif // SHARD_DEPTH_ONLY
