// Directions and light samples of a path, shared by the offline path tracer (path_tracing.glsl) and the real-time one (compute/pt, in Slang, which includes
// this file as it is). Pure : the random numbers are passed in. Needs PI, common/light.glsl.

// Duff et al., "Building an Orthonormal Basis, Revisited".
void BuildONB(vec3 n, out vec3 t, out vec3 b)
{
    float s = n.z >= 0.0 ? 1.0 : -1.0;
    float a = -1.0 / (s + n.z);
    float bb = n.x * n.y * a;
    t = vec3(1.0 + s * n.x * n.x * a, s * bb, -s * n.x);
    b = vec3(bb, s + n.y * n.y * a, -n.y);
}

vec3 CosineSampleHemisphere(vec3 n, vec2 u)
{
    float r = sqrt(u.x);
    float phi = 2.0 * PI * u.y;
    vec3 t, b;
    BuildONB(n, t, b);
    return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(max(0.0, 1.0 - u.x)));
}

vec3 SampleGGX(vec3 n, float roughness, vec2 u)
{
    float a = max(roughness * roughness, 1e-4);
    float phi = 2.0 * PI * u.x;
    float cosTheta = sqrt((1.0 - u.y) / (1.0 + (a * a - 1.0) * u.y));
    float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    vec3 hLocal = vec3(sinTheta * cos(phi), sinTheta * sin(phi), cosTheta);
    vec3 t, b;
    BuildONB(n, t, b);
    return normalize(t * hLocal.x + b * hLocal.y + n * hLocal.z);
}

vec3 SampleCone(vec3 axis, float halfAngle, vec2 u)
{
    float cosTheta = mix(1.0, cos(halfAngle), u.x);
    float sinTheta = sqrt(max(0.0, 1.0 - cosTheta * cosTheta));
    float phi = 2.0 * PI * u.y;
    vec3 t, b;
    BuildONB(axis, t, b);
    return normalize(t * (sinTheta * cos(phi)) + b * (sinTheta * sin(phi)) + axis * cosTheta);
}

vec3 SampleLight(Light light, vec3 hitPos, vec2 u, out vec3 toLight, out float dist)
{
    if (light.type == 0)
    {
        vec3 dir = normalize(-light.direction.xyz);
        if (light.sourceSize > 0.0)
            dir = SampleCone(dir, radians(light.sourceSize), u);

        toLight = dir;
        dist = 1e30;
        return light.color.rgb * light.intensity;
    }

    vec3 center = light.position.xyz;
    vec3 toCenter = center - hitPos;
    float centerDist = length(toCenter);

    if (light.type >= LIGHT_TYPE_RECT)
    {
        vec3 d = AreaLightPoint(light, u) - hitPos;
        float dist2 = max(dot(d, d), 1e-4);
        dist = sqrt(dist2);
        toLight = d / dist;
        float emitted = max(dot(-toLight, normalize(light.direction.xyz)), 0.0);
        return light.color.rgb * light.intensity * emitted * LightRangeFalloff(light.radius, centerDist) / dist2;
    }

    vec3 samplePos = center;
    if (light.sourceSize > 0.0 && centerDist > 1e-4)
    {
        vec3 t, b;
        BuildONB(toCenter / centerDist, t, b);
        float r = light.sourceSize * sqrt(u.x);
        float phi = 2.0 * PI * u.y;
        samplePos += (t * cos(phi) + b * sin(phi)) * r;
    }

    vec3 d = samplePos - hitPos;
    float dist2 = max(dot(d, d), 1e-4);
    dist = sqrt(dist2);
    toLight = d / dist;

    float atten = LightRangeFalloff(light.radius, centerDist) / dist2;
    vec3 incoming = light.color.rgb * light.intensity * atten;

    if (light.type == 2)
    {
        float cosAngle = dot(-toLight, normalize(light.direction.xyz));
        float t = clamp((cosAngle - light.outerCutoff) / max(light.innerCutoff - light.outerCutoff, 1e-4), 0.0, 1.0);
        incoming *= t;
    }

    return incoming;
}

// Karis' split-sum fit, same as lit.frag's EnvBRDFApprox.
vec3 SpecularAlbedoApprox(vec3 F0, float roughness, float NdotV)
{
    const vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022);
    const vec4 c1 = vec4(1.0, 0.0425, 1.04, -0.04);
    vec4 r = roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * NdotV)) * r.x + r.y;
    vec2 AB = vec2(-1.04, 1.04) * a004 + r.zw;
    return F0 * AB.x + AB.y;
}
