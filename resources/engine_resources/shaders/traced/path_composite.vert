#version 430 core

// The renderer's unit quad over the whole picture (traced/path_composite.frag)

layout (location = 0) in vec3 aPos;

void main()
{
    gl_Position = vec4(aPos.xy, 0.0, 1.0);
}
