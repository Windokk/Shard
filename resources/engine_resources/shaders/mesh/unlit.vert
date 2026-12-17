#version 430 core

layout (location = 0) in vec3 aPos;
layout (location = 1) in vec2 aTexCoord;
layout (location = 2) in vec3 aNormal;
layout (location = 3) in vec4 aColor;

#include "../common/skinning.glsl"
#include "../common/tiled_surface.glsl"
#include "../common/instancing.glsl"

uniform mat4 model;
uniform mat4 uProjection;
uniform mat4 uView;

out vec2 texCoord;
out vec4 color;
out vec3 worldPos;
out vec3 worldNormal;

void main()
{
    vec3 localPos = aPos;
    vec3 localNormal = aNormal;
#ifdef SKINNED
    mat4 skin = SkinMatrix();
    localPos = (skin * vec4(localPos, 1.0)).xyz;
    localNormal = mat3(skin) * localNormal;
#endif

    texCoord = aTexCoord;
#ifdef TILED_SURFACE
    TiledVertex tiled = TiledSurfaceVertex(aPos);
    localPos = tiled.position;
    localNormal = tiled.normal;
    texCoord = tiled.texCoord;
#endif
    color = aColor;

    mat4 objectModel = model;
#ifdef INSTANCED
    objectModel = model * InstanceMatrix();
#endif
    vec4 world = objectModel * vec4(localPos, 1.0);
#ifdef INSTANCED
    world = InstanceWorldPosition(model, localPos, aColor);
#endif
    worldPos = world.xyz;

    worldNormal = normalize(transpose(inverse(mat3(objectModel))) * localNormal);

    gl_Position = uProjection * uView * world;
}