// The traced scene (engine/renderer/features/raytracing/traced_scene) as the path tracer reads it : what a ray hits, and whether it hits anything.
// The twin of common/traced_hit.glsl, with the ray rules of the offline reference (common/raytracing_trace.glsl). Needs pt_glsl.slang.

// GPUTracedGeometry (traced_scene.hpp). The addresses are read as pointers.
struct Geometry
{
    float* vertices;
    uint* indices;
    uint stride;            // of a vertex, in 32-bit words, as are the offsets
    uint normalOffset;
    uint uvOffset;
    uint tangentOffset;
    uint material;
    uint square;            // of the atlas where the surface's look is baked. NONE : the material's parameters say it
    float* grid;            // with a square : the vertices of the tile's grid, (u, v) first
    uint gridStride;
    uint flags;
};
static const uint GEOMETRY_LISTS_EMITTERS = 1u;
static const uint NONE = 0xFFFFFFFFu;
static const float SQUARE = 64.0;       // texels of a side : TracedScene::kSquare

// The binding points and units here and in path_trace.slang are PathTracer's : none of the frame's own
[[vk::binding(63, 0)]] Sampler2D uSurfaceColor;         // albedo (sRGB encoded), roughness
[[vk::binding(64, 0)]] Sampler2D uSurfaceNormal;        // the bent normal in the vertices' frame, metallic
[[vk::binding(0, 4)]] Sampler2D uShardBindless2D[];
[[vk::binding(0, 1)]] RaytracingAccelerationStructure uScene;
[[vk::binding(34, 1)]] StructuredBuffer<Geometry> uGeometries;
[[vk::binding(35, 1)]] StructuredBuffer<GPUMaterial> uMaterials;

float4 SampleHandle(uint2 handle, float2 uv, float lod)
{
    return uShardBindless2D[NonUniformResourceIndex(handle.x)].SampleLevel(uv, lod);
}

float3 SRGBToLinear(float3 c)
{
    return lerp(c / 12.92, pow((c + 0.055) / 1.055, float3(2.4)), step(float3(0.04045), c));
}

struct Triangle
{
    Geometry geometry;
    uint3 corners;          // the word each vertex starts at
    float3 weights;         // of the corners at the hit
};

Triangle TriangleOf(uint record, uint primitive, float2 barycentrics)
{
    Triangle triangle;
    triangle.geometry = uGeometries[record];
    uint* indices = triangle.geometry.indices + primitive * 3;
    triangle.corners = uint3(indices[0], indices[1], indices[2]) * triangle.geometry.stride;
    triangle.weights = float3(1.0 - barycentrics.x - barycentrics.y, barycentrics);
    return triangle;
}

float2 Float2At(float* data, uint word) { return float2(data[word], data[word + 1]); }
float3 Float3At(float* data, uint word) { return float3(data[word], data[word + 1], data[word + 2]); }

float2 CornerUV(Triangle triangle, int corner)
{
    if (triangle.geometry.uvOffset == NONE)
        return float2(0.0);
    return Float2At(triangle.geometry.vertices, triangle.corners[corner] + triangle.geometry.uvOffset);
}

float2 HitUV(Triangle triangle)
{
    return CornerUV(triangle, 0) * triangle.weights.x + CornerUV(triangle, 1) * triangle.weights.y + CornerUV(triangle, 2) * triangle.weights.z;
}

// The attribute at `offset` interpolated, in the mesh's own space
float3 Attribute(Triangle triangle, uint offset, float3 missing)
{
    if (offset == NONE)
        return missing;
    float* vertices = triangle.geometry.vertices;
    return Float3At(vertices, triangle.corners.x + offset) * triangle.weights.x + Float3At(vertices, triangle.corners.y + offset) * triangle.weights.y
         + Float3At(vertices, triangle.corners.z + offset) * triangle.weights.z;
}

// Positions are the first three floats of a vertex
float3 Position(Triangle triangle, int corner)
{
    return Float3At(triangle.geometry.vertices, triangle.corners[corner]);
}

// Where a hit on a tile is in the atlas : its place on the grid, inside its square
float2 SurfaceCoordinates(Triangle triangle)
{
    float* grid = triangle.geometry.grid;
    uint3 vertices = triangle.corners / triangle.geometry.stride;
    float2 uv = Float2At(grid, vertices.x * triangle.geometry.gridStride) * triangle.weights.x
              + Float2At(grid, vertices.y * triangle.geometry.gridStride) * triangle.weights.y
              + Float2At(grid, vertices.z * triangle.geometry.gridStride) * triangle.weights.z;

    uint width, height;
    uSurfaceColor.GetDimensions(width, height);
    uint perSide = width / uint(SQUARE);
    float2 origin = float2(triangle.geometry.square % perSide, triangle.geometry.square / perSide) * SQUARE;
    return (origin + clamp(uv * SQUARE, float2(0.5), float2(SQUARE - 0.5))) / float(width);    // never a neighbour's texel
}

// Cancels the mip bias the project's samplers carry while the picture is rebuilt at a larger size : it sharpens what the screen sees, not what a path meets
static float textureLodOffset = 0.0;

// The mip level a ray cone asks of a texture (Akenine-Moller et al.). `uvArea` and `worldArea` are the doubled areas of the triangle.
float TextureLod(uint2 handle, float uvArea, float worldArea, float coneWidth, float normalDotRay)
{
    uint width, height;
    uShardBindless2D[NonUniformResourceIndex(handle.x)].GetDimensions(width, height);
    float texels = uvArea * float(width) * float(height);
    return 0.5 * log2(max(texels, 1e-12) / max(worldArea, 1e-12)) + log2(max(coneWidth, 1e-12) / max(abs(normalDotRay), 1e-4)) + textureLodOffset;
}

float AlphaNoise(float3 origin, float3 direction, uint primitive)
{
    uint4 v = uint4(asuint(origin.x) ^ asuint(direction.y), asuint(origin.y) ^ asuint(direction.z), asuint(origin.z) ^ asuint(direction.x), primitive);
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.w; v.y += v.z * v.x; v.z += v.x * v.y; v.w += v.y * v.z;
    v ^= v >> 16u;
    v.x += v.y * v.w; v.y += v.z * v.x; v.z += v.x * v.y; v.w += v.y * v.z;
    return float(v.x >> 8u) * (1.0 / 16777216.0);
}

// Masked materials cut at their threshold ; translucent ones are stochastic, so the average converges to the right attenuation
bool PassesAlpha(Triangle triangle, float3 origin, float3 direction, uint primitive)
{
    GPUMaterial material = uMaterials[triangle.geometry.material];
    if ((material.flags & MAT_ALPHA_TESTED_BIT) == 0u)
        return true;

    float alpha = material.albedo.a * material.opacity;
    float2 uv = HitUV(triangle);
    if ((material.textureFlags & TEX_ALBEDO_BIT) != 0u)
        alpha *= SampleHandle(material.albedoTex, uv, 0.0).a;
    if ((material.textureFlags & TEX_OPACITY_BIT) != 0u)
        alpha *= SampleHandle(material.opacityTex, uv, 0.0).r;

    if ((material.flags & MAT_MASKED_BIT) != 0u)
        return alpha >= material.alphaCutoff;
    return alpha >= AlphaNoise(origin, direction, primitive);
}

// A surface a path is on, however it was reached : the G-buffer's for the first, a ray's for the others
struct Surface
{
    float3 position;            // render space
    float3 geometricNormal;     // towards the side the path comes from
    float3 normal;              // shading
    float3 coatNormal;
    float3 albedo;              // linear
    float roughness;
    float metallic;
    float3 emission;
    float2 coat;                // amount, roughness
    float4 glass;               // transmission, thickness, attenuation distance
    float ior;
    float3 attenuation;
    bool leaving;               // a solid of glass, from inside
    float area;                 // of the triangle
    bool listed;                // the triangle is in the list of emitters
};

struct Hit
{
    Triangle triangle;
    float t;
    float3x4 objectToWorld;
    float3x4 worldToObject;
};

// The first surface the ray meets before `farthest` : texels the alpha test removes and, on single sided materials, back faces are passed through
bool TraceClosest(float3 origin, float3 direction, float farthest, out Hit hit)
{
    float nearest = 1e-4;
    for (int step = 0; step < 16; step++)
    {
        RayDesc ray;
        ray.Origin = origin;
        ray.TMin = nearest;
        ray.Direction = direction;
        ray.TMax = farthest;

        RayQuery<RAY_FLAG_NONE> query;
        query.TraceRayInline(uScene, RAY_FLAG_NONE, 0xFF, ray);
        while (query.Proceed())
        {
            if (query.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
                continue;
            uint primitive = query.CandidatePrimitiveIndex();
            Triangle candidate = TriangleOf(query.CandidateInstanceID() + query.CandidateGeometryIndex(), primitive, query.CandidateTriangleBarycentrics());
            if (PassesAlpha(candidate, origin, direction, primitive))
                query.CommitNonOpaqueTriangleHit();
        }
        if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
            return false;

        hit.triangle = TriangleOf(query.CommittedInstanceID() + query.CommittedGeometryIndex(), query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics());
        hit.t = query.CommittedRayT();
        hit.objectToWorld = query.CommittedObjectToWorld3x4();
        hit.worldToObject = query.CommittedWorldToObject3x4();

        // Counter-clockwise is the front, as the raster has it. A solid of glass keeps its far side : rays inside it leave through it.
        float3x3 toWorld = float3x3(hit.objectToWorld);
        float3 face = cross(mul(toWorld, Position(hit.triangle, 1) - Position(hit.triangle, 0)), mul(toWorld, Position(hit.triangle, 2) - Position(hit.triangle, 0)));
        GPUMaterial material = uMaterials[hit.triangle.geometry.material];
        if (dot(face, direction) > 0.0 && (material.flags & MAT_DOUBLE_SIDED_BIT) == 0u && material.glass.x * material.glass.y <= 0.0)
        {
            nearest = hit.t + max(hit.t * 1e-5, 1e-5);
            continue;
        }
        return true;
    }
    return false;
}

// Whether something stands before `farthest` : both faces block, as in the shadow maps, and glass does not
bool Occluded(float3 origin, float3 direction, float farthest)
{
    if (farthest <= 1e-4)
        return false;

    RayDesc ray;
    ray.Origin = origin;
    ray.TMin = 1e-4;
    ray.Direction = direction;
    ray.TMax = farthest;

    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    query.TraceRayInline(uScene, RAY_FLAG_NONE, 0xFF, ray);
    while (query.Proceed())
    {
        if (query.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
            continue;
        uint primitive = query.CandidatePrimitiveIndex();
        Triangle candidate = TriangleOf(query.CandidateInstanceID() + query.CandidateGeometryIndex(), primitive, query.CandidateTriangleBarycentrics());
        if (uMaterials[candidate.geometry.material].glass.x < 0.5 && PassesAlpha(candidate, origin, direction, primitive))
            query.CommitNonOpaqueTriangleHit();
    }
    return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

// The surface at a hit. `coneWidth` is the width of the ray's cone there, which picks the mips.
Surface LoadSurface(Hit hit, float3 origin, float3 direction, float coneWidth)
{
    Triangle triangle = hit.triangle;
    Geometry geometry = triangle.geometry;
    GPUMaterial material = uMaterials[geometry.material];
    float3x3 toWorld = float3x3(hit.objectToWorld);
    float3x3 toObject = float3x3(hit.worldToObject);

    float3 e1 = mul(toWorld, Position(triangle, 1) - Position(triangle, 0));
    float3 e2 = mul(toWorld, Position(triangle, 2) - Position(triangle, 0));
    float3 face = cross(e1, e2);
    float doubleArea = length(face);

    Surface surface;
    surface.position = origin + direction * hit.t;
    surface.area = 0.5 * doubleArea;
    surface.listed = (geometry.flags & GEOMETRY_LISTS_EMITTERS) != 0u;

    float3 ng = face / max(doubleArea, 1e-20);
    surface.glass = material.glass;
    surface.ior = material.ior;
    surface.attenuation = material.attenuation.rgb;
    surface.leaving = material.glass.x > 0.0 && material.glass.y > 0.0 && dot(ng, direction) > 0.0;
    if (dot(ng, direction) > 0.0)
        ng = -ng;
    surface.geometricNormal = ng;

    // A normal goes by the inverse transpose : the row vector times the inverse
    float3 n = normalize(mul(Attribute(triangle, geometry.normalOffset, float3(0.0, 1.0, 0.0)), toObject));
    if (dot(n, direction) > 0.0)
        n = -n;
    surface.coatNormal = n;
    surface.coat = float2(material.clearcoat & 0xFFFFu, material.clearcoat >> 16) / 65535.0;

    float2 uv = HitUV(triangle);
    float2 duv1 = CornerUV(triangle, 1) - CornerUV(triangle, 0);
    float2 duv2 = CornerUV(triangle, 2) - CornerUV(triangle, 0);
    float uvArea = abs(duv1.x * duv2.y - duv2.x * duv1.y);
    float normalDotRay = dot(ng, direction);

    surface.albedo = material.albedo.rgb;
    surface.roughness = material.roughness;
    surface.metallic = material.metallic;
    surface.emission = material.emissive.rgb;

    if ((material.textureFlags & TEX_ALBEDO_BIT) != 0u)
        surface.albedo *= SampleHandle(material.albedoTex, uv, TextureLod(material.albedoTex, uvArea, doubleArea, coneWidth, normalDotRay)).rgb;
    if ((material.textureFlags & TEX_METALLIC_BIT) != 0u)
        surface.metallic *= SampleHandle(material.metallicTex, uv, TextureLod(material.metallicTex, uvArea, doubleArea, coneWidth, normalDotRay)).r;
    if ((material.textureFlags & TEX_ROUGHNESS_BIT) != 0u)
        surface.roughness *= SampleHandle(material.roughnessTex, uv, TextureLod(material.roughnessTex, uvArea, doubleArea, coneWidth, normalDotRay)).r;
    if ((material.textureFlags & TEX_EMISSIVE_BIT) != 0u)
        surface.emission *= SampleHandle(material.emissiveTex, uv, TextureLod(material.emissiveTex, uvArea, doubleArea, coneWidth, normalDotRay)).rgb;

    surface.normal = n;
    if ((material.textureFlags & TEX_NORMAL_BIT) != 0u && geometry.tangentOffset != NONE)
    {
        float3 tangent = mul(toWorld, Attribute(triangle, geometry.tangentOffset, float3(1.0, 0.0, 0.0)));
        tangent = normalize(tangent - n * dot(n, tangent));
        float3 bitangent = cross(n, tangent);
        bitangent *= TangentHandedness(bitangent, e1, e2, duv1, duv2);
        float3 bent = DecodeTangentNormal(SampleHandle(material.normalTex, uv, TextureLod(material.normalTex, uvArea, doubleArea, coneWidth, normalDotRay)), material.attenuation.w);
        surface.normal = normalize(tangent * bent.x + bitangent * bent.y + n * bent.z);
    }

    if (geometry.square != NONE)
    {
        float2 at = SurfaceCoordinates(triangle);
        float4 color = uSurfaceColor.SampleLevel(at, 0.0);
        float4 normals = uSurfaceNormal.SampleLevel(at, 0.0);
        surface.albedo = SRGBToLinear(color.rgb);
        surface.roughness = color.a;
        surface.metallic = normals.a;
        float3 bent = normals.rgb * 2.0 - 1.0;
        float3 tangent = mul(toWorld, Attribute(triangle, geometry.tangentOffset, float3(1.0, 0.0, 0.0)));
        tangent = normalize(tangent - n * dot(n, tangent));
        surface.normal = normalize(tangent * bent.x + cross(n, tangent) * bent.y + n * bent.z);
    }
    return surface;
}
