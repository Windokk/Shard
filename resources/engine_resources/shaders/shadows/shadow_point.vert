#version 430 core

layout(location = 0) in vec3 aPos;
#ifdef INSTANCED
layout(location = 3) in vec4 aColor;
#endif
#ifdef ALPHA_TEST
layout(location = 1) in vec2 aTexCoord;
out vec2 geomTexCoord;
#endif

#include "../common/skinning.glsl"
#include "../common/tiled_surface.glsl"
#include "../common/instancing.glsl"

uniform mat4 model;

void main() {
#ifdef SKINNED
    vec3 localPos = (SkinMatrix() * vec4(aPos, 1.0)).xyz;
#else
    vec3 localPos = aPos;
#endif
#ifdef ALPHA_TEST
    geomTexCoord = aTexCoord;
#endif
#ifdef TILED_SURFACE
    TiledVertex tiled = TiledSurfaceVertex(aPos);
    localPos = tiled.position;
#ifdef ALPHA_TEST
    geomTexCoord = tiled.texCoord;
#endif
#endif
    mat4 objectModel = model;
#ifdef INSTANCED
    objectModel = model * InstanceMatrix();
#endif
    gl_Position = objectModel * vec4(localPos, 1.0);
#ifdef INSTANCED
    gl_Position = InstanceWorldPosition(model, localPos, aColor);
#endif
}