// Instancing. The engine compiles a variant of a geometry shader with INSTANCED defined for an instance batch : one draw call, one transform per instance.
//
// The transforms are relative to the batch, whose matrix is `model` : a vertex of the instance is model * InstanceMatrix() * position.
//
// A shader of your own gets the same : `#include "engine:common/instancing.glsl"` (engine:mesh/lit.vert already has it). Without it the engine draws the
// batch one instance at a time.
// A batch may sway in the wind and shrink away with the distance : InstanceWorldPosition gives the world position of a vertex with both. A shader that
// only reads InstanceMatrix() gets neither.
#ifdef INSTANCED
layout(std430, binding = 30) readonly buffer InstanceTransforms {
    vec4 instanceWind;      // sway of the top in metres, the lowest point of the mesh, 1 / its height, the batch's place in the gusts
    vec4 instanceFade;      // where an instance starts to shrink, where it is gone (0 : no fade), in metres from the camera ; the wind mode
    mat4 instanceTransforms[];
};
// the instances a view draws, when they are culled one by one (compute/culling/instance_cull.comp)
layout(std430, binding = 31) readonly buffer InstanceVisible { uint instanceVisible[]; };
uniform bool uInstanceCulled;
uniform int uInstanceFirst;
uniform vec4 uInstanceClock;    // time, time of the frame before, strength of the wind (render.wind), its direction in radians (render.wind_direction)
uniform vec3 uInstanceEye;      // the main camera
uniform int uInteractorCount;
uniform vec4 uInteractor0, uInteractor1, uInteractor2, uInteractor3, uInteractor4, uInteractor5, uInteractor6, uInteractor7;    // position, radius

// what the things that push the foliage aside do to a vertex : it leans away from them and flattens, the more so the higher it is on its plant
vec3 InstancePush(vec3 world, vec3 up, float bend)
{
    vec4 interactors[8] = vec4[8](uInteractor0, uInteractor1, uInteractor2, uInteractor3, uInteractor4, uInteractor5, uInteractor6, uInteractor7);
    vec3 move = vec3(0.0);
    float height = instanceWind.z > 0.0 ? 1.0 / instanceWind.z : 1.0;
    for (int k = 0; k < uInteractorCount; k++) {
        vec3 away = world - interactors[k].xyz;
        float distanceTo = length(away);
        if (distanceTo >= interactors[k].w)
            continue;
        float push = 1.0 - distanceTo / interactors[k].w;
        push *= push;
        vec3 sideways = away - up * dot(away, up);
        sideways = dot(sideways, sideways) > 1e-6 ? normalize(sideways) : vec3(1.0, 0.0, 0.0) - up * up.x;
        move += (sideways * 0.9 - up * 0.35) * (push * bend * height);
    }
    return move;
}

// The transform as stored : a batch made by the GPU keeps the colour of the ground under each instance in the w of the first three columns
mat4 InstanceStored()
{
    int index = uInstanceFirst + gl_InstanceID;
    if (uInstanceCulled)
    {
        uint entry = instanceVisible[index];
        mat4 instance = instanceTransforms[entry & 0xFFFFFu];
        if (entry >> 29 != 0u)
        {
            // grass thinned out by distance : what is left grows to cover for the rest
            float grow = 1.0 + 0.12 * float(entry >> 29);
            instance[0].xyz *= grow;
            instance[1].xyz *= grow;
            instance[2].xyz *= grow;
        }
        return instance;
    }
    return instanceTransforms[index];
}

mat4 InstanceMatrix()
{
    mat4 instance = InstanceStored();
    instance[0].w = 0.0;
    instance[1].w = 0.0;
    instance[2].w = 0.0;
    return instance;
}

// the colour of the ground the instance stands on, linear ; black when it is not known
vec3 InstanceGround()
{
    mat4 instance = InstanceStored();
    return vec3(instance[0].w, instance[1].w, instance[2].w);
}

// Near a change of level of detail both levels are drawn, each keeping the pixels the dither of the other leaves : 2 means the whole instance, a in 0..1
// that the pixels under a are drawn (the level that is going away), -1 - a that the pixels from a up are (the one that is coming)
float InstanceLodFade()
{
    if (!uInstanceCulled)
        return 2.0;
    uint entry = instanceVisible[uInstanceFirst + gl_InstanceID];
    if ((entry & (1u << 28)) == 0u)
        return 2.0;
    float a = float((entry >> 20) & 127u) / 127.0;
    return (entry & (1u << 27)) != 0u ? -1.0 - a : a;
}

// `batchModel` is `model` (or `previousModel`, with the time of the frame before). `vertexColor` shapes the sway of a batch of wind mode 1
vec4 InstanceWorldPosition(mat4 batchModel, vec3 localPos, vec4 vertexColor, float time)
{
    mat4 instance = InstanceMatrix();
    mat4 object = batchModel * instance;

    float size = 1.0;
    if (instanceFade.y > 0.0)
        size = 1.0 - smoothstep(instanceFade.x, instanceFade.y, distance(uInstanceEye, object[3].xyz));
    vec4 world = object * vec4(localPos * size, 1.0);

    float sway = instanceWind.x * uInstanceClock.z * size;
    if (sway > 0.0) {
        bool hierarchical = instanceFade.z > 0.5;
        float bend = clamp((localPos.y - instanceWind.y) * instanceWind.z, 0.0, 1.0);
        float leaf = 0.0;
        float phase = 0.0;
        if (hierarchical) {
            bend = vertexColor.r;
            leaf = vertexColor.g;
            phase = vertexColor.b * 6.2831853;
        }
        // the root stays, the top bends : across the instance's up, so that it holds on a planet too
        vec3 up = normalize(mat3(object) * vec3(0.0, 1.0, 0.0));
        vec3 wind = vec3(cos(uInstanceClock.w), 0.0, sin(uInstanceClock.w));
        vec3 along = wind - up * dot(wind, up);
        vec3 acrossWind = vec3(-wind.z, 0.0, wind.x);
        vec3 side = acrossWind - up * dot(acrossWind, up);
        // gusts that travel downwind, the same from one batch to the next
        float place = instanceWind.w + dot(instance[3].xz, wind.xz) * 0.35;
        float gust = sin(time * 1.9 - place) * 0.7 + sin(time * 4.3 - place * 3.0) * 0.3;
        // a quicker flutter across the wind, out of step from one instance to the next
        float flutter = sin(time * 7.1 - place * 5.0 + instance[3].z * 0.9) * 0.6 + sin(time * 11.3 + instance[3].x * 1.3) * 0.4;
        vec3 move = (along * gust + side * (flutter * 0.25)) * (sway * bend * bend);
        if (hierarchical) {
            // a branch lags behind its trunk ; a leaf shivers in every direction
            move = (along * (sin(time * 1.9 - place - phase * 0.5) * 0.7 + sin(time * 4.3 - place * 3.0 - phase) * 0.3) + side * (flutter * 0.25)) * (sway * bend * bend);
            float quiver = sin(time * 13.0 + phase * 3.0 + instance[3].x) * 0.5 + sin(time * 17.0 - phase * 2.0 + instance[3].z) * 0.5;
            float turn = sin(time * 9.0 + phase * 5.0 + instance[3].y);
            move += (along * quiver + side * turn) * (sway * 0.25 * leaf);
        }
        world.xyz += move;
    }
    if (uInteractorCount > 0 && instanceWind.x > 0.0) {
        vec3 upDirection = normalize(mat3(object) * vec3(0.0, 1.0, 0.0));
        float lean = instanceFade.z > 0.5 ? vertexColor.r : clamp((localPos.y - instanceWind.y) * instanceWind.z, 0.0, 1.0);
        world.xyz += InstancePush(world.xyz, upDirection, lean * lean);
    }
    return world;
}

vec4 InstanceWorldPosition(mat4 batchModel, vec3 localPos, float time)
{
    return InstanceWorldPosition(batchModel, localPos, vec4(1.0), time);
}

vec4 InstanceWorldPosition(mat4 batchModel, vec3 localPos, vec4 vertexColor)
{
    return InstanceWorldPosition(batchModel, localPos, vertexColor, uInstanceClock.x);
}

vec4 InstanceWorldPosition(mat4 batchModel, vec3 localPos)
{
    return InstanceWorldPosition(batchModel, localPos, vec4(1.0), uInstanceClock.x);
}
#endif
