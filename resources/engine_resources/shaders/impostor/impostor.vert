#version 430 core

// The billboard of an impostor : lit.vert, with the rotation of the instance and the way to the camera in the mesh's own space, which pick the baked view
// (instancing.glsl turns the quad to the camera when uInstanceBillboard is set).
#define main LitMain
#include "../mesh/lit.vert"
#undef main

layout(location = 24) flat out vec3 vImpostorView;
layout(location = 25) flat out vec3 vImpostorX;
layout(location = 26) flat out vec3 vImpostorY;
layout(location = 27) flat out vec3 vImpostorZ;

void main()
{
    LitMain();
#ifdef INSTANCED
    mat4 stored = InstanceStored();
    mat3 rotation = mat3(model) * mat3(normalize(stored[0].xyz), normalize(stored[1].xyz), normalize(stored[2].xyz));
    vec3 centre = (model * stored * vec4(uImpostorCenter, 1.0)).xyz;
    vec3 toEye = uInstanceEye - centre;
    toEye = dot(toEye, toEye) > 1e-8 ? normalize(toEye) : vec3(0.0, 1.0, 0.0);
    vImpostorView = transpose(rotation) * toEye;
    vImpostorX = rotation[0];
    vImpostorY = rotation[1];
    vImpostorZ = rotation[2];
#else
    vImpostorView = vec3(0.0, 1.0, 0.0);
    vImpostorX = vec3(1.0, 0.0, 0.0);
    vImpostorY = vec3(0.0, 1.0, 0.0);
    vImpostorZ = vec3(0.0, 0.0, 1.0);
#endif
}
