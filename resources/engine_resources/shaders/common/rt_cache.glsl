// Hardware ray traced GI, accumulation in the world (RTManager, docs/design/realtime-gi.md). The light each frame's rays find is added up in cells laid on the surfaces, a few pixels
// wide : the pixels of a cell pool their rays, and a cell keeps its light while it is off screen. A pixel that comes into view starts from there instead of from its own ray.
// A hash table : the key says which cell, its slot is one of the few that follow the key's own. Include rt_gbuffer.glsl first.

struct CacheCell
{
    uint key;           // 0 : the slot is free
    uint touched;       // the frame rays were last added
    uint sumR;          // what this frame adds, in fixed point
    uint sumG;
    uint sumB;
    uint sumSky;
    uint sumSquare;     // of the brightness
    uint count;
    vec4 mean;          // rgb the light, a the share of the sky
    vec4 stats;         // mean square of the brightness, rays behind the mean
};

layout(std430, binding = 14) buffer RadianceCache { CacheCell cacheCells[]; };

uniform vec3 uCacheOrigin;      // of the positions of this frame, in the frame the cells are laid in
uniform float uCacheCellScale;  // width of a cell for each unit of distance to the camera

const uint CACHE_SLOTS = 1u << 18;      // RTManager::kCacheCells
const uint CACHE_PROBES = 8u;
const float CACHE_MIN_CELL = 0.02;
const float CACHE_LIGHT_SCALE = 256.0;
const float CACHE_SQUARE_SCALE = 64.0;

uint CacheHash(uint value)
{
    value = value * 747796405u + 2891336453u;
    uint word = ((value >> ((value >> 28u) + 4u)) ^ value) * 277803737u;
    return (word >> 22u) ^ word;
}

// The size doubles with the distance, so that a cell covers about as many pixels wherever it is
float CacheCellSize(vec3 position, out uint level)
{
    float wanted = max(distance(position, uCameraPosition) * uCacheCellScale, CACHE_MIN_CELL);
    level = uint(log2(wanted / CACHE_MIN_CELL));
    return CACHE_MIN_CELL * float(1u << level);
}

// `position` may lie a little off the surface's pixel ; surfaces facing other ways do not share a cell
uint CacheKey(vec3 position, vec3 normal, float size, uint level, out uint slot)
{
    ivec3 cell = ivec3(floor((position + uCacheOrigin) / size));
    vec3 axis = abs(normal);
    uint face = axis.x >= axis.y && axis.x >= axis.z ? (normal.x >= 0.0 ? 0u : 1u)
              : axis.y >= axis.z ? (normal.y >= 0.0 ? 2u : 3u) : (normal.z >= 0.0 ? 4u : 5u);

    uint hash = CacheHash(uint(cell.x) + CacheHash(uint(cell.y) + CacheHash(uint(cell.z) + CacheHash(level * 8u + face))));
    slot = hash & (CACHE_SLOTS - 1u);
    // A second, unrelated hash tells the cells of a same slot apart
    uint key = CacheHash(hash ^ (uint(cell.x) * 73856093u + uint(cell.y) * 19349663u + uint(cell.z) * 83492791u + face));
    return key == 0u ? 1u : key;
}
