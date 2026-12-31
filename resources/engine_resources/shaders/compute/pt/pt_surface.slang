// The surface a pixel of the G-buffer holds, as a path starts on it : shared by the path tracer and by the reservoir passes (compute/rtxdi).
// Needs pt_glsl.slang and pt_scene.slang.

[[vk::binding(60, 0)]] Sampler2D uDepth;
[[vk::binding(61, 0)]] Sampler2D uNormals;          // octahedral : shading, then the vertices'
[[vk::binding(62, 0)]] Sampler2D uAlbedo;           // sRGB encoded in a linear texture
[[vk::binding(66, 0)]] Sampler2D uMaterial;         // emission, metallic
[[vk::binding(67, 0)]] Sampler2D uBaked;            // .a : roughness
[[vk::binding(68, 0)]] Sampler2D uExtra;            // .g : clear coat, .b : its roughness

static const int PIXEL_SKY = 0;
static const int PIXEL_SURFACE = 1;
static const int PIXEL_BROKEN = 2;                  // a normal that is not one

// Where the traced geometry stands in front of the drawn one (terrain that morphs, coarser levels of detail, wind), a ray leaving the drawn surface would start
// under it and find it dark. The path then starts from the traced surface. Nothing drawn can stand between the camera and the pixel's surface, so what a short ray
// finds there is that difference.
void StandOnTracedSurface(inout Surface s, float3 incoming, float viewDistance, float offset)
{
    float back = min(0.02 + 0.02 * viewDistance, 0.5 * viewDistance);
    float3 origin = s.position - incoming * back;
    Hit hit;
    if (!TraceClosest(origin, incoming, back - offset, hit) || uMaterials[hit.triangle.geometry.material].glass.x >= 0.5)
        return;

    float3x3 toWorld = float3x3(hit.objectToWorld);
    float3 face = normalize(cross(mul(toWorld, Position(hit.triangle, 1) - Position(hit.triangle, 0)), mul(toWorld, Position(hit.triangle, 2) - Position(hit.triangle, 0))));
    s.position = origin + incoming * hit.t;
    s.geometricNormal = dot(face, incoming) > 0.0 ? -face : face;
}

float3 PositionFromDepth(float4x4 invViewProjection, float2 uv, float depth)
{
    float4 position = mul(invViewProjection, float4(uv * 2.0 - 1.0, max(depth, 1e-12), 1.0));
    return position.xyz / position.w;
}

// PIXEL_* ; with a surface, the direction it is seen along and how far a ray leaving it starts
int LoadPrimary(int2 at, float2 size, float4x4 invViewProjection, float3 cameraPosition, bool standOnTraced, out Surface s, out float3 incoming, out float offset)
{
    s = (Surface)0;
    incoming = float3(0.0, 0.0, -1.0);
    offset = 0.0;

    int3 pixel = int3(at, 0);
    float depth = uDepth.Load(pixel).r;
    if (depth <= 0.0)
        return PIXEL_SKY;
    float4 normals = uNormals.Load(pixel);
    if (any(isnan(normals)) || any(isinf(normals)))
        return PIXEL_BROKEN;

    float4 material = uMaterial.Load(pixel);
    float4 extra = uExtra.Load(pixel);

    s.position = PositionFromDepth(invViewProjection, (float2(at) + 0.5) / size, depth);
    s.normal = OctDecode(normals.xy);
    s.geometricNormal = OctDecode(normals.zw);
    s.coatNormal = s.geometricNormal;
    s.albedo = SRGBToLinear(uAlbedo.Load(pixel).rgb);
    s.roughness = uBaked.Load(pixel).a;
    s.metallic = material.a;
    s.emission = material.rgb;
    s.coat = extra.gb;
    s.glass = float4(0.0);      // glass is drawn forward, over the result
    s.ior = 1.5;
    s.attenuation = float3(1.0);
    s.leaving = false;
    s.area = 0.0;
    s.listed = false;

    // Further from the camera, the depth says less exactly where the surface is
    float3 toSurface = s.position - cameraPosition;
    float viewDistance = length(toSurface);
    incoming = toSurface / max(viewDistance, 1e-6);
    offset = 1e-3 + 1e-4 * viewDistance;
    if (standOnTraced)
        StandOnTracedSurface(s, incoming, viewDistance, offset);
    return PIXEL_SURFACE;
}
