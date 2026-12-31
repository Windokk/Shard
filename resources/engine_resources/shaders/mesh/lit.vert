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

// The depth sweep and the shaded one of a material run different programs, and the second tests for the very same depth
invariant gl_Position;

out vec2 texCoord;
out vec2 lightmapUV;
out vec4 color;
out vec3 worldPos;
out mat4 viewMatrix;
out vec3 T;
out vec3 B;
out vec3 N_in;
#ifdef INSTANCED
// the up of the instance and, in w, a number in 0..1 that differs from one instance to the next (the material's instanceVariation and foliageNormal)
flat out vec4 vInstance;
flat out float vLodFade;
flat out float vSway;
flat out vec3 vGround;      // the colour of the ground under the instance, black when unknown
out float vBlade;           // 0 at the root of a swaying blade, 1 at its tip
flat out vec4 vInstanceData;    // the four floats the plugin gave the instance (instance_batch_set_custom), zeros without
#endif
#ifdef TILED_SURFACE
// common/tiled_surface_material.glsl
flat out int vTiledLayer;
out vec2 vTiledTexel;
out vec4 vTiledUpHeight;
#endif
#if defined(TILED_SURFACE) && defined(SHARD_SURFACE_BAKE)
// The side of a tile's square in the atlas of the traced scene, as a share of the atlas's side
uniform float uTiledBakeSquare;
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
    vLodFade = InstanceLodFade();
    vSway = instanceFade.w > 0.5 ? 1.0 : 0.0;      // foliage, in the wind or not
    vGround = InstanceGround();
    vBlade = instanceFade.z > 0.5 ? aColor.r : instanceWind.z > 0.0 ? clamp((aPos.y - instanceWind.y) * instanceWind.z, 0.0, 1.0) : 1.0;
    vec4 custom = InstanceCustom();
    vInstanceData = custom;
    vInstance = vec4(normalize(mat3(objectModel) * vec3(0.0, 1.0, 0.0)), uInstanceHasCustom ? custom.x : fract(sin(dot(InstanceMatrix()[3].xyz, vec3(12.9898, 78.233, 37.719))) * 43758.5453));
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
    world = InstanceWorldPosition(model, localPos, aColor);
#endif
    worldPos = world.xyz;

    gl_Position = (uProjection * uView) * world;
#if defined(TILED_SURFACE) && defined(SHARD_SURFACE_BAKE)
    // The traced scene's picture of the tile (features/raytracing/traced_scene) : drawn flat into its square of the atlas, whose column and row are in its record,
    // not where it stands. The varyings stay those of its place, so the surface looks as it does there.
    TileInstance baked = tiledInstances[uTiledFirst + gl_InstanceID];
    gl_Position = vec4((vec2(baked.padding0, baked.padding1) + aPos.xy) * uTiledBakeSquare * 2.0 - 1.0, 0.5, 1.0);
#endif
}