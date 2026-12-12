#version 430 core

in vec2 texCoords;
out vec4 fragColor;

layout(binding = 0) uniform sampler2D currentTexture;
layout(binding = 1) uniform sampler2D historyTexture;
layout(binding = 2) uniform sampler2D velocityTexture;
layout(binding = 3) uniform sampler2D depthTexture;

uniform int historyValid;
uniform float exposure;
uniform float blendFactor;

vec3 Compress(vec3 c)
{
    c = max(c * exposure, vec3(0.0));
    return c / (1.0 + max(c.r, max(c.g, c.b)));
}

vec3 Expand(vec3 c)
{
    return c / max(1.0 - max(c.r, max(c.g, c.b)), 1e-4) / max(exposure, 1e-6);
}

vec3 ToYCoCg(vec3 c)
{
    return vec3(dot(c, vec3(0.25, 0.5, 0.25)), dot(c, vec3(0.5, 0.0, -0.5)), dot(c, vec3(-0.25, 0.5, -0.25)));
}

vec3 FromYCoCg(vec3 c)
{
    return vec3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

vec3 SampleHistory(vec2 uv, vec2 size)
{
    vec2 position = uv * size;
    vec2 center = floor(position - 0.5) + 0.5;
    vec2 f = position - center;

    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;

    vec2 uv0 = (center - 1.0) / size;
    vec2 uv3 = (center + 2.0) / size;
    vec2 uv12 = (center + w2 / w12) / size;

    vec4 sum = vec4(Compress(textureLod(historyTexture, vec2(uv12.x, uv0.y), 0.0).rgb), 1.0) * (w12.x * w0.y)
             + vec4(Compress(textureLod(historyTexture, vec2(uv0.x, uv12.y), 0.0).rgb), 1.0) * (w0.x * w12.y)
             + vec4(Compress(textureLod(historyTexture, uv12, 0.0).rgb), 1.0) * (w12.x * w12.y)
             + vec4(Compress(textureLod(historyTexture, vec2(uv3.x, uv12.y), 0.0).rgb), 1.0) * (w3.x * w12.y)
             + vec4(Compress(textureLod(historyTexture, vec2(uv12.x, uv3.y), 0.0).rgb), 1.0) * (w12.x * w3.y);

    return max(sum.rgb / sum.a, vec3(0.0));
}

void main()
{
    ivec2 size = textureSize(currentTexture, 0);
    ivec2 pixel = ivec2(gl_FragCoord.xy);

    vec3 current = vec3(0.0);
    vec3 moment1 = vec3(0.0);
    vec3 moment2 = vec3(0.0);
    float closestDepth = -1.0;
    ivec2 closest = pixel;

    for (int y = -1; y <= 1; y++)
    {
        for (int x = -1; x <= 1; x++)
        {
            ivec2 p = clamp(pixel + ivec2(x, y), ivec2(0), size - 1);
            vec3 c = ToYCoCg(Compress(texelFetch(currentTexture, p, 0).rgb));
            moment1 += c;
            moment2 += c * c;
            if (x == 0 && y == 0)
                current = c;

            float depth = texelFetch(depthTexture, p, 0).r;
            if (depth > closestDepth)
            {
                closestDepth = depth;
                closest = p;
            }
        }
    }

    vec2 historyUv = texCoords - texelFetch(velocityTexture, closest, 0).rg;

    if (historyValid == 0 || any(lessThan(historyUv, vec2(0.0))) || any(greaterThan(historyUv, vec2(1.0))))
    {
        fragColor = vec4(Expand(FromYCoCg(current)), 1.0);
        return;
    }

    vec3 mean = moment1 / 9.0;
    vec3 deviation = sqrt(max(moment2 / 9.0 - mean * mean, vec3(0.0)));
    vec3 extent = deviation * 1.25 + 1e-4;

    vec3 history = ToYCoCg(SampleHistory(historyUv, vec2(size)));
    vec3 offset = history - mean;
    vec3 unit = abs(offset / extent);
    float outside = max(unit.x, max(unit.y, unit.z));
    if (outside > 1.0)
        history = mean + offset / outside;

    vec3 result = Expand(FromYCoCg(mix(history, current, blendFactor)));
    fragColor = vec4(any(isnan(result)) ? vec3(0.0) : result, 1.0);
}
