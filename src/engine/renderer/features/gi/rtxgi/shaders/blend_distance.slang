#include "shard_rtxgi.hlsli"

#define RTXGI_DDGI_BLEND_RADIANCE 0
// Both atlases have the engine's one tile size : 14 interior texels and the border (kRTXGIProbeTexels in rtxgi_volume.hpp)
#define RTXGI_DDGI_PROBE_NUM_TEXELS 16
#define RTXGI_DDGI_PROBE_NUM_INTERIOR_TEXELS 14
// The ray count is the volume's, known at run time : no group shared cache sized for it
#define RTXGI_DDGI_BLEND_SHARED_MEMORY 0
#define RTXGI_DDGI_BLEND_SCROLL_SHARED_MEMORY 0
#define RTXGI_DDGI_BLEND_RAYS_PER_PROBE 288

// The engine's entry point name (the parentheses are how it finds a compute program in a .slang file)
#define DDGIProbeBlendingCS(...) computeMain(__VA_ARGS__)
#include "../../rtxgi-sdk/shaders/ddgi/ProbeBlendingCS.hlsl"
