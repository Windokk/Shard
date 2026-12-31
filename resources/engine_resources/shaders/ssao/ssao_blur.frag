#version 430 core

// Depth-aware 4x4 box blur (matches the 4x4 noise tile). A plain box smears far-surface occlusion into near silhouettes as a dark outline.
// The input may be half the size of the depth : the same weights then bring it back to full size along the silhouettes of the full depth.
// The input carries in B the view depth it was computed at : the 16 taps are read four at a time, without going back to the depth for each one.

#include "../common/depth.glsl"

in vec2 texCoords;
out vec2 FragAO;

uniform sampler2D ssaoInput;
uniform sampler2D gDepth;
uniform mat4 projection;
uniform int contactShadows;     // 0 : G is 1 everywhere, it is not read

void main()
{
    ivec2 inputSize = textureSize(ssaoInput, 0);
    ivec2 base = ivec2(texCoords * vec2(inputSize));

    float centerDepth = texelFetch(gDepth, ivec2(gl_FragCoord.xy), 0).r;
    float centerZ = LinearViewDepth(centerDepth, projection);
    centerZ = min(centerZ, 65000.0);   // what the half floats of the input can hold
    float tolerance = max(0.05, 0.02 * abs(centerZ));

    vec2 result = vec2(0.0);
    float weightSum = 0.0;
    for (int x = -1; x < 2; x += 2)
    {
        for (int y = -1; y < 2; y += 2)
        {
            // the corner shared by four texels : the input clamps to its edge
            vec2 corner = vec2(base + ivec2(x, y)) / vec2(inputSize);

            vec4 dz = (textureGather(ssaoInput, corner, 2) - centerZ) / tolerance;
            vec4 w = exp(-dz * dz);

            result.r += dot(textureGather(ssaoInput, corner, 0), w);
            if (contactShadows != 0)
                result.g += dot(textureGather(ssaoInput, corner, 1), w);
            weightSum += w.x + w.y + w.z + w.w;
        }
    }

    // a surface thinner than a half-resolution texel may match none of the taps
    FragAO = weightSum > 1e-4 ? result / weightSum : texelFetch(ssaoInput, clamp(base, ivec2(0), inputSize - 1), 0).rg;
    if (contactShadows == 0)
        FragAO.g = 1.0;
}
