#version 430 core

layout (location = 0) in vec3 aPos;
layout (location = 1) in vec2 aTexCoord;
layout (location = 2) in vec3 aNormal;

uniform mat4 model;
uniform mat4 uProjection;
uniform mat4 uView;

out vec2 texCoord;
out vec3 objectNormal;

void main()
{
    texCoord = aTexCoord;
    objectNormal = aNormal;
    gl_Position = uProjection * uView * model * vec4(aPos, 1.0);
}
