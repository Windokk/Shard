#version 430 core

#include "../common/alpha_test.glsl"

#ifdef ALPHA_TEST
in vec2 texCoord;
#endif

void main() {
#ifdef ALPHA_TEST
    AlphaTest(texCoord);
#endif
}
