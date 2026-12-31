// What a path found where its diffuse ray landed, for ReSTIR GI to reuse (compute/rtxdi). Needs pt_glsl.slang.

struct SecondarySample
{
    float3 position;
    uint normal;            // octahedral, 2 x 16 bits
    float3 radiance;        // leaving it towards the first surface, its own emission left out
    float pdf;              // of the ray, per solid angle, the choice of the diffuse lobe included ; 0 : no sample
};

uint PackNormal(float3 n)
{
    uint2 u = uint2(saturate(OctEncode(n) * 0.5 + 0.5) * 65535.0 + 0.5);
    return u.x | (u.y << 16);
}

float3 UnpackNormal(uint v)
{
    return OctDecode(float2(v & 0xFFFF, v >> 16) / 65535.0 * 2.0 - 1.0);
}
