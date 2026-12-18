// Hierarchical-Z march (Uludag, "Hi-Z Screen-Space Cone-Traced Reflections", GPU Pro 5), shared by the SSR and the SSGI traces.
//
// The includer declares, before including this file :
//   sampler2D uHiZ (closest-depth chain, depth.glsl's reversed depth), mat4 uProjection,
//   int uFullSizeX / uFullSizeY (#define uFullSize), int uMaxSteps, int uMaxLevel, float uThickness.
// March() takes the ray in screen space (xy in pixels of the full-resolution depth, z the depth) and returns the parameter of the hit.

const float kInf = 1e30;

bool March(vec3 o, vec3 dir, float tMax, out float tHit)
{
    float pixelsPerT = max(abs(dir.x), abs(dir.y));
    if (pixelsPerT < 1e-3)
        return false;

    float tEps = 0.01 / pixelsPerT;

    ivec2 startPix = clamp(ivec2(o.xy), ivec2(0), uFullSize - 1);
    vec2 startTarget = vec2(dir.x > 0.0 ? float(startPix.x + 1) : float(startPix.x), dir.y > 0.0 ? float(startPix.y + 1) : float(startPix.y));
    vec2 startAxis = vec2(abs(dir.x) > 1e-5 ? (startTarget.x - o.x) / dir.x : kInf, abs(dir.y) > 1e-5 ? (startTarget.y - o.y) / dir.y : kInf);
    float t = min(startAxis.x, startAxis.y) + tEps;

    int level = 0;

    for (int i = 0; i < uMaxSteps; i++)
    {
        if (t >= tMax)
            return false;

        vec3 pos = o + dir * t;
        ivec2 pix = clamp(ivec2(pos.xy), ivec2(0), uFullSize - 1);

        ivec2 levelSize = max(uFullSize >> level, ivec2(1));
        ivec2 cell = min(pix >> level, levelSize - 1);
        float closest = texelFetch(uHiZ, cell, level).r;

        ivec2 lo = cell << level;
        ivec2 hi = (cell + 1) << level;
        if (cell.x == levelSize.x - 1) hi.x = uFullSize.x;
        if (cell.y == levelSize.y - 1) hi.y = uFullSize.y;

        vec2 target = vec2(dir.x > 0.0 ? float(hi.x) : float(lo.x), dir.y > 0.0 ? float(hi.y) : float(lo.y));
        vec2 axis = vec2(abs(dir.x) > 1e-5 ? (target.x - o.x) / dir.x : kInf, abs(dir.y) > 1e-5 ? (target.y - o.y) / dir.y : kInf);
        float tBorder = min(axis.x, axis.y) + tEps;

        // Reversed depth : behind the closest surface of the cell is a smaller value
        if (pos.z <= closest)
        {
            if (level == 0)
            {
                if (LinearViewDepth(pos.z, uProjection) - LinearViewDepth(closest, uProjection) <= uThickness)
                {
                    tHit = t;
                    return true;
                }
                t = tBorder;
            }
            else
            {
                level--;
            }
            continue;
        }

        float tDepth = dir.z < -1e-12 ? (closest - o.z) / dir.z : kInf;
        if (tDepth < tBorder && tDepth < tMax)
        {
            if (level == 0)
            {
                tHit = max(tDepth, t);
                return true;
            }
            t = tDepth;
            level--;
        }
        else
        {
            t = tBorder;
            level = min(level + 1, uMaxLevel);
        }
    }

    return false;
}
