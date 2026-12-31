#version 430 core

// The scene's picture at the display's size, bilinear : when the scene is drawn smaller and nothing rebuilds it, or to take what an upscaler wrote (RenderPipeline::Upscale)

in vec2 texCoords;
out vec4 fragColor;

layout(binding = 0) uniform sampler2D sourceTexture;

void main()
{
    fragColor = textureLod(sourceTexture, texCoords, 0.0);
}
