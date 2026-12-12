#version 430 core

layout(location = 0) in vec3 aPos;

#include "../common/skinning.glsl"
#include "../common/tiled_surface.glsl"

uniform mat4 model;
uniform mat4 previousModel;
uniform mat4 uView;
uniform mat4 uProjection;
uniform mat4 uViewProjection;
uniform mat4 uPrevViewProjection;

#ifdef SKINNED
uniform int uPrevBoneOffset;

mat4 PreviousSkinMatrix()
{
    return aWeights.x * skinBones[uPrevBoneOffset + int(aJoints.x + 0.5)]
         + aWeights.y * skinBones[uPrevBoneOffset + int(aJoints.y + 0.5)]
         + aWeights.z * skinBones[uPrevBoneOffset + int(aJoints.z + 0.5)]
         + aWeights.w * skinBones[uPrevBoneOffset + int(aJoints.w + 0.5)];
}
#endif

out vec4 vCurrentClip;
out vec4 vPreviousClip;

void main()
{
    vec3 localPos = aPos;
    vec3 previousPos = aPos;
#ifdef SKINNED
    localPos = (SkinMatrix() * vec4(aPos, 1.0)).xyz;
    previousPos = (PreviousSkinMatrix() * vec4(aPos, 1.0)).xyz;
#endif
#ifdef TILED_SURFACE
    // The surface does not move : what geomorphing shifts between two frames is far below a pixel
    localPos = previousPos = TiledSurfaceVertex(aPos).position;
#endif

    vec4 world = model * vec4(localPos, 1.0);
    vCurrentClip = uViewProjection * world;
    vPreviousClip = uPrevViewProjection * (previousModel * vec4(previousPos, 1.0));

    gl_Position = (uProjection * uView) * world;
}
