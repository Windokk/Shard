#version 430 core

// One view of a mesh for its impostor (ImpostorManager) : its colour, or its normal in the mesh's own space, with the opacity in alpha.

out vec4 fragColor;

in vec2 texCoord;
in vec3 objectNormal;

layout(binding = 0) uniform sampler2D albedo;
layout(binding = 15) uniform sampler2D opacityMask;
uniform bool masked;
uniform float opacity;
uniform float alphaCutoff;
uniform int uBakeNormal;

vec3 LinearToSRGB(vec3 c)
{
    return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c));
}

void main()
{
    vec4 base = texture(albedo, texCoord);
    float alpha = base.a * texture(opacityMask, texCoord).r * opacity;
    if (masked && alpha < alphaCutoff)
        discard;
    if (uBakeNormal != 0)
        fragColor = vec4(normalize(objectNormal) * 0.5 + 0.5, 1.0);
    else
        fragColor = vec4(LinearToSRGB(base.rgb), 1.0);
}
