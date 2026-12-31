// Radiance cascades 3D (docs/design/realtime-gi.md) : the layout every rc_*.comp and the surface shader share.
//
// Cascade n has G_n = G_0 / 2^n probes per axis spaced s_n = s_0 * 2^n, a T_n x T_n octahedral tile of directions with T_n = T_0 * 2^n, and covers the same cube as the others (centred on the camera).
// A probe cell is addressed by its world index w (the probe sits at (w + 0.5) * s_n). The storage is toroidal : slot = w mod G_n, so a camera move only gives new world indices to the cells
// that entered the window [base, base + G_n) ; the others keep their texels.
//
// Texel of a probe slot in a cascade atlas : x = (slot.x + slot.z * G) * T + dir.x, y = slot.y * T + dir.y.

#include "octahedral.glsl"

// GLSL leaves % undefined for a negative operand, and NVIDIA computes it as an unsigned one (-1 % 6 is 3, not 5) : slots of the cells with a negative index then collided with the positive ones.
// Both operands are made positive first (a world index stays within a million cells).
ivec3 RC_WrapSlot(ivec3 w, int g)
{
    return (w + ivec3(g * 1048576)) % g;
}

// The world index inside [base, base + g) that lives in this storage slot.
ivec3 RC_WorldIndex(ivec3 slot, ivec3 base, int g)
{
    return base + (slot - base + ivec3(g * 1048576)) % g;
}

ivec3 RC_SlotFromIndex(int p, int g)
{
    return ivec3(p % g, (p / g) % g, p / (g * g));
}

ivec2 RC_Texel(ivec3 slot, int g, int tile, ivec2 dir)
{
    return ivec2((slot.x + slot.z * g) * tile + dir.x, slot.y * tile + dir.y);
}

vec3 RC_ProbePos(ivec3 w, float spacing)
{
    return (vec3(w) + 0.5) * spacing;
}

bool RC_InWindow(ivec3 w, ivec3 base, int g)
{
    return all(greaterThanEqual(w, base)) && all(lessThan(w, base + ivec3(g)));
}

// The cascade 0 grid as the readers see it.
struct RCGrid
{
    ivec3 base;
    int g;
    int tile;
    float spacing;
    int shRow;      // where its probes start in the SH atlas and in the distance atlas : the far field sits under cascade 0
    int distRow;
};

// Cascade 0 results : the SH atlas (9 texels per probe, the L2 coefficients : texel (slot.x + slot.z * G, slot.y * 9 + k), k = 0 : L00 rgb + share of valid rays, then L1 y, z, x, L2 xy, yz, z2, xz, x2-y2 ; the alpha of k = 1, 2, 3 : the 27 bits of the probe's visibility of its neighbours) and the hit distance atlas (the cascade's own layout, negative behind a backface).
// The reader defines RC_FETCH_SH(texel) and RC_FETCH_DIST(texel) before including this file : imageLoad in the compute shaders, texelFetch in the surface shader.
#ifdef RC_FETCH_SH

// Cosine-weighted mean radiance (irradiance / pi, the unit of the DDGI atlas) around P for the normal N, and how much of the probes' trilinear weight was usable (0 : outside the window).
// specular : the radiance towards R, from the same SH with each band attenuated by exp(-l (l + 1) s), s growing with the roughness : a lobe as wide as the surface's, as sharp as 9 coefficients allow.
vec3 RC_Sample(RCGrid grid, vec3 P, vec3 N, vec3 R, float roughness, bool wantSpecular, out float weight, out vec3 specular)
{
    float lobe = 0.2 * roughness * roughness;
    float band1 = exp(-2.0 * lobe);
    float band2 = exp(-6.0 * lobe);
    vec3 biased = P + N * (0.45 * grid.spacing);
    vec3 q = biased / grid.spacing - 0.5;
    ivec3 b = ivec3(floor(q));
    vec3 f = q - vec3(b);

    // The weight of each of the 8 probes of the cell : trilinear, faded at the edge of the window, zero for a probe inside a surface, and for one the surface point is hidden from.
    // Two passes, weights first and light after : no array of colours to keep, NVIDIA's OpenGL compiler makes a shader with large local arrays several times slower.
    vec4 weightLow = vec4(0.0);     // probes 0 to 3
    vec4 weightHigh = vec4(0.0);    // probes 4 to 7
    int nearest = 0;
    float nearestWeight = 0.0;
    for (int i = 0; i < 8; i++)
    {
        ivec3 o = ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
        ivec3 w = b + o;
        if (!RC_InWindow(w, grid.base, grid.g))
            continue;

        vec3 tw = mix(1.0 - f, f, vec3(o));
        float wt = tw.x * tw.y * tw.z;
        if (wt <= 0.0)
            continue;

        // Fades the probes at the edge of the window, which are the ones a scroll replaces
        ivec3 edge = min(w - grid.base, grid.base + ivec3(grid.g - 1) - w);
        wt *= clamp(float(min(edge.x, min(edge.y, edge.z))) * 0.5, 0.0, 1.0);

        ivec3 slot = RC_WrapSlot(w, grid.g);
        // A probe inside a surface (most of its rays hit a back face) sees nothing
        wt *= smoothstep(0.75, 0.95, RC_FETCH_SH(ivec2(slot.x + slot.z * grid.g, grid.shRow + slot.y * 9)).a);
        if (wt <= 0.0)
            continue;

        vec3 toPoint = biased - RC_ProbePos(w, grid.spacing);
        float dist = length(toPoint);
        vec3 dir = toPoint / max(dist, 1e-5);
        ivec2 dt = clamp(ivec2((OctEncode(dir) * 0.5 + 0.5) * float(grid.tile)), ivec2(0), ivec2(grid.tile - 1));
        float hit = abs(RC_FETCH_DIST(RC_Texel(slot, grid.g, grid.tile, dt) + ivec2(0, grid.distRow)).r);
        wt *= 1.0 - smoothstep(hit * 0.85, hit * 1.1 + 0.1 * grid.spacing, dist);
        if (wt <= 0.0)
            continue;

        if (i < 4)
            weightLow[i] = wt;
        else
            weightHigh[i - 4] = wt;
        if (wt > nearestWeight)
        {
            nearest = i;
            nearestWeight = wt;
        }
    }

    // The probe that counts most is on the same side of the walls as the point : the ones it cannot see (the probe to probe visibility, 27 bits in the alpha of three rows of its SH) are left out
    vec3 sum = vec3(0.0);
    vec3 sumSpecular = vec3(0.0);
    float total = 0.0;

    if (nearestWeight > 0.0)
    {
        ivec3 on = ivec3(nearest & 1, (nearest >> 1) & 1, (nearest >> 2) & 1);
        ivec3 slotNearest = RC_WrapSlot(b + on, grid.g);
        ivec2 tn = ivec2(slotNearest.x + slotNearest.z * grid.g, grid.shRow + slotNearest.y * 9);
        ivec3 mask = ivec3(int(RC_FETCH_SH(tn + ivec2(0, 1)).a + 0.5),
                           int(RC_FETCH_SH(tn + ivec2(0, 2)).a + 0.5),
                           int(RC_FETCH_SH(tn + ivec2(0, 3)).a + 0.5));

        for (int i = 0; i < 8; i++)
        {
            float wt = i < 4 ? weightLow[i] : weightHigh[i - 4];
            if (wt <= 0.0)
                continue;
            ivec3 o = ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
            ivec3 delta = o - on + 1;
            int bit = delta.x + 3 * delta.y + 9 * delta.z;
            if ((mask[bit / 9] & (1 << (bit % 9))) == 0)
                continue;

            ivec3 slot = RC_WrapSlot(b + o, grid.g);
            ivec2 t0 = ivec2(slot.x + slot.z * grid.g, grid.shRow + slot.y * 9);
            vec3 c0 = RC_FETCH_SH(t0).rgb;
            vec3 l1y = RC_FETCH_SH(t0 + ivec2(0, 1)).rgb;
            vec3 l1z = RC_FETCH_SH(t0 + ivec2(0, 2)).rgb;
            vec3 l1x = RC_FETCH_SH(t0 + ivec2(0, 3)).rgb;
            vec3 l2xy = RC_FETCH_SH(t0 + ivec2(0, 4)).rgb;
            vec3 l2yz = RC_FETCH_SH(t0 + ivec2(0, 5)).rgb;
            vec3 l2z2 = RC_FETCH_SH(t0 + ivec2(0, 6)).rgb;
            vec3 l2xz = RC_FETCH_SH(t0 + ivec2(0, 7)).rgb;
            vec3 l2x2 = RC_FETCH_SH(t0 + ivec2(0, 8)).rgb;

            // Irradiance / pi : the cosine lobe keeps 1, 2/3 and 1/4 of the bands 0, 1 and 2 (the bands above hold almost none of it)
            vec3 irradiance = 0.282095 * c0
                            + (2.0 / 3.0) * 0.488603 * (l1y * N.y + l1z * N.z + l1x * N.x)
                            + 0.25 * (1.092548 * (l2xy * N.x * N.y + l2yz * N.y * N.z + l2xz * N.x * N.z)
                                      + 0.315392 * l2z2 * (3.0 * N.z * N.z - 1.0)
                                      + 0.546274 * l2x2 * (N.x * N.x - N.y * N.y));
            sum += max(irradiance, vec3(0.0)) * wt;

            if (wantSpecular)
            {
                vec3 glossy = 0.282095 * c0
                            + band1 * 0.488603 * (l1y * R.y + l1z * R.z + l1x * R.x)
                            + band2 * (1.092548 * (l2xy * R.x * R.y + l2yz * R.y * R.z + l2xz * R.x * R.z)
                                       + 0.315392 * l2z2 * (3.0 * R.z * R.z - 1.0)
                                       + 0.546274 * l2x2 * (R.x * R.x - R.y * R.y));
                sumSpecular += max(glossy, vec3(0.0)) * wt;
            }
            total += wt;
        }
    }

    weight = total;
    specular = total > 1e-5 ? sumSpecular / total : vec3(0.0);
    return total > 1e-5 ? sum / total : vec3(0.0);
}

// How far P is out of the cascades' window : 0 two cells or more inside it, 1 at its edge and beyond, where the far field takes over
float RC_Outside(RCGrid grid, vec3 P)
{
    vec3 q = P / grid.spacing - 0.5 - vec3(grid.base);
    vec3 edge = min(q, vec3(float(grid.g - 1)) - q);
    return 1.0 - clamp(min(edge.x, min(edge.y, edge.z)) * 0.5, 0.0, 1.0);
}

vec3 RC_SampleIrradiance(RCGrid grid, vec3 P, vec3 N, out float weight)
{
    vec3 unused;
    return RC_Sample(grid, P, N, N, 1.0, false, weight, unused);
}

#endif
