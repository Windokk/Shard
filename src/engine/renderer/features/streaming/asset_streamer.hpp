#pragma once

#include <map>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "engine/core/jobs/job_system.hpp"
#include "engine/platform/filesystem/io_scheduler.hpp"
#include "engine/renderer/rhi/render_snapshot.hpp"
#include "engine/renderer/rhi/resources/mesh/mesh.hpp"
#include "engine/renderer/rhi/resources/texture/texture.hpp"
#include "engine/renderer/rhi/resources/texture/texture_compression.hpp"

namespace Shard::Engine::Rendering {

    // Keeps in video memory the texture levels and meshes the view needs, within the budgets. Everything but the registrations runs on the main thread.
    class AssetStreamer {
    public:
        static AssetStreamer& Get();

        static bool TexturesEnabled();
        static bool MeshesEnabled();
        static uint32_t ResidentTailSide();
        static uint32_t MinStreamedSide();

        void RegisterTexture(const std::shared_ptr<Texture2D>& texture, const std::string& file, const TextureCache::FileLayout& layout, uint32_t residentMip);
        void RegisterMesh(const std::shared_ptr<Mesh>& mesh, const std::string& file);
        void Forget(const Texture2D* texture);

        void Update(const RenderSnapshot& scene, Core::JobSystem* jobs);

        void Shutdown();

        struct Stats {
            uint32_t textures = 0;
            uint32_t meshes = 0;
            uint32_t evictedMeshes = 0;
            uint32_t pending = 0;
            uint64_t textureBytes = 0;
            uint64_t textureWantedBytes = 0;
            uint64_t meshBytes = 0;
            uint64_t textureUploads = 0;
            uint64_t meshRestores = 0;
            uint64_t meshEvictions = 0;
            uint64_t failures = 0;
        };
        Stats GetStats() const;

    private:
        struct TextureEntry {
            std::weak_ptr<Texture2D> texture;
            std::string file;
            TextureCache::FileLayout layout;
            uint32_t residentMip = 0;
            uint32_t requestedMip = 0;
            uint32_t wantedMip = 0;
            float importance = 0.0f;
            bool seenOnMesh = false;
            bool failed = false;
            uint64_t lastSeenFrame = 0;
            uint64_t coarserSince = 0;
            Core::Platform::IORequestHandle request;
            uint64_t requestId = 0;
            uint64_t stagingBytes = 0;
        };

        struct MeshEntry {
            std::weak_ptr<Mesh> mesh;
            std::string file;
            bool cooked = false;
            Rendering::LightmapDensities lightmapDensities;
            bool failed = false;
            bool busy = false;
            float importance = 0.0f;
            uint64_t lastWantedFrame = 0;
            Core::Platform::IORequestHandle request;
            uint64_t requestId = 0;
            uint64_t stagingBytes = 0;
        };

        struct Loaded {
            const void* key = nullptr;
            uint64_t requestId = 0;
            bool isMesh = false;
            Core::Platform::IOResult io;
            std::shared_ptr<MeshCPUData> mesh;
        };

        // Shared with the callbacks, so one that lands late writes into something that still exists
        struct Inbox {
            std::mutex mutex;
            std::deque<Loaded> items;
            void Push(Loaded item)
            {
                std::lock_guard<std::mutex> lock(mutex);
                items.push_back(std::move(item));
            }
        };

        struct Retired {
            std::shared_ptr<Texture2D> texture;
            uint64_t frame = 0;
        };

        void GatherDemand(const RenderSnapshot& scene);
        void ApplyLoaded(Core::JobSystem* jobs);
        void ApplyTexture(TextureEntry& entry, Loaded& loaded);
        void RequestTextures();
        void StreamMeshes();
        void DropDead();
        void Release(TextureEntry& entry);
        void Release(MeshEntry& entry);
        uint32_t FinestMip(const TextureEntry& entry) const;
        uint32_t CoarsestMip(const TextureEntry& entry) const;
        uint64_t TextureBudget(uint64_t meshBytes, uint64_t textureBytes) const;

        std::unordered_map<const Texture2D*, TextureEntry> m_Textures;
        std::unordered_map<const Mesh*, MeshEntry> m_Meshes;
        std::shared_ptr<Inbox> m_Inbox = std::make_shared<Inbox>();
        std::vector<Retired> m_Retired;
        std::deque<Loaded> m_Ready;
        Core::JobGroup m_DecodeGroup;
        Core::JobSystem* m_Jobs = nullptr;
        Stats m_Stats;
        uint64_t m_Frame = 0;
        uint64_t m_NextRequest = 1;
    };
}
