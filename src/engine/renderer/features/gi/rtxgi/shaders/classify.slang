#include "shard_rtxgi.hlsli"

// The engine's entry point name (the parentheses are how it finds a compute program in a .slang file)
#define DDGIProbeClassificationCS(...) computeMain(__VA_ARGS__)
#include "../../rtxgi-sdk/shaders/ddgi/ProbeClassificationCS.hlsl"
