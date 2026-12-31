#version 430 core

// The light of the path tracer (compute/pt/path_trace.slang) into the scene target, with the G-buffer's depth so that what is drawn forward over it (glass, the sky
// box, particles) is hidden where it should be. Its vertices are path_composite.vert's.

out vec4 fragColor;

uniform sampler2D uResult;
uniform sampler2D uDepth;

void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    vec4 result = texelFetch(uResult, pixel, 0);
    float depth = texelFetch(uDepth, pixel, 0).r;

    // Nothing drawn here and no light from there : the sky box, drawn in this pass, shows
    if (depth <= 0.0 && result.rgb == vec3(0.0))
        discard;

    fragColor = vec4(result.rgb, 1.0);
    gl_FragDepth = depth;
}
