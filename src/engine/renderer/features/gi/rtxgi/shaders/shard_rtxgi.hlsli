// How the engine compiles the probe shaders of the NVIDIA RTXGI-DDGI SDK (rtxgi-sdk/shaders/ddgi), unmodified : slangc, through the wrappers of this folder.
// CMake copies them to engine_resources/shaders/compute/rtxgi, and the SDK to engine_resources/shaders/rtxgi-sdk (cmake/ShardRTXGI.cmake).
// Bound resources, no bindless : the bindings are the image and storage buffer units of RTXGIVolume (rtxgi_volume.cpp).

#define HLSL 1
#define __spirv__ 1
#define RTXGI_DDGI_RESOURCE_MANAGEMENT 0
#define RTXGI_DDGI_SHADER_REFLECTION 0
#define RTXGI_DDGI_BINDLESS_RESOURCES 0
#define RTXGI_DDGI_USE_SHADER_CONFIG_FILE 0
#define RTXGI_COORDINATE_SYSTEM 2           // right handed, Y up : the same value as the CPU side
#define RTXGI_DDGI_DEBUG_PROBE_INDEXING 0
#define RTXGI_DDGI_DEBUG_OCTAHEDRAL_INDEXING 0
#define RTXGI_DDGI_DEBUG_BORDER_COPY_INDEXING 0

// The engine has no push constants : the SDK reads its root constants from this block instead. One volume per dispatch, so its index is always 0.
#define RTXGI_PUSH_CONSTS_TYPE 2
#define RTXGI_DECLARE_PUSH_CONSTS 0
#define RTXGI_PUSH_CONSTS_VARIABLE_NAME kShardDDGI
#define RTXGI_PUSH_CONSTS_FIELD_DDGI_VOLUME_INDEX_NAME volumeIndex
#define RTXGI_PUSH_CONSTS_FIELD_DDGI_REDUCTION_INPUT_SIZE_X_NAME reductionX
#define RTXGI_PUSH_CONSTS_FIELD_DDGI_REDUCTION_INPUT_SIZE_Y_NAME reductionY
#define RTXGI_PUSH_CONSTS_FIELD_DDGI_REDUCTION_INPUT_SIZE_Z_NAME reductionZ
struct ShardDDGIConstants { uint volumeIndex; uint reductionX; uint reductionY; uint reductionZ; };
static const ShardDDGIConstants kShardDDGI = { 0, 0, 0, 0 };

#define VOLUME_CONSTS_REGISTER 8
#define VOLUME_CONSTS_SPACE 0
#define RAY_DATA_REGISTER 0
#define RAY_DATA_SPACE 0
#define OUTPUT_REGISTER 1
#define OUTPUT_SPACE 0
#define PROBE_DATA_REGISTER 2
#define PROBE_DATA_SPACE 0
#define PROBE_VARIABILITY_REGISTER 3
#define PROBE_VARIABILITY_SPACE 0
