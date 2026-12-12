#version 430 core

in vec2 vNdc;

out vec2 outVelocity;

uniform mat4 uInvViewProjection;
uniform mat4 uPrevViewProjection;
uniform bool uOrthographic;

void main()
{
    // Depth is reversed : 1 is the near plane. The background of a perspective view is a direction, taken from two points of the ray (the far plane may be at
    // infinity) ; an orthographic view has a finite far plane, at 0.
    vec4 nearPoint = uInvViewProjection * vec4(vNdc, 1.0, 1.0);
    vec4 farPoint = uInvViewProjection * vec4(vNdc, uOrthographic ? 0.0 : 0.5, 1.0);
    vec3 farPosition = farPoint.xyz / farPoint.w;

    vec4 background = uOrthographic ? vec4(farPosition, 1.0) : vec4(farPosition - nearPoint.xyz / nearPoint.w, 0.0);
    vec4 previousClip = uPrevViewProjection * background;

    outVelocity = previousClip.w > 0.0 ? (vNdc - previousClip.xy / previousClip.w) * 0.5 : vec2(0.0);
}
