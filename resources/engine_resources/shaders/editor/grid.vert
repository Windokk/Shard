#version 430 core

uniform mat4 uProjection;
uniform mat4 uView;

out vec3 nearPoint;
out vec3 farPoint;

const vec2 positions[3] = vec2[](
    vec2(-1.0, -1.0),
    vec2( 3.0, -1.0),
    vec2(-1.0,  3.0)
);

// Constant NDC depth means constant view depth, so the unprojected point is affine in NDC xy. Interpolating across the fullscreen triangle is exact for perspective and ortho.
vec3 Unproject(vec2 xy, float z, mat4 invViewProj)
{
    vec4 p = invViewProj * vec4(xy, z, 1.0);
    return p.xyz / p.w;
}

void main()
{
    vec2 p = positions[gl_VertexID];
    mat4 invViewProj = inverse(uProjection * uView);

    // Reversed depth : the near plane is at 1, the far plane at 0. An infinite far plane has no points : the grid then stops at kGridReach.
    const float kGridReach = 10000.0;
    bool infinite = uProjection[3][3] == 0.0 && uProjection[2][2] == 0.0;
    nearPoint = Unproject(p, 1.0, invViewProj);
    farPoint  = Unproject(p, infinite ? uProjection[3][2] / kGridReach : 0.0, invViewProj);

    gl_Position = vec4(p, 0.0, 1.0);
}
