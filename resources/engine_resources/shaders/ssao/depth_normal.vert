#version 430 core

layout(location = 0) in vec3 aPos;
#ifdef INSTANCED
layout(location = 3) in vec4 aColor;
#endif
layout(location = 2) in vec3 aNormal;

#include "../common/skinning.glsl"
#include "../common/tiled_surface.glsl"
#include "../common/instancing.glsl"

uniform mat4 model;
uniform mat4 view;
uniform mat4 projection;

out vec3 vViewNormal;

void main()
{
    vec3 localPos = aPos;
    vec3 localNormal = aNormal;
#ifdef SKINNED
    mat4 skin = SkinMatrix();
    localPos = (skin * vec4(localPos, 1.0)).xyz;
    localNormal = mat3(skin) * localNormal;
#endif
#ifdef TILED_SURFACE
    TiledVertex tiled = TiledSurfaceVertex(aPos);
    localPos = tiled.position;
    localNormal = tiled.normal;
#endif

    mat4 objectModel = model;
#ifdef INSTANCED
    objectModel = model * InstanceMatrix();
#endif
    mat3 viewModel = mat3(view * objectModel);
    vViewNormal = normalize(transpose(inverse(viewModel)) * localNormal);

    vec4 world = objectModel * vec4(localPos, 1.0);
#ifdef INSTANCED
    world = InstanceWorldPosition(model, localPos, aColor);
#endif
    gl_Position = projection * view * world;
}
