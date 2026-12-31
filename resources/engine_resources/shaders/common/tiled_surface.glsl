// Tiled surfaces (terrains, planets : src/engine/renderer/features/tiled_surface). The engine compiles a variant of a geometry vertex shader with TILED_SURFACE
// defined and draws one instance of a grid per tile : this file turns a grid vertex (u, v, skirt) into a point of the surface.
//
// A shader of your own gets the same with `#include "engine:common/tiled_surface.glsl"`, then, under `#ifdef TILED_SURFACE`, what TiledSurfaceVertex returns (see
// mesh/lit.vert, which also hands the fragment shader what common/tiled_surface_material.glsl reads).
#ifdef TILED_SURFACE

// Which of the records from uTiledFirst a vertex is of. A shader that has no instances (compute/traced/bake_tile.comp) defines its own.
#ifndef TILED_INSTANCE
#define TILED_INSTANCE gl_InstanceID
#endif

// features/tiled_surface/tile_instance.hpp
struct TileInstance {
    vec4 points[9];              // the reference surface at (u, v) = (i / 2, j / 2), index j * 3 + i, relative to the render origin
    vec4 pageScaleOffset;
    vec4 textureScaleOffset;
    int pageLayer;               // -1 : no data
    float skirt;
    uint level;
    uint flags;
    float morphStart;
    float morphEnd;
    float orientation;           // -1 : u x v points into the surface, v is walked backwards so that the triangles face out
    float heightOffset;          // what the page's samples stand for : metres = offset + sample * scale
    float heightScale;
    float padding0;
    float padding1;
    float padding2;
};

layout(std430, binding = 29) readonly buffer TiledInstances { TileInstance tiledInstances[]; };
layout(binding = 30) uniform sampler2DArray uTiledHeights;
uniform int uTiledFirst;
uniform vec4 uTiledPage;         // zw : samples per side of a page, border samples
uniform vec4 uTiledEye;          // xyz : the camera in render space, w : quads per side of a tile
layout(binding = 31) uniform sampler2DArray uTiledHoles;
uniform bool uTiledHasHoles;

struct TiledVertex {
    vec3 position;               // render space
    vec3 normal;
    vec3 tangent;
    vec2 texCoord;
    int pageLayer;               // the page under the vertex, -1 while none is loaded
    vec2 texel;                  // position in that page, in samples
    vec3 up;                     // of the reference surface
    float height;                // above it, metres
};

// Where (u, v) of the tile is in its page, in samples (outside [0, 1] : in the border of the page)
vec2 TiledTexelOf(TileInstance tile, vec2 uv)
{
    float samples = uTiledPage.z, border = uTiledPage.w;
    return border + (uv * tile.pageScaleOffset.xy + tile.pageScaleOffset.zw) * (samples - 1.0 - 2.0 * border);
}

// The height above the reference surface at (u, v) of the tile
float TiledHeight(TileInstance tile, vec2 uv)
{
    if (tile.pageLayer < 0)
        return 0.0;
    float samples = uTiledPage.z;
    vec2 texel = TiledTexelOf(tile, uv);
    return tile.heightOffset + tile.heightScale * textureLod(uTiledHeights, vec3((texel + 0.5) / samples, float(tile.pageLayer)), 0.0).r;
}

// The reference surface and its derivatives at (u, v) : the biquadratic patch through the nine points, taken relative to the middle one to keep float precision
void TiledPatch(TileInstance tile, vec2 uv, out vec3 position, out vec3 du, out vec3 dv)
{
    vec3 wu = vec3(2.0 * (uv.x - 0.5) * (uv.x - 1.0), 4.0 * uv.x * (1.0 - uv.x), 2.0 * uv.x * (uv.x - 0.5));
    vec3 wv = vec3(2.0 * (uv.y - 0.5) * (uv.y - 1.0), 4.0 * uv.y * (1.0 - uv.y), 2.0 * uv.y * (uv.y - 0.5));
    vec3 dwu = vec3(4.0 * uv.x - 3.0, 4.0 - 8.0 * uv.x, 4.0 * uv.x - 1.0);
    vec3 dwv = vec3(4.0 * uv.y - 3.0, 4.0 - 8.0 * uv.y, 4.0 * uv.y - 1.0);

    vec3 centre = tile.points[4].xyz;
    position = centre;
    du = vec3(0.0);
    dv = vec3(0.0);
    for (int j = 0; j < 3; ++j) {
        vec3 a = tile.points[j * 3].xyz - centre, b = tile.points[j * 3 + 1].xyz - centre, c = tile.points[j * 3 + 2].xyz - centre;
        vec3 row = a * wu.x + b * wu.y + c * wu.z;
        position += row * wv[j];
        du += (a * dwu.x + b * dwu.y + c * dwu.z) * wv[j];
        dv += row * dwv[j];
    }
}

TiledVertex TiledSurfaceVertex(vec3 grid)
{
    TileInstance tile = tiledInstances[uTiledFirst + TILED_INSTANCE];
    bool mirrored = tile.orientation < 0.0;
    float quads = uTiledEye.w;

    // `cell` is where the vertex is in the grid, `uv` where that is on the tile
    vec2 cell = grid.xy;
    vec2 uv = mirrored ? vec2(cell.x, 1.0 - cell.y) : cell;

    vec3 position, du, dv;
    TiledPatch(tile, uv, position, du, dv);
    vec3 up = normalize(cross(du, dv)) * tile.orientation;
    float height = TiledHeight(tile, uv);

    // Geomorphing : far from the eye, the odd vertices slide onto the even ones, which is the grid of the parent tile. The distance is that of the vertex before
    // it moves, the same for the two tiles that share it, and complete where a coarser neighbour can begin : the edges meet.
    float morph = clamp((distance(position + up * height, uTiledEye.xyz) - tile.morphStart) / (tile.morphEnd - tile.morphStart), 0.0, 1.0);
    if (morph > 0.0) {
        cell -= mod(floor(cell * quads + 0.5), 2.0) / quads * morph;
        uv = mirrored ? vec2(cell.x, 1.0 - cell.y) : cell;
        TiledPatch(tile, uv, position, du, dv);
        up = normalize(cross(du, dv)) * tile.orientation;
        height = TiledHeight(tile, uv);
    }

    // The slope of the heights, by differences one page sample apart, one sided where the page ends
    float border = uTiledPage.w, perPage = uTiledPage.z - 1.0 - 2.0 * border;
    vec2 spacing = 1.0 / (perPage * tile.pageScaleOffset.xy);
    vec2 lowest = (-border / perPage - tile.pageScaleOffset.zw) / tile.pageScaleOffset.xy;
    vec2 highest = (1.0 + border / perPage - tile.pageScaleOffset.zw) / tile.pageScaleOffset.xy;
    vec2 from = max(uv - spacing, lowest), to = min(uv + spacing, highest);
    du += up * ((TiledHeight(tile, vec2(to.x, uv.y)) - TiledHeight(tile, vec2(from.x, uv.y))) / (to.x - from.x));
    dv += up * ((TiledHeight(tile, vec2(uv.x, to.y)) - TiledHeight(tile, vec2(uv.x, from.y))) / (to.y - from.y));

    TiledVertex result;
    result.normal = normalize(cross(du, dv)) * tile.orientation;
    result.tangent = normalize(du - result.normal * dot(du, result.normal));
    result.texCoord = uv * tile.textureScaleOffset.xy + tile.textureScaleOffset.zw;
    result.position = position + up * (height - (grid.z > 0.5 ? tile.skirt : 0.0));
    // A hole : a vertex that is not a number drops every triangle it belongs to, in any pass and without a change to its fragment shader
    if (uTiledHasHoles && tile.pageLayer >= 0 && texelFetch(uTiledHoles, ivec3(ivec2(floor(TiledTexelOf(tile, uv) + 0.5)), tile.pageLayer), 0).r > 0.5)
        result.position = vec3(uintBitsToFloat(0x7fc00000u));
    result.pageLayer = tile.pageLayer;
    result.texel = TiledTexelOf(tile, uv);
    result.up = up;
    result.height = height;
    return result;
}
#endif
