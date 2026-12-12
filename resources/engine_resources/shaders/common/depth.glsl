// The depth of a view, as the engine writes it (engine/renderer/rhi/depth_convention.hpp) : reversed Z in [0, 1], 1 at the near plane, 0 at the far plane or at
// infinity. The NDC z of a depth value is the value itself. Shadow maps are not concerned : they run the other way (0 near, 1 far).

// Nothing was drawn there : the sky
bool IsEmptyDepth(float depth)
{
    return depth <= 0.0;
}

// The depth to reconstruct a position from. An empty pixel of an infinite projection would be a point at infinity : it is taken very far instead.
float FiniteDepth(float depth)
{
    return max(depth, 1e-12);
}

// The position, in the space `invProjection` goes back to, of the pixel at `uv` with this depth
vec3 PositionFromDepth(vec2 uv, float depth, mat4 invProjection)
{
    vec4 position = invProjection * vec4(uv * 2.0 - 1.0, FiniteDepth(depth), 1.0);
    return position.xyz / position.w;
}

// The distance along the view axis, positive. Works for perspective (finite and infinite) and orthographic projections.
float LinearViewDepth(float depth, mat4 projection)
{
    if (projection[3][3] != 0.0)   // orthographic : depth is affine in view z
        return (projection[3][2] - depth) / projection[2][2];
    return projection[3][2] / max(depth + projection[2][2], 1e-12);
}
