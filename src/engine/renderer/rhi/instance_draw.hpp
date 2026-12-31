#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

namespace Shard::Engine::Rendering {

    class StorageBuffer;

    // How the instances of a batch move in their vertex shader, the same in every pass. As shaders/common/instancing.glsl declares it, ahead of the transforms.
    struct InstanceMotion {
        glm::vec4 wind{ 0.0f };     // sway of the top in metres, the lowest point of the mesh, 1 / its height, the batch's place in the gusts (radians)
        glm::vec4 fade{ 0.0f };     // the distance to the camera where an instance starts to shrink, the one where it is gone (0 : no fade), the wind mode, 1 for foliage
        bool IsFoliage() const { return fade.w > 0.5f; }    // drawn and lit as grass, whether the wind moves it or not
    };

    // What changes from a frame to the next for every instance batch
    struct InstanceFrame {
        float time = 0.0f;          // seconds, what the wind follows
        float previousTime = 0.0f;  // at the frame before, for the motion vectors
        float windScale = 1.0f;     // render.wind
        float windDirection = 0.38f;    // radians from +X towards +Z, the horizontal way the gusts travel (render.wind_direction)
        glm::vec3 eye{ 0.0f };      // the main camera, relative to the render origin : what the fade is measured from, shadows included
        bool cheapFoliage = true;   // render.foliage_lighting
        static constexpr uint32_t kMaxInteractors = 8;
        glm::vec4 interactors[kMaxInteractors]{};   // what pushes the foliage aside : position relative to the render origin, radius
        uint32_t interactorCount = 0;
        // regions where the wind is not the scene's (ShardWindZone) : [0] position relative to the render origin and radius, [1] strength, direction (radians), its weight
        static constexpr uint32_t kMaxWindZones = 8;
        glm::vec4 windZones[kMaxWindZones][2]{};
        uint32_t windZoneCount = 0;
        float gust = 0.5f;          // render.wind_gust : how much the wind rises and falls from place to place, 0 to 1
        float gustScale = 90.0f;    // render.wind_gust_scale : metres between two gusts
    };

    // A patch of ground that makes its instances on the GPU (ShardInstanceField, shaders/compute/instances/generate_instances.comp) : the set holds this and no transforms.
    struct InstanceField {
        uint32_t width = 0, height = 0;
        std::vector<float> samples;     // width * height of 5 floats : the height above the batch's origin, the density, the colour of the ground
        float halfSize = 0.0f, cell = 1.0f;
        uint32_t seed = 0, pickIndex = 0, pickCount = 0;
        float scaleMin = 1.0f, scaleMax = 1.0f, alignToNormal = 0.0f, slopeMin = 0.0f, slopeMax = 90.0f;
        uint32_t cells = 0;             // per side : cells * cells candidates, the slots of the batch
    };

    // The transforms of an instance batch : a mesh drawn many times with one draw call. They are relative to the batch's origin, which is the model matrix of
    // the draw, so a change of render origin leaves them alone. Never changes once made : new instances are a new set.
    struct InstanceSet {
        std::vector<glm::mat4> transforms;
        std::shared_ptr<const InstanceField> field;     // instead of the transforms : the GPU makes them
        glm::vec3 boundsMin{ 0.0f };    // of every instance, in the batch's space : what culling tests
        glm::vec3 boundsMax{ 0.0f };
        float maxScale = 1.0f;
        InstanceMotion motion;          // the bounds hold the sway
        std::vector<glm::vec4> custom;  // four floats of the plugin's for each instance, in the order of the transforms (instance_batch_set_custom) ; empty : none
        float shadowDistance = 0.0f;    // metres from the main camera beyond which an instance casts no shadow ; 0 : no limit of its own
        uint32_t impostor = 0;          // views on a side of the baked billboard that takes the farthest level of detail ; 0 : none
    };

    // What a draw command needs to draw a set : the "INSTANCED" variant of the pass's vertex shader reads the transforms from `buffer`
    // (shaders/common/instancing.glsl). A shader without that support is drawn once per instance instead.
    struct InstanceDraw {
        static constexpr uint32_t kBinding = 30;           // instancing.glsl
        static constexpr uint32_t kVisibleBinding = 31;    // instancing.glsl : the indices of the instances a view draws
        static constexpr uint32_t kCustomBinding = 33;     // instancing.glsl : four floats of the plugin's an instance (the transforms' buffer when there are none)

        std::shared_ptr<const InstanceSet> set;
        std::shared_ptr<StorageBuffer> buffer;
        std::shared_ptr<StorageBuffer> fieldBuffer;     // the samples of a generated set
        std::shared_ptr<StorageBuffer> customBuffer;    // the set's custom data, null when it has none
        mutable bool generated = false;                 // the GPU has made the transforms of `buffer`
        uint64_t serial = 0;            // says to the passes that cache their output that the instances changed

        // for a group of batches drawn by one call (features/culling/instance_grouping.hpp), whose set holds neither transforms nor field
        struct GroupedPart {
            uint32_t first = 0;                         // where the batch starts in `buffer`
            glm::vec3 offset{ 0.0f };                   // of the batch from the group
            std::shared_ptr<const InstanceSet> set;
        };
        struct PendingField {
            std::shared_ptr<const InstanceField> field;
            std::shared_ptr<StorageBuffer> samples;
            uint32_t first = 0;
            glm::vec3 offset{ 0.0f };
        };
        uint32_t slots = 0;             // the transforms of `buffer` in use, free ones included ; 0 : a batch drawn alone
        std::shared_ptr<const std::vector<GroupedPart>> parts;
        std::shared_ptr<std::vector<PendingField>> pending;    // fields the GPU has yet to make instances of

        // for the per-instance culling (features/culling/instance_culling_manager.hpp)
        glm::vec4 sphere{ 0.0f };       // bounding sphere of the mesh : centre, radius
        uint32_t lodCount = 1;          // levels of detail of the mesh that have draw commands
        uint32_t submeshCount = 1;
        mutable uint32_t impostorLevel = 0;     // above 0 : the level that is a billboard baked from the mesh (the last one) ; 0 : none
        mutable glm::vec3 impostorCenter{ 0.0f };   // the mesh's bounds centre : the billboard turns around it

        uint32_t Count() const { return !set ? 0u : slots > 0 ? slots : set->field ? set->field->cells * set->field->cells : uint32_t(set->transforms.size()); }

        // The transforms the CPU knows, in the batch's space : for a shader that cannot read them from `buffer`
        template <typename Visit> void ForEachTransform(Visit&& visit) const
        {
            if (!parts)
            {
                for (const glm::mat4& transform : set->transforms)
                    visit(transform);
                return;
            }
            for (const GroupedPart& part : *parts)
                for (glm::mat4 transform : part.set->transforms)
                {
                    transform[3] += glm::vec4(part.offset, 0.0f);
                    visit(transform);
                }
        }
    };

    // The instances of a batch that one view draws, for one level of detail of one submesh
    struct CulledInstances {
        StorageBuffer* visible = nullptr;   // indices into the batch's transforms
        StorageBuffer* args = nullptr;      // indirect arguments, 5 words per draw
        uint32_t firstVisible = 0;
        uint32_t argsSlot = 0;
    };
}
