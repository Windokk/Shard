#version 430 core

layout (location = 0) in vec3 aPos;
layout (location = 1) in vec2 aTexCoord;
layout (location = 2) in vec3 aNormal;
layout (location = 3) in vec4 aColor;
layout (location = 4) in vec3 aTangent;
layout (location = 5) in vec2 aLightmapUV;

#include "../common/skinning.glsl"
#include "../common/tiled_surface.glsl"
#include "../common/instancing.glsl"

uniform mat4 model;
uniform mat4 uProjection;
uniform mat4 uView;

out vec2 texCoord;
out vec2 lightmapUV;
out vec4 color;
out vec3 worldPos;
out mat4 viewMatrix;
out vec3 T;
out vec3 B;
out vec3 N_in;
#ifdef TILED_SURFACE
// common/tiled_surface_material.glsl
flat out int vTiledLayer;
out vec2 vTiledTexel;
out vec4 vTiledUpHeight;
#endif


void main()
{
    vec3 localPos = aPos;
    vec3 localNormal = aNormal;
    vec3 localTangent = aTangent;
#ifdef SKINNED
    mat4 skin = SkinMatrix();
    localPos = (skin * vec4(localPos, 1.0)).xyz;
    localNormal = mat3(skin) * localNormal;
    localTangent = mat3(skin) * localTangent;
#endif
    vec2 uv = aTexCoord;
    mat4 objectModel = model;
#ifdef INSTANCED
    objectModel = model * InstanceMatrix();
#endif
#ifdef TILED_SURFACE
    TiledVertex tiled = TiledSurfaceVertex(aPos);
    localPos = tiled.position;
    localNormal = tiled.normal;
    localTangent = tiled.tangent;
    uv = tiled.texCoord;
    vTiledLayer = tiled.pageLayer;
    vTiledTexel = tiled.texel;
    vTiledUpHeight = vec4(tiled.up, tiled.height);
#endif

    vec3 T_world = normalize(mat3(objectModel) * localTangent);
    vec3 N_world = normalize(transpose(inverse(mat3(objectModel))) * localNormal);
    T_world = normalize(T_world - N_world * dot(N_world, T_world));
    vec3 B_world = normalize(cross(N_world, T_world));

    T = T_world;
    B = B_world;
    N_in = N_world;

    texCoord = uv;
    lightmapUV = aLightmapUV;
    color = aColor;
    viewMatrix = uView;

    vec4 world = objectModel * vec4(localPos, 1.0);
#ifdef INSTANCED
    world = InstanceWorldPosition(model, localPos);
#endif
    worldPos = world.xyz;

    gl_Position = (uProjection * uView) * world;
}