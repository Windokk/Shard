#version 430 core

// The depth of a scene drawn under the display's size, over the viewport's, nearest : what is drawn after (gizmos, sprites, billboards) tests against it

in vec2 texCoords;
out vec4 fragColor;

layout(binding = 0) uniform sampler2D sceneDepth;
layout(binding = 1) uniform sampler2DMS sceneDepthMS;

uniform int multisampled;

void main()
{
    ivec2 size = multisampled != 0 ? textureSize(sceneDepthMS) : textureSize(sceneDepth, 0);
    ivec2 pixel = min(ivec2(texCoords * vec2(size)), size - 1);
    gl_FragDepth = multisampled != 0 ? texelFetch(sceneDepthMS, pixel, 0).r : texelFetch(sceneDepth, pixel, 0).r;
    fragColor = vec4(0.0);        // the tonemap draws over it
}
