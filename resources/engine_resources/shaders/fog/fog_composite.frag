#version 430 core

in vec2 texCoords;
out vec4 fragColor;

layout(binding = 0) uniform sampler2D depthTexture;
layout(binding = 1) uniform sampler2D sceneTexture;
layout(binding = 2) uniform sampler2D fogTexture;

uniform mat4 invViewProjection;
uniform vec3 cameraPosition;

float Distance(ivec2 pixel)
{
    ivec2 full = textureSize(depthTexture, 0);
    float depth = texelFetch(depthTexture, pixel, 0).r;
    vec2 uv = (vec2(pixel) + 0.5) / vec2(full);
    vec4 world = invViewProjection * vec4(uv * 2.0 - 1.0, depth * 2.0 - 1.0, 1.0);
    return length(world.xyz / world.w - cameraPosition);
}

void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    ivec2 full = textureSize(depthTexture, 0);
    ivec2 half_ = textureSize(fogTexture, 0);

    float here = Distance(pixel);
    vec2 position = (vec2(pixel) + 0.5) * 0.5 - 0.5;
    ivec2 base = ivec2(floor(position));

    vec4 sum = vec4(0.0);
    float weightSum = 0.0;

    for (int y = -1; y <= 2; ++y) {
        for (int x = -1; x <= 2; ++x) {
            ivec2 q = clamp(base + ivec2(x, y), ivec2(0), half_ - 1);
            vec2 offset = abs(vec2(base + ivec2(x, y)) - position);
            float spatial = max(2.0 - offset.x, 0.0) * max(2.0 - offset.y, 0.0);
            float there = Distance(min(q * 2, full - 1));
            float weight = spatial * exp(-abs(there - here) / (0.03 * here + 0.05)) + 1e-5;
            sum += texelFetch(fogTexture, q, 0) * weight;
            weightSum += weight;
        }
    }

    vec4 fog = sum / weightSum;
    vec4 scene = texelFetch(sceneTexture, pixel, 0);
    fragColor = vec4(scene.rgb * fog.a + fog.rgb, scene.a);
}
