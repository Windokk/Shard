#version 430 core
layout (triangles) in;
layout (triangle_strip, max_vertices=18) out;

uniform mat4 shadowMatrices[6];
uniform int cubeIndex;

out vec4 FragPos; // FragPos from GS (output per emitvertex)
#ifdef ALPHA_TEST
in vec2 geomTexCoord[];
out vec2 texCoord;
#endif

void main()
{
    for(int face = 0; face < 6; ++face)
    {
        gl_Layer = cubeIndex * 6 + face; // built-in variable that specifies to which face we render.
        for(int i = 0; i < 3; ++i) // for each triangle vertex
        {
            FragPos = gl_in[i].gl_Position;
#ifdef ALPHA_TEST
            texCoord = geomTexCoord[i];
#endif
            gl_Position = shadowMatrices[face] * FragPos;
            EmitVertex();
        }    
        EndPrimitive();
    }
}