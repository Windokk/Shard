// `intensity` is the one of a point light seen from far in front : the radiance is intensity / area.

const int AREA_VERTICES = 8;
const int AREA_CLIPPED = AREA_VERTICES + 3;

int AreaCorners(Light light, vec3 P, out vec3 corners[AREA_CLIPPED])
{
    vec3 t = normalize(AreaLightTangent(light));
    vec3 b = normalize(cross(normalize(light.direction.xyz), t));
    bool disc = light.type == LIGHT_TYPE_DISC;
    int count = disc ? AREA_VERTICES : 4;

    for (int i = 0; i < count; ++i) {
        vec2 p;
        if (disc) {
            float phi = 6.2831853 * float(i) / float(AREA_VERTICES);
            p = 1.0539 * vec2(cos(phi), sin(phi));
        } else {
            p = vec2((i == 1 || i == 2) ? 1.0 : -1.0, i >= 2 ? 1.0 : -1.0);
        }
        corners[i] = light.position.xyz + t * (p.x * light.innerCutoff) + b * (p.y * light.outerCutoff) - P;
    }
    return count;
}

int ClipPolygon(inout vec3 polygon[AREA_CLIPPED], int count, vec3 normal)
{
    vec3 clipped[AREA_CLIPPED];
    int n = 0;
    for (int i = 0; i < count; ++i) {
        vec3 a = polygon[i];
        vec3 c = polygon[(i + 1) % count];
        float da = dot(a, normal);
        float dc = dot(c, normal);
        if (da >= 0.0 && n < AREA_CLIPPED)
            clipped[n++] = a;
        if ((da >= 0.0) != (dc >= 0.0) && n < AREA_CLIPPED)
            clipped[n++] = mix(a, c, da / (da - dc));
    }
    polygon = clipped;
    return n;
}

float PolygonFormFactor(vec3 polygon[AREA_CLIPPED], int count, vec3 N)
{
    if (count < 3)
        return 0.0;

    float sum = 0.0;
    for (int i = 0; i < count; ++i) {
        vec3 a = normalize(polygon[i]);
        vec3 c = normalize(polygon[(i + 1) % count]);
        vec3 axis = cross(a, c);
        float len = length(axis);
        if (len > 1e-7)
            sum += atan(len, dot(a, c)) * dot(axis / len, N);
    }
    return abs(sum) / (2.0 * PI);
}

vec3 ShadeAreaLight(Light light, vec3 P, vec3 N, vec3 V, vec3 baseColor, float roughness, float metallic)
{
    vec3 forward = normalize(light.direction.xyz);
    vec3 center = light.position.xyz;
    if (dot(P - center, forward) <= 0.0)
        return vec3(0.0);

    float centerDistance = length(center - P);
    float window = LightRangeFalloff(light.radius, centerDistance);
    if (window <= 0.0)
        return vec3(0.0);

    vec3 radiance = light.color.rgb * light.intensity * window / max(AreaLightArea(light), 1e-4);
    vec3 F0 = mix(vec3(0.04), baseColor, metallic);
    float NdotV = max(dot(N, V), 1e-4);

    vec3 polygon[AREA_CLIPPED];
    int count = AreaCorners(light, P, polygon);
    count = ClipPolygon(polygon, count, N);
    if (count < 3)
        return vec3(0.0);

    vec3 toCenter = (center - P) / max(centerDistance, 1e-4);
    vec3 kd = (1.0 - FresnelSchlick(max(dot(V, normalize(V + toCenter)), 0.0), F0)) * (1.0 - metallic);
    vec3 diffuse = kd * baseColor * radiance * PolygonFormFactor(polygon, count, N) * diffuseShare;

    // The specular lobe as a cosine lobe around the reflection, narrower across the plane of incidence than in it : that stretches reflections at grazing angles.
    float r = max(roughness, 0.045);
    float alpha = r * r;
    vec3 axis = normalize(mix(reflect(-V, N), N, alpha * alpha));
    vec3 inPlane = N - axis * dot(N, axis);
    vec3 ex = dot(inPlane, inPlane) > 1e-8 ? normalize(inPlane)
            : normalize(cross(axis, abs(axis.x) < 0.9 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0)));
    vec3 ey = cross(axis, ex);
    float width = 1.2 * alpha / (1.0 + 0.2 * alpha);
    float across = width * mix(NdotV, 1.0, alpha);

    for (int i = 0; i < count; ++i) {
        vec3 v = polygon[i];
        polygon[i] = vec3(dot(v, ex) / width, dot(v, ey) / max(across, 1e-4), dot(v, axis));
    }
    count = ClipPolygon(polygon, count, vec3(0.0, 0.0, 1.0));

    vec4 fit = r * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);
    float a004 = min(fit.x * fit.x, exp2(-9.28 * NdotV)) * fit.x + fit.y;
    vec2 AB = vec2(-1.04, 1.04) * a004 + fit.zw;
    float whiteAlbedo = GGXDirectionalAlbedo(NdotV, r);
    AB *= whiteAlbedo / max(AB.x + AB.y, 1e-3);
    vec3 albedo = (F0 * AB.x + AB.y) * EnergyCompensation(F0, whiteAlbedo);
    return diffuse + albedo * radiance * PolygonFormFactor(polygon, count, vec3(0.0, 0.0, 1.0));
}
