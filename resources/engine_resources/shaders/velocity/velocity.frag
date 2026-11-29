#version 430 core

in vec4 vCurrentClip;
in vec4 vPreviousClip;

out vec2 outVelocity;

void main()
{
    if (vPreviousClip.w <= 0.0)
    {
        outVelocity = vec2(0.0);
        return;
    }

    outVelocity = (vCurrentClip.xy / vCurrentClip.w - vPreviousClip.xy / vPreviousClip.w) * 0.5;
}
