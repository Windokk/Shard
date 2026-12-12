// The pages of a tiled surface as a fragment shader sees them : the channels the owner supplies beside the heights (TiledSurfaceDesc::channels), and where the
// fragment is on the ground. Included by mesh/lit.frag, for CustomSurface to use. On anything that is not a tiled surface (the material on a mesh, a preview)
// there is no data : the functions answer zeros, so that a shader compiles and draws in both cases.
#ifdef TILED_SURFACE

// mesh/lit.vert declares the same three, in the same order and at the same place among its outputs (Vulkan links the stages in order)
flat in int vTiledLayer;             // the page under the fragment, -1 while none is loaded
in vec2 vTiledTexel;                 // position in that page, in samples
in vec4 vTiledUpHeight;

layout(binding = 16) uniform sampler2DArray uTiledChannel0;
layout(binding = 17) uniform sampler2DArray uTiledChannel1;
layout(binding = 18) uniform sampler2DArray uTiledChannel2;
layout(binding = 19) uniform sampler2DArray uTiledChannel3;

bool TiledHasData() { return vTiledLayer >= 0; }
// In samples of the page : floor() is the sample before the fragment, fract() how far it is towards the next one
vec2 TiledTexelPosition() { return vTiledTexel; }
// The up of the reference surface (not the normal of the relief : dot(N, TiledUp()) is the slope), and the height above it in metres
vec3 TiledUp() { return normalize(vTiledUpHeight.xyz); }
float TiledHeightAboveReference() { return vTiledUpHeight.w; }

vec4 TiledFetch(int channel, ivec3 texel)
{
    if (channel == 0) return texelFetch(uTiledChannel0, texel, 0);
    if (channel == 1) return texelFetch(uTiledChannel1, texel, 0);
    if (channel == 2) return texelFetch(uTiledChannel2, texel, 0);
    return texelFetch(uTiledChannel3, texel, 0);
}

// The sample `offset` samples after the one before the fragment, unfiltered : for indices, which must not be blended
vec4 TiledTexel(int channel, ivec2 offset)
{
    if (vTiledLayer < 0)
        return vec4(0.0);
    ivec2 last = textureSize(uTiledChannel0, 0).xy - 1;
    return TiledFetch(channel, ivec3(clamp(ivec2(floor(vTiledTexel)) + offset, ivec2(0), last), vTiledLayer));
}

// Filtered between the four samples around the fragment : for weights and other quantities
vec4 TiledSample(int channel)
{
    if (vTiledLayer < 0)
        return vec4(0.0);
    vec2 f = fract(vTiledTexel);
    return mix(mix(TiledTexel(channel, ivec2(0, 0)), TiledTexel(channel, ivec2(1, 0)), f.x),
               mix(TiledTexel(channel, ivec2(0, 1)), TiledTexel(channel, ivec2(1, 1)), f.x), f.y);
}

#else

bool TiledHasData() { return false; }
vec2 TiledTexelPosition() { return vec2(0.0); }
vec3 TiledUp() { return vec3(0.0, 1.0, 0.0); }
float TiledHeightAboveReference() { return 0.0; }
vec4 TiledTexel(int channel, ivec2 offset) { return vec4(0.0); }
vec4 TiledSample(int channel) { return vec4(0.0); }

#endif
