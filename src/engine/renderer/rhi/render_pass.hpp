#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

#include <glm/glm.hpp>

#include "engine/renderer/rhi/renderer_api.hpp"
#include "engine/renderer/rhi/graph/render_graph.hpp"
#include "engine/renderer/rhi/resources/framebuffer/framebuffer.hpp"
#include "engine/renderer/rhi/pipelines/pipeline.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh.hpp"

namespace Shard::Engine::Rendering {

    using NumericValue = std::variant<bool, float, int, glm::vec2, glm::vec3, glm::vec4, glm::mat4>;

    enum class DebugViewRole : uint8_t { None = 0, Forward, GBuffer, Lighting, WireOverlay };

    struct RenderPass{
        std::shared_ptr<Framebuffer> target = nullptr;
        bool clearColor = true;
        bool clearDepth = true;
        // What clearDepth writes : the far value of the pass's depth direction (see rhi/depth_convention.hpp), 0 for a view and 1 for a shadow map
        float clearDepthValue = 0.0f;
        std::map<std::string, NumericValue> customUniforms;
        std::map<std::string, uint64_t> customSamplers;
        bool overridePipeline = false;
        std::shared_ptr<Pipeline> customPipeline = nullptr;
        std::string shaderVariant;
        // With overridePipeline : masked materials use its ALPHA_TEST variant and bind their own parameters, so their holes stay holes.
        bool alphaTestMasked = false;
        // With overridePipeline : every material of the pass is bound (its textures and parameters), not only the masked ones' : a shader that reads them, a bake.
        bool bindMaterials = false;
        bool allowResize = true;
        bool depthPrepass = false;
        bool allowCulling = true;
        bool motionVectors = false;
        bool jitterCamera = true;
        DebugViewRole debugViewRole = DebugViewRole::None;
        // Mat4 in customUniforms to frustum-cull against instead of the camera ("lightSpaceMatrix" for shadow passes). Only used when allowCulling is false.
        std::string cullMatrixUniform;
        bool enabled = true;
        // Skips the whole pass when the hash of its inputs is unchanged. Only valid if the output is a pure function of them, camera frustum culling is not hashed.
        bool cacheOutput = false;
        // With cacheOutput : above 1 what moves on its own (swaying foliage, levels of detail that follow the camera) is drawn again that many times less often. The far cascades.
        float cacheRelaxation = 1.0f;
        uint64_t cachedStateHash = 0;
        bool hasCachedState = false;
        MemoryBarrierBit barrierAfter = MemoryBarrierBit::None;
        std::vector<DrawCommand> drawList = {};
        std::unordered_map<uint64_t, size_t> drawCommandsLookup;
        std::vector<DrawCommand>* externalDrawList = nullptr;

        // Set : the pass is this work (compute dispatches), not draws into a target. It may have no target, and no draw list.
        std::function<void()> execute;

        std::vector<PassAccess> graphAccesses;
        bool graphSideEffects = false;
        // The target has the display's size, not the scene's, which is smaller while the picture is upscaled : what is drawn over the finished picture through
        // targets of its own (the editor's outlines)
        bool displaySized = false;

        RenderPass& Reads(const std::string& resource, ResourceUsage usage = ResourceUsage::ShaderRead) { graphAccesses.push_back({resource, usage}); return *this; }
        RenderPass& Writes(const std::string& resource, ResourceUsage usage = ResourceUsage::StorageWrite) { graphAccesses.push_back({resource, usage}); return *this; }
    };
}
