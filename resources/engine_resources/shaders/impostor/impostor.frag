#version 430 core

// A baked billboard : the engine's lit shader, with a surface read from the atlas of views of the mesh (hemi-octahedral, views x views cells) that the
// camera sees the instance from. Lighting, shadows and the G-buffer stay the engine's.
#define SHARD_CUSTOM_SURFACE
#include "../mesh/lit.frag"

layout(binding = 20) uniform sampler2D uImpostorAlbedo;
layout(binding = 21) uniform sampler2D uImpostorNormal;
uniform float uImpostorViews;

layout(location = 24) flat in vec3 vImpostorView;
layout(location = 25) flat in vec3 vImpostorX;
layout(location = 26) flat in vec3 vImpostorY;
layout(location = 27) flat in vec3 vImpostorZ;

vec2 HemiOctahedralEncode(vec3 d)
{
    d.y = max(d.y, 0.0);
    vec2 p = d.xz / max(abs(d.x) + abs(d.y) + abs(d.z), 1e-6);
    return vec2(p.x + p.y, p.x - p.y) * 0.5 + 0.5;
}

void ImpostorSample(vec2 cell, vec2 uv, out vec4 colour, out vec3 normal)
{
    vec2 atlas = (cell + uv) / uImpostorViews;
    colour = texture(uImpostorAlbedo, atlas);
    normal = texture(uImpostorNormal, atlas).rgb * 2.0 - 1.0;
}

void CustomSurface(inout SurfaceMaterial surface)
{
    float last = uImpostorViews - 1.0;
    vec2 grid = clamp(HemiOctahedralEncode(vImpostorView), 0.0, 1.0) * last;
    vec2 base = min(floor(grid), max(last - 1.0, 0.0));
    vec2 f = grid - base;

    // keeps the sample off the border of the cell, where the next view would bleed in
    vec2 inset = 0.5 / vec2(textureSize(uImpostorAlbedo, 0)) * uImpostorViews;
    vec2 uv = clamp(texCoord, inset, 1.0 - inset);

    vec4 colour = vec4(0.0);
    vec3 normal = vec3(0.0);
    for (int k = 0; k < 4; ++k) {
        vec2 offset = vec2(float(k & 1), float(k >> 1));
        float weight = (offset.x > 0.5 ? f.x : 1.0 - f.x) * (offset.y > 0.5 ? f.y : 1.0 - f.y);
        vec4 c;
        vec3 n;
        ImpostorSample(min(base + offset, vec2(last)), uv, c, n);
        float w = weight * c.a;
        colour.rgb += c.rgb * w;
        colour.a += weight * c.a;
        normal += n * w;
    }
    float covered = max(colour.a, 1e-4);
    colour.rgb /= covered;
    normal = dot(normal, normal) > 1e-6 ? normalize(normal) : vec3(0.0, 1.0, 0.0);

    vec3 world = normalize(vImpostorX * normal.x + vImpostorY * normal.y + vImpostorZ * normal.z);
    float handedness = TangentHandedness(B, dFdx(worldPos), dFdy(worldPos), dFdx(texCoord), dFdy(texCoord));

    surface.baseColor = vec4(colour.rgb, colour.a);
    surface.normal = vec3(dot(world, T), dot(world, B * handedness), dot(world, N));
    surface.metallic = 0.0;
    surface.roughness = 0.85;
    surface.occlusion = 1.0;
    surface.emission = vec3(0.0);
}
