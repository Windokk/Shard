// Global illumination contract of the surface shaders (docs/design/realtime-gi.md).
//
// Included by lit.frag right before ShadeSurface, so it can use what lit.frag declares above it (the DDGI atlases, the IBL and lightmap helpers, useEnvReflections).
// GI_Evaluate holds what used to be the GI block of ShadeSurface, unchanged : lightmap on statics, DDGI where a probe volume exists, else the sky (IBL).
// Which of these apply is decided on the CPU by the world's GI model (ddgi_enabled, gi_disableLightmap, ssgi_enabled) ; the next models add their own branch here.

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

    int ddgiVolume = ddgi_enabled ? DDGI_PickVolume(s.P) : -1;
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

    // Screen-space GI : the light the screen gives (ssgi_*.comp : light, share of the rays that found some), the sky for the rays that found none.
    // Behind glass the screen holds the glass's depth, not the surface's : the sky alone.
    if (ssgi_enabled && !s.isTransparent && ssgiHandle != uvec2(0)) {
        vec4 screen = texelFetch(sampler2D(ssgiHandle), ivec2(s.screenUV), 0);

        // The part of the hemisphere the screen did not see comes from the world's GI where it has data : the screen's light for the rays that found something, the lightmap or the probes for the rest.
        if (ssgi_worldFallback) {
            bool hasWorldData;
            GIResult world = GI_EvaluateWorld(s, hasWorldData);
            if (hasWorldData) {
                float found = clamp(screen.a, 0.0, 1.0);
                vec3 meanLight = screen.rgb / max(found, 1e-3);
                world.diffuse = mix(world.diffuse, DDGI_Diffuse(meanLight * ssgiIntensity, s.albedo, s.metallic), found);
                return world;
            }
        }

        // The mean light of the rays that found something (the sky the screen shows counts), and how many of them did. The rays the screen knows nothing about (off screen, out of range)
        // are not given the sky : they take the mean of the others, and only a surface none of whose rays found anything falls back to the sky.
        float found = clamp(screen.a, 0.0, 1.0);
        vec3 meanLight = screen.rgb / max(found, 1e-3);
        float trust = smoothstep(0.03, 0.35, found);

        // How much of the sky the surface sees : the share of the rays that found something that ended in the sky. It dims the sky's specular, which would light an enclosed room.
        float skyShare = ssgiSkyHandle != uvec2(0) ? texelFetch(sampler2D(ssgiSkyHandle), ivec2(s.screenUV), 0).r : 1.0;
        r.skyVisibility = mix(1.0, clamp(skyShare / max(found, 1e-3), 0.0, 1.0), trust);

        r.diffuse = DDGI_Diffuse(meanLight * ssgiIntensity, s.albedo, s.metallic) * trust;
        if (useEnvReflections) {
            r.diffuse += IBL_Diffuse(s.N, s.albedo, s.metallic) * (1.0 - trust);
            r.specular = IBL_Specular(s.N, s.V, s.albedo, s.metallic, s.roughness) * r.skyVisibility;
        }
        return r;
    }

    bool hasWorldData;
    return GI_EvaluateWorld(s, hasWorldData);
}
