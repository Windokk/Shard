#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <glm/glm.hpp>

#include "engine/core/math/large_world.hpp"
#include "engine/renderer/rhi/instance_draw.hpp"
#include "engine/renderer/rhi/render_snapshot.hpp"

namespace Shard::Engine::Rendering {

    // Draws by one call the instance batches that share a mesh, materials and motion and stand in the same square of kCellSize metres. Their transforms go
    // one batch after the other in a buffer of the group, where each batch keeps its place for as long as it lives : a batch that comes or goes (terrain
    // streaming) writes its own range only, and a range left free holds zero matrices, which the culling skips.
    class InstanceGrouping
    {
        public:
            struct Item
            {
                const MeshProxy* proxy = nullptr;
                std::shared_ptr<InstanceDraw> draw;     // of a group ; null : a proxy of the snapshot, to be drawn as it is
            };

            // What to draw for `meshes` : the proxies that stay as they are, and one for each group. Call on the graphics thread, outside a render pass.
            const std::vector<Item>& Apply(const std::vector<MeshProxy>& meshes, const Core::WorldPosition& renderOrigin, bool enabled);

            void Clear();

        private:
            static constexpr double kCellSize = 1024.0;
            static constexpr uint32_t kMaxSlots = 1u << 19;     // the culling packs an instance's index in 20 bits
            static constexpr uint32_t kMinCapacity = 4096;

            // what the batches of a group must agree on
            struct Key
            {
                const Mesh* mesh = nullptr;
                std::vector<const Material*> materials;
                std::vector<std::string> extraPasses;
                bool castShadows = true;
                float windStrength = 0.0f, windLowest = 0.0f, windHeight = 0.0f;
                float fadeStart = 0.0f, fadeEnd = 0.0f, windMode = 0.0f, foliage = 0.0f;
                float shadowDistance = 0.0f;
                uint32_t impostor = 0;
                int64_t x = 0, y = 0, z = 0;    // the square of the world the batches stand in

                auto Tie() const
                {
                    return std::tie(mesh, materials, extraPasses, castShadows, windStrength, windLowest, windHeight, fadeStart, fadeEnd, windMode, foliage,
                                    shadowDistance, impostor, x, y, z);
                }
                bool operator<(const Key& other) const { return Tie() < other.Tie(); }
            };

            struct Group
            {
                Key key;
                MeshProxy proxy;                        // stands for the group in the renderer
                std::shared_ptr<InstanceDraw> draw;     // a new one whenever the members change
                std::shared_ptr<StorageBuffer> buffer;  // the motion, then `capacity` transforms
                std::shared_ptr<StorageBuffer> custom;  // null while no member has custom data
                std::shared_ptr<std::vector<InstanceDraw::PendingField>> pending = std::make_shared<std::vector<InstanceDraw::PendingField>>();
                InstanceMotion motion;
                Core::WorldPosition origin;
                std::unordered_set<uint64_t> members;
                std::map<uint32_t, uint32_t> holes;     // first slot -> count
                uint32_t capacity = 0;
                uint32_t used = 0;                      // slots up to the last one in use
                bool dirty = true;
            };

            struct Member
            {
                Group* group = nullptr;
                uint32_t first = 0, count = 0;
                std::shared_ptr<const InstanceSet> set;
                std::shared_ptr<Mesh> mesh;
                std::vector<std::shared_ptr<Material>> materials;
                std::vector<std::string> extraPasses;
                bool castShadows = true;
                glm::vec3 offset{ 0.0f };               // of the batch from the group's origin
                uint64_t seen = 0;
            };

            static bool CanGroup(const MeshProxy& proxy);
            void Add(const MeshProxy& proxy, const Core::WorldPosition& renderOrigin);
            void Remove(uint64_t memberKey);
            bool Allocate(Group& group, uint32_t count, uint32_t& first);
            void Grow(Group& group, uint32_t slots);
            void Rebuild(Group& group);

            std::map<Key, std::vector<std::unique_ptr<Group>>> m_Groups;    // several under a key when one is full
            std::unordered_map<uint64_t, Member> m_Members;                 // by proxy key
            std::vector<Item> m_Items;
            uint64_t m_Frame = 0;
            uint32_t m_NextGroup = 0;
            uint64_t m_NextSerial = 0;
    };
}
