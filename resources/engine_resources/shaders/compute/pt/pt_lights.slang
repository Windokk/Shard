// The analytic lights and the emissive triangles, and what their light leaves on a surface : shared by the path tracer and by the reservoir passes
// (compute/rtxdi), so that both shade alike. Needs pt_glsl.slang and pt_scene.slang.

[[vk::binding(36, 1)]] StructuredBuffer<Light> uLights;      // the directional ones last

// GPUTracedEmitter (traced_scene.hpp)
struct Emitter
{
    float4 v0;          // w : the CDF of the power
    float4 v1;
    float4 v2;
    float4 emission;    // w : its luminance
};
[[vk::binding(37, 1)]] StructuredBuffer<Emitter> uEmitters;

// BRDF times cosine of an opaque surface, clear coat included, for light arriving from `toLight`
float3 ReflectedLight(Surface s, float3 viewDir, float3 F0, float3 toLight)
{
    float NdotL = dot(s.normal, toLight);
    float3 h = normalize(viewDir + toLight);
    float3 F = FresnelSchlick(max(dot(h, viewDir), 0.0), F0);
    float D = DistributionGGX(s.normal, h, s.roughness);
    float G = GeometrySmith(s.normal, viewDir, toLight, s.roughness);
    float3 specular = (D * G * F) / max(4.0 * max(dot(s.normal, viewDir), 0.0) * NdotL, 1e-4) * EnergyCompensation(F0, GGXDirectionalAlbedo(dot(s.normal, viewDir), s.roughness));
    float3 diffuse = (float3(1.0) - F) * (1.0 - s.metallic) * s.albedo / PI;

    float3 reflected = (diffuse + specular) * NdotL;
    if (s.coat.x > 0.0)
    {
        float coatNdotL = max(dot(s.coatNormal, toLight), 0.0);
        float coatNdotV = max(dot(s.coatNormal, viewDir), 1e-4);
        float Fc = FresnelSchlick(max(dot(h, viewDir), 0.0), float3(0.04)).x;
        float lobe = DistributionGGX(s.coatNormal, h, s.coat.y) * GeometrySmith(s.coatNormal, viewDir, toLight, s.coat.y) / max(4.0 * coatNdotV * coatNdotL, 1e-4) * Fc;
        reflected = reflected * (1.0 - s.coat.x * Fc) + float3(s.coat.x * lobe * coatNdotL);
    }
    return reflected;
}

// The diffuse lobe alone, without the cosine : what emissive triangles light it with
float3 DiffuseBrdf(Surface s, float3 F0)
{
    return (float3(1.0) - F0) * (1.0 - s.metallic) * s.albedo / PI;
}
