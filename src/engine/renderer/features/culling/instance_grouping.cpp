#include "instance_grouping.hpp"

#include "engine/renderer/rhi/resources/buffer/storage_buffer.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Shard::Engine::Rendering {

    namespace {

        constexpr uint32_t kHeaderBytes = uint32_t(sizeof(InstanceMotion));
        constexpr uint32_t kTransformBytes = uint32_t(sizeof(glm::mat4));
        constexpr uint32_t kCustomBytes = uint32_t(sizeof(glm::vec4));
        constexpr int kFirstComponentId = 0x20000000;   // apart from the ids of actors and of the plugins' objects
        constexpr uint64_t kGroupWorld = 0xFFF0;        // apart from the proxy keys of the worlds

        uint32_t SlotsOf(const InstanceSet& set)
        {
            return set.field ? set.field->cells * set.field->cells : uint32_t(set.transforms.size());
        }
    }

    bool InstanceGrouping::CanGroup(const MeshProxy& proxy)
    {
        if (!proxy.instances || !proxy.mesh || proxy.mesh->IsSkinnable() || proxy.bones || proxy.objectId >= 0 || proxy.lightmapPage >= 0)
            return false;
        const uint32_t slots = SlotsOf(*proxy.instances);
        // a batch is placed by a translation alone : its transforms move into the group's space by adding to theirs
        return slots > 0 && slots <= kMaxSlots && glm::mat3(proxy.worldMatrix) == glm::mat3(1.0f);
    }

    const std::vector<InstanceGrouping::Item>& InstanceGrouping::Apply(const std::vector<MeshProxy>& meshes, const Core::WorldPosition& renderOrigin, bool enabled)
    {
        ++m_Frame;
        m_Items.clear();

        for (const MeshProxy& proxy : meshes)
        {
            if (!enabled || !CanGroup(proxy))
            {
                m_Items.push_back({ &proxy, nullptr });
                continue;
            }
            const auto found = m_Members.find(proxy.key);
            if (found != m_Members.end())
            {
                Member& member = found->second;
                if (member.set == proxy.instances && member.mesh == proxy.mesh && member.materials == proxy.materials &&
                    member.extraPasses == proxy.extraPasses && member.castShadows == proxy.castShadows)
                {
                    member.seen = m_Frame;
                    continue;
                }
                Remove(proxy.key);
            }
            Add(proxy, renderOrigin);
        }

        std::vector<uint64_t> gone;
        for (const auto& [key, member] : m_Members)
            if (member.seen != m_Frame)
                gone.push_back(key);
        for (uint64_t key : gone)
            Remove(key);

        for (auto entry = m_Groups.begin(); entry != m_Groups.end();)
        {
            std::vector<std::unique_ptr<Group>>& groups = entry->second;
            groups.erase(std::remove_if(groups.begin(), groups.end(), [](const std::unique_ptr<Group>& group) { return group->members.empty(); }), groups.end());
            for (const std::unique_ptr<Group>& group : groups)
            {
                if (group->dirty)
                    Rebuild(*group);
                group->proxy.worldMatrix = glm::mat4(1.0f);
                group->proxy.worldMatrix[3] = glm::vec4(glm::vec3(Core::WorldPosition::Offset(group->origin, renderOrigin)), 1.0f);
                m_Items.push_back({ &group->proxy, group->draw });
            }
            entry = groups.empty() ? m_Groups.erase(entry) : std::next(entry);
        }
        return m_Items;
    }

    void InstanceGrouping::Clear()
    {
        m_Items.clear();
        m_Members.clear();
        m_Groups.clear();
    }

    void InstanceGrouping::Add(const MeshProxy& proxy, const Core::WorldPosition& renderOrigin)
    {
        const InstanceSet& set = *proxy.instances;
        const InstanceMotion& motion = set.motion;
        const Core::WorldPosition at = renderOrigin + Core::DVec3(glm::vec3(proxy.worldMatrix[3]));
        const Core::DVec3 world = at.ToDVec3();

        Key key;
        key.mesh = proxy.mesh.get();
        for (const std::shared_ptr<Material>& material : proxy.materials)
            key.materials.push_back(material.get());
        key.extraPasses = proxy.extraPasses;
        key.castShadows = proxy.castShadows;
        key.windStrength = motion.wind.x;
        key.windLowest = motion.wind.y;
        key.windHeight = motion.wind.z;
        key.fadeStart = motion.fade.x;
        key.fadeEnd = motion.fade.y;
        key.windMode = motion.fade.z;
        key.foliage = motion.fade.w;
        key.shadowDistance = set.shadowDistance;
        key.impostor = set.impostor;
        key.x = int64_t(std::floor(world.x / kCellSize));
        key.y = int64_t(std::floor(world.y / kCellSize));
        key.z = int64_t(std::floor(world.z / kCellSize));

        const uint32_t count = SlotsOf(set);
        std::vector<std::unique_ptr<Group>>& groups = m_Groups[key];
        Group* group = nullptr;
        uint32_t first = 0;
        for (const std::unique_ptr<Group>& candidate : groups)
            if (Allocate(*candidate, count, first))
            {
                group = candidate.get();
                break;
            }
        if (!group)
        {
            groups.push_back(std::make_unique<Group>());
            group = groups.back().get();
            group->key = key;
            group->origin = Core::WorldPosition::FromDVec3(Core::DVec3((double(key.x) + 0.5) * kCellSize, (double(key.y) + 0.5) * kCellSize,
                                                                     (double(key.z) + 0.5) * kCellSize));
            group->motion = motion;
            if (motion.IsFoliage())
            {
                // where the group stands in the gusts : the wave goes on from one to the next as between batches (c_abi_render.cpp, instancing.glsl)
                const Core::DVec3 origin = group->origin.ToDVec3();
                group->motion.wind.w = float(std::fmod((origin.x * 0.928 + origin.z * 0.371) * 0.35, 6.283185307179586));
            }
            const uint32_t id = m_NextGroup++;
            group->proxy.key = (kGroupWorld << 48) | id;
            group->proxy.componentId = kFirstComponentId + int(id & 0x0FFFFFFF);
            group->proxy.mesh = proxy.mesh;
            group->proxy.materials = proxy.materials;
            group->proxy.extraPasses = proxy.extraPasses;
            group->proxy.castShadows = proxy.castShadows;
            group->proxy.staticLighting = false;
            Allocate(*group, count, first);
        }

        Member member;
        member.group = group;
        member.first = first;
        member.count = count;
        member.set = proxy.instances;
        member.mesh = proxy.mesh;
        member.materials = proxy.materials;
        member.extraPasses = proxy.extraPasses;
        member.castShadows = proxy.castShadows;
        // to 4 mm : the float of the batch's place varies with the render origin, and the culling draws each instance's chances from where it stands
        member.offset = glm::round(glm::vec3(Core::WorldPosition::Offset(at, group->origin)) * 256.0f) / 256.0f;
        member.seen = m_Frame;

        if (set.field)
        {
            // the GPU writes these transforms, at the first culling (InstanceCullingManager::Generate)
            const uint32_t bytes = uint32_t(set.field->samples.size() * sizeof(float));
            std::shared_ptr<StorageBuffer> samples = StorageBuffer::Create(bytes);
            samples->SetData(set.field->samples.data(), bytes);
            group->pending->push_back({ set.field, std::move(samples), first, member.offset });
        }
        else
        {
            std::vector<glm::mat4> placed = set.transforms;
            for (glm::mat4& transform : placed)
                transform[3] += glm::vec4(member.offset, 0.0f);
            group->buffer->SetSubData(placed.data(), count * kTransformBytes, kHeaderBytes + first * kTransformBytes);
        }

        if (!set.custom.empty())
        {
            if (!group->custom)
            {
                group->custom = StorageBuffer::Create(group->capacity * kCustomBytes);
                group->custom->Fill(0u);
            }
            std::vector<glm::vec4> custom(count, glm::vec4(0.0f));
            std::copy_n(set.custom.begin(), std::min<size_t>(count, set.custom.size()), custom.begin());
            group->custom->SetSubData(custom.data(), count * kCustomBytes, first * kCustomBytes);
        }

        group->members.insert(proxy.key);
        group->dirty = true;
        m_Members.emplace(proxy.key, std::move(member));
    }

    void InstanceGrouping::Remove(uint64_t memberKey)
    {
        const auto found = m_Members.find(memberKey);
        if (found == m_Members.end())
            return;
        const Member& member = found->second;
        Group& group = *member.group;

        group.buffer->Fill(0u, kHeaderBytes + member.first * kTransformBytes, member.count * kTransformBytes);
        if (group.custom)
            group.custom->Fill(0u, member.first * kCustomBytes, member.count * kCustomBytes);
        group.pending->erase(std::remove_if(group.pending->begin(), group.pending->end(), [&](const InstanceDraw::PendingField& pending) { return pending.first == member.first; }),
                             group.pending->end());

        // the range joins the free ones beside it, and the end of the buffer if it reaches it
        uint32_t first = member.first, count = member.count;
        auto next = group.holes.lower_bound(first);
        if (next != group.holes.end() && first + count == next->first)
        {
            count += next->second;
            next = group.holes.erase(next);
        }
        if (next != group.holes.begin())
        {
            const auto before = std::prev(next);
            if (before->first + before->second == first)
            {
                first = before->first;
                count += before->second;
                group.holes.erase(before);
            }
        }
        if (first + count == group.used)
            group.used = first;
        else
            group.holes[first] = count;

        group.members.erase(memberKey);
        group.dirty = true;
        m_Members.erase(found);
    }

    bool InstanceGrouping::Allocate(Group& group, uint32_t count, uint32_t& first)
    {
        for (auto hole = group.holes.begin(); hole != group.holes.end(); ++hole)
            if (hole->second >= count)
            {
                first = hole->first;
                const uint32_t rest = hole->second - count;
                group.holes.erase(hole);
                if (rest > 0)
                    group.holes[first + count] = rest;
                return true;
            }
        if (group.used + count > kMaxSlots)
            return false;
        first = group.used;
        group.used += count;
        if (group.used > group.capacity)
            Grow(group, group.used);
        return true;
    }

    void InstanceGrouping::Grow(Group& group, uint32_t slots)
    {
        uint32_t capacity = kMinCapacity;
        while (capacity < slots)
            capacity <<= 1;

        std::shared_ptr<StorageBuffer> buffer = StorageBuffer::Create(kHeaderBytes + capacity * kTransformBytes);
        buffer->Fill(0u);
        buffer->SetSubData(&group.motion, kHeaderBytes, 0);
        if (group.buffer)
            buffer->CopyFrom(*group.buffer, kHeaderBytes, kHeaderBytes, group.capacity * kTransformBytes);
        group.buffer = std::move(buffer);

        if (group.custom)
        {
            std::shared_ptr<StorageBuffer> custom = StorageBuffer::Create(capacity * kCustomBytes);
            custom->Fill(0u);
            custom->CopyFrom(*group.custom, 0, 0, group.capacity * kCustomBytes);
            group.custom = std::move(custom);
        }
        group.capacity = capacity;
    }

    void InstanceGrouping::Rebuild(Group& group)
    {
        group.dirty = false;

        auto set = std::make_shared<InstanceSet>();
        auto parts = std::make_shared<std::vector<InstanceDraw::GroupedPart>>();
        set->motion = group.motion;
        set->shadowDistance = group.key.shadowDistance;
        set->impostor = group.key.impostor;
        set->boundsMin = glm::vec3(std::numeric_limits<float>::max());
        set->boundsMax = glm::vec3(std::numeric_limits<float>::lowest());
        set->maxScale = 0.0f;
        for (uint64_t key : group.members)
        {
            const Member& member = m_Members.at(key);
            set->boundsMin = glm::min(set->boundsMin, member.set->boundsMin + member.offset);
            set->boundsMax = glm::max(set->boundsMax, member.set->boundsMax + member.offset);
            set->maxScale = std::max(set->maxScale, member.set->maxScale);
            parts->push_back({ member.first, member.offset, member.set });
        }

        auto draw = std::make_shared<InstanceDraw>();
        draw->set = set;
        draw->buffer = group.buffer;
        draw->customBuffer = group.custom;
        draw->slots = group.used;
        draw->parts = std::move(parts);
        draw->pending = group.pending;
        draw->serial = (uint64_t(1) << 40) + ++m_NextSerial;    // apart from the serials of the batches drawn alone

        group.draw = std::move(draw);
        group.proxy.instances = std::move(set);
    }
}
