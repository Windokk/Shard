// Global illumination contract of the surface shaders (docs/design/realtime-gi.md).
//
// Included by lit.frag right before ShadeSurface, so it can use what lit.frag declares above it (the DDGI atlases, the IBL and lightmap helpers, useEnvReflections).
// GI_Evaluate holds what used to be the GI block of ShadeSurface, unchanged : lightmap on statics, DDGI where a probe volume exists, else the sky (IBL).
// Which of these apply is decided on the CPU by the world's GI model (ddgi_enabled, gi_disableLightmap, rc_enabled) ; a model adds its own branch here.

struct GISurface
{
    vec3 P;                 // world position
    vec3 N;                 // shading normal for GI lookups (mostly geometric)
    vec3 V;                 // towards the eye
    vec3 albedo;
    float roughness;
    float metallic;
    vec2 screenUV;          // for the screen-space models
    vec3 bakedIrradiance;   // sampled in the G-buffer pass when deferred : there is no lightmap UV in the lighting pass
    bool hasBaked;
    bool isTransparent;     // screen-space results do not match the depth of glass : those models return zero confidence
};

struct GIResult
{
    vec3 diffuse;           // indirect diffuse light, before ambientColor and occlusion
    vec3 specular;          // indirect specular from the model and the sky, before reflection probes and SSR
    float diffuseConfidence;    // < 1 blends with the fallback (sky) : a screen-space model with no data
    float specularConfidence;
    float skyVisibility;    // from the lightmap or the probes : attenuates the sky specular and the clear coat
    float occlusion;        // 1 : the model does not account for occlusion (SSAO applies)
};

// What the world's own GI gives : the lightmap on statics, the probe volumes, else the sky. hasWorldData tells whether the lightmap or a volume covers the surface (the sky alone is no data).
GIResult GI_EvaluateWorld(GISurface s, out bool hasWorldData)
{
    GIResult r;
    r.diffuse = vec3(0.0);
    r.specular = vec3(0.0);
    r.diffuseConfidence = 1.0;
    r.specularConfidence = 1.0;
    r.skyVisibility = 1.0;
    r.occlusion = 1.0;
    hasWorldData = false;

    if (s.hasBaked && useEnvReflections)
        r.skyVisibility = SkyVisibility(s.bakedIrradiance, s.N);

    int ddgiVolume = kSceneReflections && ddgi_enabled ? DDGI_PickVolume(s.P) : -1;
    hasWorldData = s.hasBaked || ddgiVolume >= 0;

    if (ddgiVolume >= 0) {
        vec3 probeIrradiance;
        vec3 probeRadiance;
        DDGI_SampleVolume(ddgiVolume, s.P, s.N,
                          DDGI_SpecularDirection(s.N, s.V, s.roughness),
                          probeIrradiance, probeRadiance);

        r.diffuse = DDGI_Diffuse(s.hasBaked ? s.bakedIrradiance : probeIrradiance, s.albedo, s.metallic);
        if (!s.hasBaked && useEnvReflections)
            r.skyVisibility = SkyVisibility(probeIrradiance, s.N);

        vec3 probeSpecular = DDGI_Specular(probeRadiance, s.N, s.V, s.albedo, s.metallic, s.roughness);
        if (useEnvReflections)
            r.specular = mix(IBL_Specular(s.N, s.V, s.albedo, s.metallic, s.roughness) * r.skyVisibility, probeSpecular, s.roughness);
        else
            r.specular = probeSpecular;
    }
    else if (useEnvReflections) {
        r.diffuse = s.hasBaked ? DDGI_Diffuse(s.bakedIrradiance, s.albedo, s.metallic)
                               : IBL_Diffuse(s.N, s.albedo, s.metallic);
        r.specular = IBL_Specular(s.N, s.V, s.albedo, s.metallic, s.roughness) * r.skyVisibility;
    }
    else if (s.hasBaked) {
        r.diffuse = DDGI_Diffuse(s.bakedIrradiance, s.albedo, s.metallic);
        r.specular = LightmapSpecular(s.bakedIrradiance, s.N, s.V, s.albedo, s.metallic, s.roughness);
    }

    return r;
}

// Radiance cascades (rc_*.comp) : cascade 0 as SH probes, read through bindless handles.
// @group RC
uniform bool rc_enabled;
uniform uvec2 rc_shHandle;
uniform uvec2 rc_distHandle;
uniform int rc_grid;
uniform int rc_tile;
uniform float rc_spacing;
uniform vec3 rc_base;       // integers, as floats : there is no integer vector uniform setter
uniform float rc_intensity;
uniform int rc_debug;       // 0 off, 1 irradiance, 2 confidence, 3 raw weight
// The far field : a coarse grid of probes around the camera, for what is past the cascades. 0 : none.
uniform int rc_farGrid;
uniform float rc_farSpacing;
uniform vec3 rc_farBase;
// @group

// Hardware ray traced GI (compute/rt/) : the indirect light of each pixel, traced and denoised before the lighting. Deferred only : it is that of the G-buffer's pixels.
// @group RT
uniform bool rt_enabled;
uniform uvec2 rt_handle;    // rgb what comes in (what a surface of albedo 1 reflects), a the share of the sky
uniform float rt_intensity;
uniform int rt_debug;       // 0 off, 1 the indirect light alone
// @group

#define RC_FETCH_SH(t) texelFetch(sampler2D(rc_shHandle), t, 0)
#define RC_FETCH_DIST(t) texelFetch(sampler2D(rc_distHandle), t, 0)
#include "rc_common.glsl"

GIResult GI_Evaluate(GISurface s)
{
    GIResult r;
    r.diffuse = vec3(0.0);
    r.specular = vec3(0.0);
    r.diffuseConfidence = 1.0;
    r.specularConfidence = 1.0;
    r.skyVisibility = 1.0;
    r.occlusion = 1.0;

    if (s.hasBaked && useEnvReflections)
        r.skyVisibility = SkyVisibility(s.bakedIrradiance, s.N);

#ifdef SHARD_DEFERRED_LIGHTING
    // Hardware ray traced : the pixel's own indirect light. A lightmapped surface keeps its lightmap.
    if (kSceneReflections && rt_enabled && !s.hasBaked && !s.isTransparent) {
        vec4 traced = texelFetch(sampler2D(rt_handle), ivec2(s.screenUV), 0);
        vec3 irradiance = traced.rgb * rt_intensity;

        bool hasWorldData;
        r = GI_EvaluateWorld(s, hasWorldData);
        if (rt_debug == 1) { r.diffuse = irradiance; return r; }

        r.diffuse = DDGI_Diffuse(irradiance, s.albedo, s.metallic);
        r.occlusion = 0.0;      // the rays have met what hides the light : no screen-space occlusion on top
        if (useEnvReflections) {
            r.skyVisibility = traced.a;
            r.specular = IBL_Specular(s.N, s.V, s.albedo, s.metallic, s.roughness) * r.skyVisibility;
        }
        // A rough surface's reflection is as wide as what was traced : the traced light stands for it
        r.specular = mix(r.specular, DDGI_Specular(irradiance, s.N, s.V, s.albedo, s.metallic, s.roughness), smoothstep(0.2, 0.6, s.roughness));
        return r;
    }
#endif

    // Radiance cascades : the irradiance of the probes around the surface, the world's own GI (lightmap, sky) where they do not reach. A lightmapped surface keeps its lightmap.
    if (kSceneReflections && rc_enabled && !s.hasBaked) {
        RCGrid grid;
        grid.base = ivec3(floor(rc_base + 0.5));
        grid.g = rc_grid;
        grid.tile = rc_tile;
        grid.spacing = rc_spacing;
        grid.shRow = 0;
        grid.distRow = 0;

        float weight;
        vec3 glossy;
        vec3 reflection = DDGI_SpecularDirection(s.N, s.V, s.roughness);
        vec3 irradiance = RC_Sample(grid, s.P, s.N, reflection, s.roughness, true, weight, glossy);
        float confidence = smoothstep(0.02, 0.35, weight);

        // Towards the edge of the cascades and past it, the far field takes over from them
        // Measured from the camera itself, not from the window that follows it in steps of a cell : the handover band slides instead of jumping. 1 where the window's probes stop for
        // sure (a cell and three quarters inside its half width : the window may lag a quarter of a cell behind, RCManager::WindowBase), 0 a cell and a half before that.
        vec3 fromCamera = abs(s.P - camPos);
        float reach = max(fromCamera.x, max(fromCamera.y, fromCamera.z));
        float outside = rc_farGrid > 0 ? clamp((reach - (float(grid.g) * 0.5 - 3.25) * grid.spacing) / (1.5 * grid.spacing), 0.0, 1.0) : 0.0;
        if (outside > 0.0) {
            RCGrid far;
            far.base = ivec3(floor(rc_farBase + 0.5));
            far.g = rc_farGrid;
            far.tile = 8;
            far.spacing = rc_farSpacing;
            far.shRow = rc_grid * 9;
            far.distRow = rc_grid * rc_tile;

            float farWeight;
            vec3 farGlossy;
            vec3 farIrradiance = RC_Sample(far, s.P, s.N, reflection, s.roughness, true, farWeight, farGlossy);
            float nearShare = confidence * (1.0 - outside);
            float farShare = smoothstep(0.02, 0.35, farWeight) * outside * (1.0 - nearShare);
            confidence = nearShare + farShare;
            float inverse = 1.0 / max(confidence, 1e-5);
            irradiance = (irradiance * nearShare + farIrradiance * farShare) * inverse;
            glossy = (glossy * nearShare + farGlossy * farShare) * inverse;
        }
        irradiance *= rc_intensity;
        glossy *= rc_intensity;

        bool hasWorldData;
        GIResult world = GI_EvaluateWorld(s, hasWorldData);

        if (rc_debug == 1) { world.diffuse = irradiance; return world; }
        if (rc_debug == 2) { world.diffuse = vec3(confidence); return world; }
        if (rc_debug == 3) { world.diffuse = vec3(clamp(weight, 0.0, 1.0)); return world; }

        r = world;
        r.diffuse = mix(world.diffuse, DDGI_Diffuse(irradiance, s.albedo, s.metallic), confidence);
        if (useEnvReflections) {
            float skyVisibility = SkyVisibility(irradiance / max(rc_intensity, 1e-3), s.N);
            r.skyVisibility = mix(world.skyVisibility, skyVisibility, confidence);
            r.specular = IBL_Specular(s.N, s.V, s.albedo, s.metallic, s.roughness) * r.skyVisibility;
        }

        // The bounced light seen in the surface's reflection : the SH is too soft for a smooth surface, which keeps the sky and the reflection probes, SSR
        float glossyWeight = confidence * smoothstep(0.2, 0.6, s.roughness);
        if (glossyWeight > 0.0) {
            vec3 rcSpecular = DDGI_Specular(glossy, s.N, s.V, s.albedo, s.metallic, s.roughness);
            vec3 fallback = r.specular;
            r.specular = mix(fallback, rcSpecular, glossyWeight);
        }
        return r;
    }

    bool hasWorldData;
    return GI_EvaluateWorld(s, hasWorldData);
}
