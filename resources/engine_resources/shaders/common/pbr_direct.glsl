// Needs `const float PI` declared by the includer. Epsilon-clamped GGX for single light samples.
float DistributionGGX(vec3 n, vec3 h, float roughness)
{
    float a = max(roughness * roughness, 1e-4);
    float a2 = a * a;
    float NdotH = max(dot(n, h), 0.0);
    float denom = NdotH * NdotH * (a2 - 1.0) + 1.0;
    return a2 / max(PI * denom * denom, 1e-6);
}

float VisibilitySmithGGX(float NdotV, float NdotL, float roughness)
{
    float a = max(roughness * roughness, 1e-4);
    float a2 = a * a;
    float v = max(NdotV, 1e-4);
    float l = max(NdotL, 0.0);
    float ggxV = l * sqrt(v * v * (1.0 - a2) + a2);
    float ggxL = v * sqrt(l * l * (1.0 - a2) + a2);
    return 0.5 / max(ggxV + ggxL, 1e-6);
}

float GeometrySmith(vec3 n, vec3 v, vec3 l, float roughness)
{
    float NdotV = max(dot(n, v), 0.0);
    float NdotL = max(dot(n, l), 0.0);
    return VisibilitySmithGGX(NdotV, NdotL, roughness) * 4.0 * NdotV * NdotL;
}

float GGXDirectionalAlbedo(float NdotV, float roughness)
{
    float v = clamp(NdotV, 0.05, 1.0);
    float r = clamp(roughness, 0.045, 1.0);
    vec4 powers = vec4(1.0, v, v * v, v * v * v);
    vec3 c = vec3(dot(vec4(-0.7918, 3.8566, -4.4649, 1.7214), powers),
                  dot(vec4(1.9883, -14.4444, 19.8963, -8.59), powers),
                  dot(vec4(-1.299, 9.0982, -13.9635, 6.2732), powers));
    return clamp(1.0 + dot(c, vec3(r, r * r, r * r * r)), 0.3, 1.0);
}

vec3 EnergyCompensation(vec3 F0, float directionalAlbedo)
{
    return 1.0 + F0 * (1.0 / max(directionalAlbedo, 0.1) - 1.0);
}

vec3 FresnelSchlick(float cosTheta, vec3 F0)
{
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}
