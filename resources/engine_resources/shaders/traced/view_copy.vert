#version 430 core

// A triangle over the whole picture (traced/view_copy.frag)

const vec2 positions[3] = vec2[](
    vec2(-1.0, -1.0),
    vec2( 3.0, -1.0),
    vec2(-1.0,  3.0)
);

out vec2 texCoords;

void main()
{
    gl_Position = vec4(positions[gl_VertexID], 0.0, 1.0);
    texCoords = positions[gl_VertexID] * 0.5 + 0.5;
}
