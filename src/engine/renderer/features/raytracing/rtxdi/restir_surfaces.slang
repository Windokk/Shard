// The surfaces of this frame's G-buffer, kept for the reservoir passes of this frame and of the next.

#include "restir_common.slang"
#include "../pt/pt_surface.slang"

[numthreads(8, 8, 1)]
[shader("compute")]
void computeMain(uint3 id : SV_DispatchThreadID)
{
    if (int(id.x) >= uSize.x || int(id.y) >= uSize.y)
        return;

    Surface s;
    float3 incoming;
    float offset;
    int kind = LoadPrimary(int2(id.xy), float2(uSize), uInvViewProjection, uCameraPosition, uStandOnTraced != 0, s, incoming, offset);

    StoredSurface stored = (StoredSurface)0;
    if (kind == PIXEL_SURFACE)
    {
        stored.position = s.position;
        stored.viewDepth = max(dot(s.position - uCameraPosition, uCameraForward), 1e-4);
        stored.normal = PackNormal(s.normal);
        stored.geometricNormal = PackNormal(s.geometricNormal);
        stored.albedoRoughness = PackUnorm4(float4(sqrt(s.albedo), s.roughness));
        stored.metallicCoat = PackUnorm4(float4(s.metallic, s.coat, 0.0));
    }
    uSurfaces[uSurfaceSlot * uSize.x * uSize.y + int(id.y) * uSize.x + int(id.x)] = stored;
}
