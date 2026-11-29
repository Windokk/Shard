#ifdef ALPHA_TEST
layout(binding = 0) uniform sampler2D albedo;
layout(binding = 15) uniform sampler2D opacityMask;
uniform float opacity;
uniform float alphaCutoff;

void AlphaTest(vec2 uv) {
    if (texture(albedo, uv).a * texture(opacityMask, uv).r * opacity < alphaCutoff)
        discard;
}
#endif
