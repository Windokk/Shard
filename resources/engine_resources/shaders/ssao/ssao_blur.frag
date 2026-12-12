#version 430 core

// Depth-aware 4x4 box blur (matches the 4x4 noise tile). A plain box smears far-surface occlusion into near silhouettes as a dark outline.

#include "../common/depth.glsl"

in vec2 texCoords;
out vec2 FragAO;

uniform sampler2D ssaoInput;
uniform sampler2D gDepth;
uniform mat4 projection;

void main()
{
    vec2 texelSize = 1.0 / vec2(textureSize(ssaoInput, 0));

    float centerDepth = texture(gDepth, texCoords).r;
    float centerZ = LinearViewDepth(centerDepth, projection);
    float tolerance = max(0.05, 0.02 * abs(centerZ));

    vec2 result = vec2(0.0);
    float weightSum = 0.0;
    for (int x = -2; x < 2; x++)
    {
        for (int y = -2; y < 2; y++)
        {
            vec2 uv = texCoords + vec2(float(x), float(y)) * texelSize;

            float dz = (LinearViewDepth(texture(gDepth, uv).r, projection) - centerZ) / tolerance;
            float w = exp(-dz * dz);

            result += texture(ssaoInput, uv).rg * w;
            weightSum += w;
        }
    }

    FragAO = result / weightSum;
}
