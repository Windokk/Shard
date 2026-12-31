// The ray of a trace texel of the stochastic screen-space reflections : one GGX-distributed direction per texel and frame. ssr_trace.comp marches it on screen, and what traces the misses
// (rc_reflect.comp) must aim the same way. The includer declares uDivisor and uFrame.

float Noise(vec2 p)
{
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

vec3 SampleGGXVNDF(vec3 Ve, float alpha, vec2 u)
{
    vec3 Vh = normalize(vec3(alpha * Ve.x, alpha * Ve.y, Ve.z));
    float lensq = dot(Vh.xy, Vh.xy);
    vec3 T1 = lensq > 0.0 ? vec3(-Vh.y, Vh.x, 0.0) * inversesqrt(lensq) : vec3(1.0, 0.0, 0.0);
    vec3 T2 = cross(Vh, T1);
    float r = sqrt(u.x);
    float phi = 6.2831853 * u.y;
    float t1 = r * cos(phi);
    float t2 = r * sin(phi);
    float s = 0.5 * (1.0 + Vh.z);
    t2 = (1.0 - s) * sqrt(max(1.0 - t1 * t1, 0.0)) + s * t2;
    vec3 Nh = t1 * T1 + t2 * T2 + sqrt(max(0.0, 1.0 - t1 * t1 - t2 * t2)) * Vh;
    return normalize(vec3(alpha * Nh.x, alpha * Nh.y, max(0.0, Nh.z)));
}

// surface : the G-buffer's shading normal (view space) and roughness. V : towards the eye. Never below the geometric normal.
vec3 SSR_StochasticRay(vec3 V, vec3 geometric, vec4 surface, ivec2 pix)
{
    vec3 n = normalize(surface.xyz);
    vec3 t = normalize(cross(abs(n.z) < 0.99 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0), n));
    vec3 b = cross(n, t);

    vec2 p = vec2(pix / uDivisor);
    vec2 u = fract(vec2(Noise(p), Noise(p.yx + vec2(47.0, 17.0))) + float(uFrame) * vec2(0.7548776662, 0.5698402909));
    u.x *= 0.9;

    vec3 Ve = vec3(dot(V, t), dot(V, b), max(dot(V, n), 1e-3));
    vec3 h = SampleGGXVNDF(normalize(Ve), max(surface.a * surface.a, 0.001), u);
    vec3 R = reflect(-V, normalize(t * h.x + b * h.y + n * h.z));
    return normalize(R + geometric * 2.0 * max(0.01 - dot(R, geometric), 0.0));
}
