// What a ray query hit in the traced scene (engine/renderer/features/raytracing/traced_scene) : its triangle, read from the mesh's own buffers, and its material.
// The includer enables GL_EXT_ray_query, GL_EXT_buffer_reference, GL_EXT_buffer_reference_uvec2 and GL_ARB_bindless_texture, includes common/raytracing_types.glsl
// and common/normal_map.glsl, declares `accelerationStructureEXT uTracedScene`, and defines TRACED_GEOMETRY_BINDING, TRACED_MATERIAL_BINDING and the units of the
// atlas of tile surfaces, TRACED_SURFACE_COLOR_UNIT and TRACED_SURFACE_NORMAL_UNIT.

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer TracedWords { uint words[]; };

// std430 twin of GPUTracedGeometry (traced_scene.hpp)
struct TracedGeometry
{
    uvec2 vertices;
    uvec2 indices;
    uint stride;
    uint normalOffset;
    uint uvOffset;
    uint tangentOffset;
    uint material;
    uint square;            // of the atlas where the surface's look is baked. TRACED_NONE : the material's parameters say it
    uvec2 grid;             // with a square : the vertices of the tile's grid, (u, v) first
    uint gridStride;
    uint padding;
};

layout(std430, binding = TRACED_GEOMETRY_BINDING) readonly buffer TracedGeometries { TracedGeometry tracedGeometries[]; };
layout(std430, binding = TRACED_MATERIAL_BINDING) readonly buffer TracedMaterials { GPUMaterial tracedMaterials[]; };

// A tiled surface's shader, drawn once per tile and flat into a square of these (mesh/lit.frag, SHARD_SURFACE_BAKE)
layout(binding = TRACED_SURFACE_COLOR_UNIT) uniform sampler2D uTracedSurfaceColor;      // albedo (sRGB encoded), roughness
layout(binding = TRACED_SURFACE_NORMAL_UNIT) uniform sampler2D uTracedSurfaceNormal;    // the bent normal in the vertices' frame, metallic

const uint TRACED_NONE = 0xFFFFFFFFu;
const float TRACED_SQUARE = 64.0;       // texels of a side : TracedScene::kSquare

float TracedFloat(TracedWords data, uint word) { return uintBitsToFloat(data.words[word]); }
vec2 TracedVec2(TracedWords data, uint word) { return vec2(TracedFloat(data, word), TracedFloat(data, word + 1u)); }
vec3 TracedVec3(TracedWords data, uint word) { return vec3(TracedVec2(data, word), TracedFloat(data, word + 2u)); }

struct TracedTriangle
{
    TracedGeometry geometry;
    uvec3 corners;          // the word each vertex starts at
    vec3 weights;           // of the corners at the hit
};

TracedTriangle TracedTriangleOf(int customIndex, int geometryIndex, int primitive, vec2 barycentrics)
{
    TracedTriangle triangle;
    triangle.geometry = tracedGeometries[customIndex + geometryIndex];
    TracedWords indices = TracedWords(triangle.geometry.indices);
    triangle.corners = uvec3(indices.words[primitive * 3], indices.words[primitive * 3 + 1], indices.words[primitive * 3 + 2]) * triangle.geometry.stride;
    triangle.weights = vec3(1.0 - barycentrics.x - barycentrics.y, barycentrics);
    return triangle;
}

vec2 TracedCornerUV(TracedTriangle triangle, int corner)
{
    if (triangle.geometry.uvOffset == TRACED_NONE)
        return vec2(0.0);
    return TracedVec2(TracedWords(triangle.geometry.vertices), triangle.corners[corner] + triangle.geometry.uvOffset);
}

vec2 TracedUV(TracedTriangle triangle)
{
    return TracedCornerUV(triangle, 0) * triangle.weights.x + TracedCornerUV(triangle, 1) * triangle.weights.y + TracedCornerUV(triangle, 2) * triangle.weights.z;
}

// The attribute at `offset` interpolated, in the mesh's own space
vec3 TracedAttribute(TracedTriangle triangle, uint offset, vec3 missing)
{
    if (offset == TRACED_NONE)
        return missing;
    TracedWords vertices = TracedWords(triangle.geometry.vertices);
    return TracedVec3(vertices, triangle.corners.x + offset) * triangle.weights.x + TracedVec3(vertices, triangle.corners.y + offset) * triangle.weights.y
         + TracedVec3(vertices, triangle.corners.z + offset) * triangle.weights.z;
}

// Positions are the first three floats of a vertex
vec3 TracedPosition(TracedTriangle triangle, int corner)
{
    return TracedVec3(TracedWords(triangle.geometry.vertices), triangle.corners[corner]);
}

// Where a hit on a tile is in the atlas : its place on the grid, inside its square
vec2 TracedSurfaceCoordinates(TracedTriangle triangle)
{
    TracedWords grid = TracedWords(triangle.geometry.grid);
    uvec3 vertices = triangle.corners / triangle.geometry.stride;
    vec2 uv = TracedVec2(grid, vertices.x * triangle.geometry.gridStride) * triangle.weights.x
            + TracedVec2(grid, vertices.y * triangle.geometry.gridStride) * triangle.weights.y
            + TracedVec2(grid, vertices.z * triangle.geometry.gridStride) * triangle.weights.z;

    float side = float(textureSize(uTracedSurfaceColor, 0).x);
    uint perSide = uint(side / TRACED_SQUARE);
    vec2 origin = vec2(triangle.geometry.square % perSide, triangle.geometry.square / perSide) * TRACED_SQUARE;
    return (origin + clamp(uv * TRACED_SQUARE, vec2(0.5), vec2(TRACED_SQUARE - 0.5))) / side;   // never a neighbour's texel
}

vec3 TracedSRGBToLinear(vec3 c)
{
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

// The mip level a ray cone asks of a texture (Akenine-Moller et al., "Improved Shader and Texture Level of Detail Using Ray Cones").
// `uvArea` and `worldArea` are the doubled areas of the triangle, `coneWidth` the width of the cone at the hit.
float TracedTextureLod(uvec2 handle, float uvArea, float worldArea, float coneWidth, float normalDotRay)
{
    vec2 size = vec2(textureSize(sampler2D(handle), 0));
    float texels = uvArea * size.x * size.y;
    return 0.5 * log2(max(texels, 1e-12) / max(worldArea, 1e-12)) + log2(max(coneWidth, 1e-12) / max(abs(normalDotRay), 1e-4));
}

// The alpha test of a candidate hit : masked materials only, translucent ones are let through (a primary ray sees what the G-buffer holds)
bool TracedPassesAlpha(TracedTriangle triangle)
{
    GPUMaterial material = tracedMaterials[triangle.geometry.material];
    if ((material.flags & MAT_ALPHA_TESTED_BIT) == 0u)
        return true;
    if ((material.flags & MAT_MASKED_BIT) == 0u)
        return false;

    float alpha = material.albedo.a * material.opacity;
    vec2 uv = TracedUV(triangle);
    if ((material.textureFlags & TEX_ALBEDO_BIT) != 0u)
        alpha *= textureLod(sampler2D(material.albedoTex), uv, 0.0).a;
    if ((material.textureFlags & TEX_OPACITY_BIT) != 0u)
        alpha *= textureLod(sampler2D(material.opacityTex), uv, 0.0).r;
    return alpha >= material.alphaCutoff;
}

struct TracedSurface
{
    bool hit;
    float t;
    uint instance;
    uint material;
    vec3 position;          // render space
    vec3 normal;            // the vertex normals interpolated, towards the ray's side
    vec3 shadingNormal;     // with the normal map
    vec3 albedo;            // linear
};

// The first surface the raster would show along the ray : masked texels and, on single-sided materials, back faces are passed through.
// `coneSpread` is the angle of the ray cone (a pixel's, for a primary ray), which picks the mips. Nothing is looked for beyond `farthest`.
TracedSurface TracePrimary(vec3 origin, vec3 direction, float farthest, float coneSpread)
{
    TracedSurface surface = TracedSurface(false, 0.0, 0u, 0u, vec3(0.0), vec3(0.0), vec3(0.0), vec3(0.0));
    float nearest = 0.0;

    for (int step = 0; step < 16; step++)
    {
        rayQueryEXT query;
        rayQueryInitializeEXT(query, uTracedScene, gl_RayFlagsNoneEXT, 0xFF, origin, nearest, direction, farthest);
        while (rayQueryProceedEXT(query))
        {
            if (rayQueryGetIntersectionTypeEXT(query, false) != gl_RayQueryCandidateIntersectionTriangleEXT)
                continue;
            TracedTriangle candidate = TracedTriangleOf(rayQueryGetIntersectionInstanceCustomIndexEXT(query, false),
                rayQueryGetIntersectionGeometryIndexEXT(query, false), rayQueryGetIntersectionPrimitiveIndexEXT(query, false),
                rayQueryGetIntersectionBarycentricsEXT(query, false));
            if (TracedPassesAlpha(candidate))
                rayQueryConfirmIntersectionEXT(query);
        }
        if (rayQueryGetIntersectionTypeEXT(query, true) == gl_RayQueryCommittedIntersectionNoneEXT)
            return surface;

        TracedTriangle triangle = TracedTriangleOf(rayQueryGetIntersectionInstanceCustomIndexEXT(query, true),
            rayQueryGetIntersectionGeometryIndexEXT(query, true), rayQueryGetIntersectionPrimitiveIndexEXT(query, true),
            rayQueryGetIntersectionBarycentricsEXT(query, true));
        GPUMaterial material = tracedMaterials[triangle.geometry.material];
        mat4x3 objectToWorld = rayQueryGetIntersectionObjectToWorldEXT(query, true);
        mat4x3 worldToObject = rayQueryGetIntersectionWorldToObjectEXT(query, true);
        float t = rayQueryGetIntersectionTEXT(query, true);

        vec3 e1 = mat3(objectToWorld) * (TracedPosition(triangle, 1) - TracedPosition(triangle, 0));
        vec3 e2 = mat3(objectToWorld) * (TracedPosition(triangle, 2) - TracedPosition(triangle, 0));
        vec3 face = cross(e1, e2);      // counter-clockwise is the front, as the raster has it
        bool front = dot(face, direction) < 0.0;
        if (!front && (material.flags & MAT_DOUBLE_SIDED_BIT) == 0u)
        {
            nearest = t + max(t * 1e-5, 1e-5);
            continue;
        }

        // A normal goes by the inverse transpose : the row vector times the inverse
        vec3 normal = normalize(TracedAttribute(triangle, triangle.geometry.normalOffset, vec3(0.0, 1.0, 0.0)) * mat3(worldToObject));
        if (!front)
            normal = -normal;

        vec2 uv = TracedUV(triangle);
        vec2 duv1 = TracedCornerUV(triangle, 1) - TracedCornerUV(triangle, 0);
        vec2 duv2 = TracedCornerUV(triangle, 2) - TracedCornerUV(triangle, 0);
        float uvArea = abs(duv1.x * duv2.y - duv2.x * duv1.y);
        float worldArea = length(face);
        float coneWidth = coneSpread * t;
        float normalDotRay = dot(face / max(worldArea, 1e-12), direction);

        vec3 albedo = material.albedo.rgb;
        if ((material.textureFlags & TEX_ALBEDO_BIT) != 0u)
            albedo *= textureLod(sampler2D(material.albedoTex), uv,
                TracedTextureLod(material.albedoTex, uvArea, worldArea, coneWidth, normalDotRay)).rgb;

        vec3 shadingNormal = normal;
        if ((material.textureFlags & TEX_NORMAL_BIT) != 0u && triangle.geometry.tangentOffset != TRACED_NONE)
        {
            vec3 tangent = mat3(objectToWorld) * TracedAttribute(triangle, triangle.geometry.tangentOffset, vec3(1.0, 0.0, 0.0));
            tangent = normalize(tangent - normal * dot(normal, tangent));
            vec3 bitangent = cross(normal, tangent);
            bitangent *= TangentHandedness(bitangent, e1, e2, duv1, duv2);
            vec4 texel = textureLod(sampler2D(material.normalTex), uv,
                TracedTextureLod(material.normalTex, uvArea, worldArea, coneWidth, normalDotRay));
            shadingNormal = normalize(mat3(tangent, bitangent, normal) * DecodeTangentNormal(texel, material.attenuation.w));
        }

        if (triangle.geometry.square != TRACED_NONE)
        {
            vec2 at = TracedSurfaceCoordinates(triangle);
            albedo = TracedSRGBToLinear(textureLod(uTracedSurfaceColor, at, 0.0).rgb);
            vec3 bent = textureLod(uTracedSurfaceNormal, at, 0.0).rgb * 2.0 - 1.0;
            vec3 tangent = mat3(objectToWorld) * TracedAttribute(triangle, triangle.geometry.tangentOffset, vec3(1.0, 0.0, 0.0));
            tangent = normalize(tangent - normal * dot(normal, tangent));
            shadingNormal = normalize(tangent * bent.x + cross(normal, tangent) * bent.y + normal * bent.z);
        }

        surface.hit = true;
        surface.t = t;
        surface.instance = uint(rayQueryGetIntersectionInstanceIdEXT(query, true));
        surface.material = triangle.geometry.material;
        surface.position = origin + direction * t;
        surface.normal = normal;
        surface.shadingNormal = shadingNormal;
        surface.albedo = albedo;
        return surface;
    }
    return surface;
}
