#include "engine/renderer/rhi/instance_draw.hpp"
#include "engine/renderer/features/streaming/asset_streamer.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>

#include "engine/core/config/cvar.hpp"
#include "engine/core/diagnostics/logger.hpp"
#include "engine/core/memory/memory_budget.hpp"
#include "engine/renderer/features/streaming/streaming_policy.hpp"
#include "engine/renderer/rhi/frustum.hpp"
#include "engine/renderer/rhi/gpu_memory.hpp"
#include "engine/renderer/rhi/material/material.hpp"
#include "engine/renderer/rhi/render_thread.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh_cooked.hpp"

namespace Shard::Engine::Rendering {

    using Core::BudgetCategory;
    namespace Budgets = Core::MemoryBudgets;
    using Core::Platform::IOPriority;
    using Core::Platform::IORequestDesc;
    using Core::Platform::IOScheduler;

    namespace {
        Core::CVar<bool> cvTextures("streaming.textures", false,
            "Stream texture levels : load the small ones, then what the view needs. Needs block compressed textures. Applies to textures loaded afterwards",
            Core::CVarFlags::Archive);
        Core::CVar<bool> cvMeshes("streaming.meshes", false,
            "Stream meshes : over streaming.mesh_pool_mb, drop the ones out of view and read them back when needed. Applies to meshes loaded afterwards",
            Core::CVarFlags::Archive);
        Core::CVar<int> cvTexturePool("streaming.texture_pool_mb", 512, "Video memory for streamed textures, 0 : no limit", Core::CVarFlags::Archive, 0, 65536);
        Core::CVar<int> cvMeshPool("streaming.mesh_pool_mb", 256, "Video memory for streamed meshes, 0 : no limit (nothing is dropped)", Core::CVarFlags::Archive, 0, 65536);
        Core::CVar<int> cvVramBudget("memory.vram_budget_mb", 0,
            "Video memory the engine aims to stay under : the streamed textures get what the rest leaves. 0 : no limit", Core::CVarFlags::Archive, 0, 262144);
        Core::CVar<int> cvStaging("streaming.staging_mb", 128, "RAM for data being read and waiting to be uploaded, 0 : no limit", Core::CVarFlags::Archive, 0, 8192);
        Core::CVar<float> cvUploadMs("streaming.upload_ms", 2.0f, "Time a frame spends uploading streamed data (at least one upload always passes)", Core::CVarFlags::Archive, 0.0f, 100.0f);
        Core::CVar<int> cvTailSide("streaming.tail_size", 64, "Longest side of the levels a streamed texture always keeps", Core::CVarFlags::Archive, 4, 1024);
        Core::CVar<float> cvMipBias("streaming.mip_bias", 0.0f, "Added to the level the view asks for : negative is sharper, positive uses less memory", Core::CVarFlags::Archive, -4.0f, 4.0f);
        Core::CVar<float> cvMeshDistance("streaming.mesh_keep_distance", 25.0f, "Meshes closer than this (meters) stay loaded even out of view", Core::CVarFlags::Archive, 0.0f, 100000.0f);

        constexpr uint64_t kMB = 1024 * 1024;
        constexpr uint64_t kRetireFrames = 4;
        constexpr uint64_t kCoarsenDelay = 60;
        constexpr uint64_t kUnseenDelay = 60;
        constexpr uint64_t kMeshKeepFrames = 120;

        float PixelsPerMeter(const CameraProxy& camera, float height, float distance)
        {
            if (camera.orthographic)
                return height / std::max(camera.orthoSize, 0.001f);
            const float halfTan = std::tan(glm::radians(std::clamp(camera.fovDegrees, 1.0f, 179.0f)) * 0.5f);
            return height / (2.0f * halfTan * std::max(distance, std::max(camera.nearPlane, 0.001f)));
        }

        void WorldBounds(const glm::mat4& matrix, const glm::vec3& localMin, const glm::vec3& localMax, glm::vec3& outMin, glm::vec3& outMax)
        {
            const glm::vec3 center = glm::vec3(matrix * glm::vec4((localMin + localMax) * 0.5f, 1.0f));
            const glm::vec3 half = (localMax - localMin) * 0.5f;
            const glm::vec3 extent = glm::abs(glm::vec3(matrix[0])) * half.x + glm::abs(glm::vec3(matrix[1])) * half.y + glm::abs(glm::vec3(matrix[2])) * half.z;
            outMin = center - extent;
            outMax = center + extent;
        }
    }

    AssetStreamer& AssetStreamer::Get()
    {
        static AssetStreamer* streamer = new AssetStreamer();
        return *streamer;
    }

    bool AssetStreamer::TexturesEnabled() { return cvTextures.Get(); }
    bool AssetStreamer::MeshesEnabled() { return cvMeshes.Get(); }
    uint32_t AssetStreamer::ResidentTailSide() { return uint32_t(cvTailSide.Get()); }
    uint32_t AssetStreamer::MinStreamedSide() { return uint32_t(cvTailSide.Get()) * 4; }

    void AssetStreamer::RegisterTexture(const std::shared_ptr<Texture2D>& texture, const std::string& file, const TextureCache::FileLayout& layout, uint32_t residentMip)
    {
        if (!texture || layout.mipSizes.empty() || std::max(layout.width, layout.height) < MinStreamedSide())
            return;

        Forget(texture.get());
        TextureEntry& entry = m_Textures[texture.get()];
        entry.texture = texture;
        entry.file = file;
        entry.layout = layout;
        entry.residentMip = entry.requestedMip = entry.wantedMip = std::min<uint32_t>(residentMip, uint32_t(layout.mipSizes.size()) - 1);
        entry.lastSeenFrame = m_Frame;
    }

    void AssetStreamer::RegisterMesh(const std::shared_ptr<Mesh>& mesh, const std::string& file)
    {
        if (!mesh || mesh->GetSkin() || mesh->GetIndexCount() == 0)
            return;

        std::error_code ec;
        const std::string cooked = CookedMeshPath(file);
        const bool hasCooked = std::filesystem::exists(std::filesystem::u8path(cooked), ec);

        auto it = m_Meshes.find(mesh.get());
        if (it != m_Meshes.end())
            Release(it->second);
        MeshEntry& entry = m_Meshes[mesh.get()];
        entry = MeshEntry();
        entry.mesh = mesh;
        entry.cooked = hasCooked;
        entry.lightmapDensities = LoadLightmapDensities(file);
        entry.file = hasCooked ? cooked : file;
        entry.lastWantedFrame = m_Frame;
    }

    void AssetStreamer::Release(TextureEntry& entry)
    {
        if (entry.request)
            IOScheduler::Get().Cancel(entry.request);
        entry.request.reset();
        entry.requestId = 0;
        Budgets::Get(BudgetCategory::StreamingStaging).Release(entry.stagingBytes);
        entry.stagingBytes = 0;
        entry.requestedMip = entry.residentMip;
    }

    void AssetStreamer::Release(MeshEntry& entry)
    {
        if (entry.request)
            IOScheduler::Get().Cancel(entry.request);
        entry.request.reset();
        entry.requestId = 0;
        entry.busy = false;
        Budgets::Get(BudgetCategory::StreamingStaging).Release(entry.stagingBytes);
        entry.stagingBytes = 0;
    }

    void AssetStreamer::Forget(const Texture2D* texture)
    {
        auto it = m_Textures.find(texture);
        if (it == m_Textures.end())
            return;
        Release(it->second);
        m_Textures.erase(it);
    }

    void AssetStreamer::DropDead()
    {
        for (auto it = m_Textures.begin(); it != m_Textures.end();)
        {
            if (it->second.texture.expired()) { Release(it->second); it = m_Textures.erase(it); }
            else ++it;
        }
        for (auto it = m_Meshes.begin(); it != m_Meshes.end();)
        {
            if (it->second.mesh.expired()) { Release(it->second); it = m_Meshes.erase(it); }
            else ++it;
        }
        m_Retired.erase(std::remove_if(m_Retired.begin(), m_Retired.end(), [this](const Retired& r) { return m_Frame - r.frame >= kRetireFrames; }), m_Retired.end());
    }

    uint32_t AssetStreamer::FinestMip(const TextureEntry& entry) const
    {
        return std::min<uint32_t>(MipsToSkip(entry.layout.width, entry.layout.height), uint32_t(entry.layout.mipSizes.size()) - 1);
    }

    uint32_t AssetStreamer::CoarsestMip(const TextureEntry& entry) const
    {
        const uint32_t tail = Streaming::MipForSide(entry.layout.width, entry.layout.height, ResidentTailSide());
        return std::max(FinestMip(entry), std::min<uint32_t>(tail, uint32_t(entry.layout.mipSizes.size()) - 1));
    }

    void AssetStreamer::GatherDemand(const RenderSnapshot& scene)
    {
        const bool hasCamera = scene.camera.valid;
        const float height = float(scene.viewportHeight > 0 ? scene.viewportHeight : std::max(scene.camera.height, 1));
        const FrustumPlanes planes = hasCamera ? ExtractFrustumPlanes(scene.camera.viewProjection) : FrustumPlanes{};

        std::unordered_map<uint32_t, TextureEntry*> byHandle;
        for (auto& [key, entry] : m_Textures)
        {
            if (auto texture = entry.texture.lock())
                byHandle[texture->GetHandle()] = &entry;
            entry.importance = 0.0f;
            entry.wantedMip = entry.seenOnMesh ? CoarsestMip(entry) : entry.residentMip;
        }
        for (auto& [key, entry] : m_Meshes)
            entry.importance = 0.0f;

        for (const MeshProxy& proxy : scene.meshes)
        {
            if (!proxy.mesh)
                continue;

            glm::vec3 min, max;
            // an instance batch : the box of all its instances
            WorldBounds(proxy.worldMatrix, proxy.instances ? proxy.instances->boundsMin : proxy.mesh->GetBoundsMin(),
                        proxy.instances ? proxy.instances->boundsMax : proxy.mesh->GetBoundsMax(), min, max);
            const float distance = hasCamera ? glm::length(glm::max(glm::max(min - scene.camera.position, scene.camera.position - max), glm::vec3(0.0f))) : 0.0f;
            const bool visible = !hasCamera || AABBInFrustum(planes, min, max);

            auto mesh = m_Meshes.find(proxy.mesh.get());
            if (mesh != m_Meshes.end() && (visible || distance <= cvMeshDistance.Get()))
            {
                const float size = hasCamera ? glm::length(max - min) * PixelsPerMeter(scene.camera, height, distance) : height;
                mesh->second.importance = std::max(mesh->second.importance, visible ? size + 1.0f : 0.5f);
                mesh->second.lastWantedFrame = m_Frame;
            }

            if (byHandle.empty() || proxy.materials.empty())
                continue;

            const float scale = std::max({ glm::length(glm::vec3(proxy.worldMatrix[0])), glm::length(glm::vec3(proxy.worldMatrix[1])), glm::length(glm::vec3(proxy.worldMatrix[2])), 1e-6f }) *
                                (proxy.instances ? proxy.instances->maxScale : 1.0f);

            for (const SubMesh& submesh : proxy.mesh->GetSubMeshes())
            {
                const auto& material = proxy.materials[std::min<size_t>(submesh.materialIndex, proxy.materials.size() - 1)];
                if (!material)
                    continue;

                glm::vec3 subMin, subMax;
                if (proxy.instances)
                    subMin = min, subMax = max;
                else
                    WorldBounds(proxy.worldMatrix, submesh.boundsMin, submesh.boundsMax, subMin, subMax);
                const float subDistance = hasCamera ? glm::length(glm::max(glm::max(subMin - scene.camera.position, scene.camera.position - subMax), glm::vec3(0.0f))) : 0.0f;
                const bool subVisible = !hasCamera || AABBInFrustum(planes, subMin, subMax);
                const float ppm = hasCamera ? PixelsPerMeter(scene.camera, height, subDistance) : 1e9f;
                const float screenSize = glm::length(subMax - subMin) * ppm;
                const float pixelsPerUV = submesh.uvDensity > 0.0f ? ppm * scale / submesh.uvDensity : screenSize;

                for (uint32_t handle : material->GetSamplerHandles())
                {
                    auto found = byHandle.find(handle);
                    if (found == byHandle.end())
                        continue;

                    TextureEntry& entry = *found->second;
                    const uint32_t side = std::max(entry.layout.width, entry.layout.height);
                    uint32_t mip = Streaming::MipForScreenSize(side, pixelsPerUV * std::exp2(-cvMipBias.Get()), CoarsestMip(entry));
                    if (!subVisible)
                        mip = std::min(mip + 1, CoarsestMip(entry));
                    mip = std::max(mip, FinestMip(entry));

                    entry.wantedMip = entry.seenOnMesh && entry.lastSeenFrame == m_Frame ? std::min(entry.wantedMip, mip) : mip;
                    entry.seenOnMesh = true;
                    entry.lastSeenFrame = m_Frame;
                    entry.importance = std::max(entry.importance, std::min(screenSize, height * 4.0f) * (subVisible ? 1.0f : 0.1f) + 1.0f);
                }
            }
        }

        // A texture no mesh samples (sprites, interface, sky) cannot be measured : it gets everything. The delay lets a loading world show its meshes first.
        for (auto& [key, entry] : m_Textures)
        {
            if (!cvTextures.Get() || (!entry.seenOnMesh && m_Frame - entry.lastSeenFrame > kUnseenDelay))
            {
                entry.wantedMip = FinestMip(entry);
                entry.importance = std::max(entry.importance, 1.0f);
            }
        }
    }

    uint64_t AssetStreamer::TextureBudget(uint64_t meshBytes, uint64_t textureBytes) const
    {
        uint64_t budget = cvTextures.Get() ? uint64_t(cvTexturePool.Get()) * kMB : 0;
        if (cvTextures.Get() && cvVramBudget.Get() > 0)
        {
            const uint64_t total = GpuMemory::Total();
            const uint64_t streamed = textureBytes + meshBytes;
            const uint64_t fixed = (total > streamed ? total - streamed : 0) + meshBytes;
            const uint64_t limit = uint64_t(cvVramBudget.Get()) * kMB;
            const uint64_t left = std::max<uint64_t>(limit > fixed ? limit - fixed : 0, 1);
            budget = budget == 0 ? left : std::min(budget, left);
        }
        return budget;
    }

    void AssetStreamer::RequestTextures()
    {
        std::vector<TextureEntry*> entries;
        std::vector<Streaming::TextureDemand> demands;
        entries.reserve(m_Textures.size());
        demands.reserve(m_Textures.size());

        uint64_t resident = 0, wanted = 0;
        for (auto& [key, entry] : m_Textures)
        {
            Streaming::TextureDemand demand;
            demand.mipBytes = entry.layout.mipSizes;
            demand.wantedMip = entry.wantedMip;
            demand.coarsestMip = CoarsestMip(entry);
            demand.importance = entry.importance;
            resident += Streaming::BytesFrom(demand.mipBytes, entry.residentMip);
            wanted += Streaming::BytesFrom(demand.mipBytes, entry.wantedMip);
            entries.push_back(&entry);
            demands.push_back(std::move(demand));
        }

        uint64_t meshBytes = 0;
        for (auto& [key, entry] : m_Meshes)
            if (auto mesh = entry.mesh.lock(); mesh && mesh->IsResident())
                meshBytes += mesh->GetGpuByteSize();

        const uint64_t budget = TextureBudget(meshBytes, resident);
        auto& pool = Budgets::Get(BudgetCategory::TextureStreaming);
        pool.SetLimit(budget);
        pool.SetUsed(resident);
        m_Stats.textureBytes = resident;
        m_Stats.textureWantedBytes = wanted;

        const std::vector<uint32_t> targets = Streaming::FitToBudget(demands, budget);
        const bool over = budget != 0 && resident > budget;

        std::vector<size_t> order(entries.size());
        for (size_t i = 0; i < order.size(); i++)
            order[i] = i;
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            const bool aFrees = targets[a] > entries[a]->residentMip, bFrees = targets[b] > entries[b]->residentMip;
            if (aFrees != bFrees)
                return aFrees && over;
            return entries[a]->importance > entries[b]->importance;
        });

        auto& staging = Budgets::Get(BudgetCategory::StreamingStaging);
        for (size_t i : order)
        {
            TextureEntry& entry = *entries[i];
            uint32_t target = targets[i];

            if (target > entry.residentMip)
            {
                if (entry.coarserSince == 0)
                    entry.coarserSince = m_Frame;
                // Without pressure, wait and drop only what is clearly too much, so a camera going back and forth does not thrash
                if (!over && (m_Frame - entry.coarserSince < kCoarsenDelay || target - entry.residentMip < 2))
                    target = entry.residentMip;
            }
            else
                entry.coarserSince = 0;

            if (entry.request && target != entry.requestedMip && entry.request->Status() == Core::Platform::IOStatus::Queued)
                Release(entry);

            auto texture = entry.texture.lock();
            if (!texture || entry.failed || entry.requestId != 0 || target == entry.residentMip || !texture->CanReplaceContents())
                continue;

            const uint64_t bytes = Streaming::BytesFrom(entry.layout.mipSizes, target);
            if (!staging.TryReserve(bytes))
                continue;

            IORequestDesc desc;
            desc.path = entry.file;
            desc.offset = entry.layout.mipOffsets[target];
            if (target > entry.residentMip)
                desc.priority = over ? IOPriority::High : IOPriority::Low;
            else if (!entry.seenOnMesh)
                desc.priority = IOPriority::Idle;
            else
                desc.priority = entry.importance > 256.0f ? IOPriority::High : (entry.importance > 32.0f ? IOPriority::Normal : IOPriority::Low);

            const uint64_t id = m_NextRequest++;
            desc.onComplete = [inbox = m_Inbox, key = static_cast<const void*>(texture.get()), id](Core::Platform::IOResult&& result) {
                Loaded loaded;
                loaded.key = key;
                loaded.requestId = id;
                loaded.io = std::move(result);
                inbox->Push(std::move(loaded));
            };

            entry.requestedMip = target;
            entry.requestId = id;
            entry.stagingBytes = bytes;
            entry.request = IOScheduler::Get().Submit(std::move(desc));
        }
    }

    void AssetStreamer::StreamMeshes()
    {
        std::vector<MeshEntry*> entries;
        std::vector<Streaming::MeshCandidate> candidates;
        uint64_t resident = 0;
        uint32_t evicted = 0;

        for (auto& [key, entry] : m_Meshes)
        {
            auto mesh = entry.mesh.lock();
            if (!mesh)
                continue;
            if (!cvMeshes.Get())
                entry.lastWantedFrame = m_Frame;
            if (mesh->IsResident())
            {
                resident += mesh->GetGpuByteSize();
                entries.push_back(&entry);
                candidates.push_back({ mesh->GetGpuByteSize(), entry.lastWantedFrame });
            }
            else
                evicted++;
        }

        const uint64_t budget = cvMeshes.Get() ? uint64_t(cvMeshPool.Get()) * kMB : 0;
        for (size_t i : Streaming::PickEvictions(candidates, resident, budget, m_Frame, kMeshKeepFrames))
        {
            auto mesh = entries[i]->mesh.lock();
            if (mesh && mesh->Evict())
            {
                resident -= std::min(resident, candidates[i].bytes);
                evicted++;
                m_Stats.meshEvictions++;
            }
        }

        auto& pool = Budgets::Get(BudgetCategory::MeshStreaming);
        pool.SetLimit(budget);
        pool.SetUsed(resident);
        m_Stats.meshBytes = resident;
        m_Stats.evictedMeshes = evicted;

        auto& staging = Budgets::Get(BudgetCategory::StreamingStaging);
        for (auto& [key, entry] : m_Meshes)
        {
            auto mesh = entry.mesh.lock();
            if (!mesh || mesh->IsResident() || entry.busy || entry.failed || entry.lastWantedFrame != m_Frame)
                continue;

            const uint64_t size = mesh->GetGpuByteSize();
            const uint64_t bytes = staging.Limit() ? std::min(size, staging.Limit() / 2) : size;
            if (!staging.TryReserve(bytes))
                continue;

            const uint64_t id = m_NextRequest++;
            IORequestDesc desc;
            desc.path = entry.file;
            desc.priority = entry.importance > 1.0f ? IOPriority::Critical : IOPriority::Normal;
            desc.onComplete = [inbox = m_Inbox, meshKey = static_cast<const void*>(key), id](Core::Platform::IOResult&& result) {
                Loaded loaded;
                loaded.key = meshKey;
                loaded.requestId = id;
                loaded.isMesh = true;
                loaded.io = std::move(result);
                inbox->Push(std::move(loaded));
            };

            entry.busy = true;
            entry.requestId = id;
            entry.stagingBytes = bytes;
            entry.request = IOScheduler::Get().Submit(std::move(desc));
        }
    }

    void AssetStreamer::ApplyTexture(TextureEntry& entry, Loaded& loaded)
    {
        auto texture = entry.texture.lock();
        const uint32_t target = entry.requestedMip;
        Release(entry);
        if (!texture || !texture->CanReplaceContents())
            return;

        CompressedImage image;
        std::shared_ptr<Texture2D> fresh;
        if (loaded.io.ok && TextureCache::DeserializeTail(loaded.io.data.data(), loaded.io.data.size(), entry.layout, target, image))
            fresh = Texture2D::Create(texture->GetSpecifications(), image, 0);

        if (!fresh || !fresh->IsValid() || !OnGraphicsThread([&]() -> bool { return texture->ReplaceContents(*fresh); }))
        {
            DEBUG_WARNING("Couldn't stream texture levels from " + entry.file + (loaded.io.error.empty() ? std::string() : " : " + loaded.io.error));
            entry.failed = true;
            m_Stats.failures++;
            return;
        }

        entry.residentMip = entry.requestedMip = target;
        entry.coarserSince = 0;
        m_Retired.push_back({ std::move(fresh), m_Frame });
        m_Stats.textureUploads++;
    }

    void AssetStreamer::ApplyLoaded(Core::JobSystem* jobs)
    {
        {
            std::lock_guard<std::mutex> lock(m_Inbox->mutex);
            while (!m_Inbox->items.empty())
            {
                m_Ready.push_back(std::move(m_Inbox->items.front()));
                m_Inbox->items.pop_front();
            }
        }

        using Clock = std::chrono::steady_clock;
        const auto begin = Clock::now();
        bool uploaded = false;
        std::deque<Loaded> later;

        while (!m_Ready.empty())
        {
            Loaded loaded = std::move(m_Ready.front());
            m_Ready.pop_front();

            const bool spent = uploaded && std::chrono::duration<float, std::milli>(Clock::now() - begin).count() >= cvUploadMs.Get();

            if (!loaded.isMesh)
            {
                auto it = m_Textures.find(static_cast<const Texture2D*>(loaded.key));
                if (it == m_Textures.end() || it->second.requestId != loaded.requestId)
                    continue;
                if (spent) { later.push_back(std::move(loaded)); continue; }
                ApplyTexture(it->second, loaded);
                uploaded = true;
                continue;
            }

            auto it = m_Meshes.find(static_cast<const Mesh*>(loaded.key));
            if (it == m_Meshes.end() || it->second.requestId != loaded.requestId)
                continue;
            MeshEntry& entry = it->second;

            if (!loaded.mesh && loaded.io.ok)
            {
                auto data = std::make_shared<MeshCPUData>();
                auto decode = [inbox = m_Inbox, data, bytes = std::move(loaded.io.data), cooked = entry.cooked, densities = entry.lightmapDensities, meshKey = loaded.key, id = loaded.requestId] {
                    try { *data = DecodeMeshBytes(bytes, cooked, densities); }
                    catch (...) {}
                    Loaded done;
                    done.key = meshKey;
                    done.requestId = id;
                    done.isMesh = true;
                    done.mesh = data;
                    inbox->Push(std::move(done));
                };
                entry.request.reset();
                if (jobs)
                    jobs->Submit(m_DecodeGroup, std::move(decode));
                else
                    decode();
                continue;
            }

            if (spent) { later.push_back(std::move(loaded)); continue; }

            auto mesh = entry.mesh.lock();
            Release(entry);
            if (!mesh)
                continue;
            if (loaded.mesh && mesh->Restore(*loaded.mesh))
                m_Stats.meshRestores++;
            else
            {
                DEBUG_WARNING("Couldn't stream mesh back from " + entry.file + (loaded.io.error.empty() ? std::string() : " : " + loaded.io.error));
                entry.failed = true;
                m_Stats.failures++;
            }
            uploaded = true;
        }

        m_Ready = std::move(later);
    }

    void AssetStreamer::Update(const RenderSnapshot& scene, Core::JobSystem* jobs)
    {
        m_Jobs = jobs;
        m_Frame++;
        DropDead();
        if (m_Textures.empty() && m_Meshes.empty())
            return;

        Budgets::Get(BudgetCategory::StreamingStaging).SetLimit(uint64_t(cvStaging.Get()) * kMB);
        ApplyLoaded(jobs);
        GatherDemand(scene);
        StreamMeshes();
        RequestTextures();
    }

    AssetStreamer::Stats AssetStreamer::GetStats() const
    {
        Stats stats = m_Stats;
        stats.textures = uint32_t(m_Textures.size());
        stats.meshes = uint32_t(m_Meshes.size());
        for (const auto& [key, entry] : m_Textures)
            stats.pending += entry.requestId != 0 ? 1 : 0;
        for (const auto& [key, entry] : m_Meshes)
            stats.pending += entry.busy ? 1 : 0;
        return stats;
    }

    void AssetStreamer::Shutdown()
    {
        for (auto& [key, entry] : m_Textures)
            Release(entry);
        for (auto& [key, entry] : m_Meshes)
            Release(entry);
        if (m_Jobs)
            m_Jobs->Wait(m_DecodeGroup);
        m_Jobs = nullptr;
        m_Textures.clear();
        m_Meshes.clear();
        m_Retired.clear();
        m_Ready.clear();
        m_Inbox = std::make_shared<Inbox>();
        m_Stats = Stats();
        Budgets::Get(BudgetCategory::TextureStreaming).SetUsed(0);
        Budgets::Get(BudgetCategory::MeshStreaming).SetUsed(0);
    }
}
