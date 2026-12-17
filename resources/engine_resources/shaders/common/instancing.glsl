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
    vec4 instanceFade;      // where an instance starts to shrink, where it is gone (0 : no fade), in metres from the camera
    mat4 instanceTransforms[];
};
// the instances a view draws, when they are culled one by one (compute/culling/instance_cull.comp)
layout(std430, binding = 31) readonly buffer InstanceVisible { uint instanceVisible[]; };
uniform bool uInstanceCulled;
uniform int uInstanceFirst;
uniform vec4 uInstanceClock;    // time, time of the frame before, strength of the wind (render.wind)
uniform vec3 uInstanceEye;      // the main camera

mat4 InstanceMatrix()
{
    int index = uInstanceFirst + gl_InstanceID;
    if (uInstanceCulled)
        index = int(instanceVisible[index]);
    return instanceTransforms[index];
}

// `batchModel` is `model` (or `previousModel`, with the time of the frame before)
vec4 InstanceWorldPosition(mat4 batchModel, vec3 localPos, float time)
{
    mat4 instance = InstanceMatrix();
    mat4 object = batchModel * instance;

    float size = 1.0;
    if (instanceFade.y > 0.0)
        size = 1.0 - smoothstep(instanceFade.x, instanceFade.y, distance(uInstanceEye, object[3].xyz));
    vec4 world = object * vec4(localPos * size, 1.0);

    float sway = instanceWind.x * uInstanceClock.z * size;
    if (sway > 0.0) {
        // the root stays, the top bends : across the instance's up, so that it holds on a planet too
        float bend = clamp((localPos.y - instanceWind.y) * instanceWind.z, 0.0, 1.0);
        vec3 up = normalize(mat3(object) * vec3(0.0, 1.0, 0.0));
        vec3 wind = vec3(0.928, 0.0, 0.371);
        vec3 along = wind - up * dot(wind, up);
        // gusts that travel downwind, the same from one batch to the next
        float place = instanceWind.w + dot(instance[3].xz, wind.xz) * 0.35;
        float gust = sin(time * 1.9 - place) * 0.7 + sin(time * 4.3 - place * 3.0) * 0.3;
        world.xyz += along * (sway * bend * bend * gust);
    }
    return world;
}

vec4 InstanceWorldPosition(mat4 batchModel, vec3 localPos)
{
    return InstanceWorldPosition(batchModel, localPos, uInstanceClock.x);
}
#endif
