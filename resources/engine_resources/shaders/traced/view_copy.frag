#version 430 core

// Puts the traced picture (TracedSceneView) where the post-process chain reads it

in vec2 texCoords;
out vec4 fragColor;

uniform sampler2D source;

void main()
{
    fragColor = texture(source, texCoords);
}
