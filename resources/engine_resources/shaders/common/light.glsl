// Must match Shard::Engine::Rendering::LightData exactly (std430 layout shared by every SSBO that reads it).
struct Light
{
    vec4 position;
    vec4 direction;
    vec4 color;
    float intensity;
    float radius;
    float innerCutoff;
    float outerCutoff;
    int type;
    int castShadow;
    int shadowIndex;
    int padding;

    // Emitter size for soft shadows in the offline renderers. Point/spot: sphere radius in world units. Directional: sun disc angular radius in degrees. 0 = hard shadows.
    float sourceSize;

    int bakeMode;
    int padding2;
    int padding3;
};

const int LIGHT_TYPE_RECT = 3;
const int LIGHT_TYPE_DISC = 4;

// Area lights (type >= LIGHT_TYPE_RECT) keep the axis of their width in the three w, their half extents in innerCutoff and outerCutoff.
vec3 AreaLightTangent(Light light)
{
    return vec3(light.position.w, light.direction.w, light.color.w);
}

float AreaLightArea(Light light)
{
    float a = light.innerCutoff * light.outerCutoff;
    return light.type == LIGHT_TYPE_DISC ? 3.14159265 * a : 4.0 * a;
}

vec3 AreaLightPoint(Light light, vec2 u)
{
    vec3 t = normalize(AreaLightTangent(light));
    vec3 b = normalize(cross(normalize(light.direction.xyz), t));
    vec2 p;
    if (light.type == LIGHT_TYPE_DISC) {
        float phi = 6.2831853 * u.y;
        p = sqrt(u.x) * vec2(cos(phi), sin(phi));
    } else {
        p = u * 2.0 - 1.0;
    }
    return light.position.xyz + t * (p.x * light.innerCutoff) + b * (p.y * light.outerCutoff);
}

const int LIGHT_BAKE_DYNAMIC    = 0;
const int LIGHT_BAKE_STATIONARY = 1;
const int LIGHT_BAKE_STATIC     = 2;

const int LIGHTING_TERM_DIRECT            = 1;
const int LIGHTING_TERM_INDIRECT_DIFFUSE  = 2;
const int LIGHTING_TERM_INDIRECT_SPECULAR = 4;
const int LIGHTING_TERM_EMISSION          = 8;

// Smooth window on the inverse-square law, dying at `radius`. radius <= 0 means no window.
float LightRangeFalloff(float radius, float dist)
{
    if (radius <= 0.0)
        return 1.0;

    float x = dist / radius;
    float f = clamp(1.0 - x * x * x * x, 0.0, 1.0);
    return f * f;
}
