#version 430 core
in vec4 FragPos;

#include "../common/alpha_test.glsl"

#ifdef ALPHA_TEST
in vec2 texCoord;
#endif

uniform vec4 lightPos;
uniform float farPlane;

void main()
{
#ifdef ALPHA_TEST
    AlphaTest(texCoord);
#endif
    float lightDistance = length(FragPos.xyz - lightPos.xyz);
    
    lightDistance = lightDistance / farPlane;
    
    gl_FragDepth = lightDistance;
}