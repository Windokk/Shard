float TangentHandedness(vec3 bitangent, vec3 dp1, vec3 dp2, vec2 duv1, vec2 duv2)
{
    float det = duv1.x * duv2.y - duv2.x * duv1.y;
    return dot(bitangent, dp2 * duv1.x - dp1 * duv2.x) * det < 0.0 ? -1.0 : 1.0;
}

// Reads only x and y (BC5 normal maps have blue = 0), z is rebuilt from unit length.
vec3 DecodeTangentNormal(vec4 texel, float strength)
{
    vec2 xy = (texel.xy * 2.0 - 1.0) * strength;
    return vec3(xy, sqrt(max(1.0 - dot(xy, xy), 0.0)));
}
