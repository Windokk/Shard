#include "engine/renderer/features/tiled_surface/tile_page_cache.hpp"

#include <algorithm>

namespace Shard::Engine::Rendering::TiledSurface {

    TilePageCache::TilePageCache(uint32_t capacity, uint32_t retryFrames)
        : m_Capacity(capacity), m_RetryFrames(retryFrames)
    {
        m_Pages.resize(capacity);
        m_FreeLayers.reserve(capacity);
        // Handed out from layer 0 up
        for (uint32_t i = capacity; i > 0; --i)
            m_FreeLayers.push_back(i - 1);
    }

    void TilePageCache::BeginFrame(uint64_t frame)
    {
        m_Frame = frame;
        m_Fallbacks = 0;
        m_Misses = 0;
    }

    void TilePageCache::Want(const TileId& id, float priority)
    {
        auto [it, inserted] = m_Wanted.try_emplace(id.Key());
        Wish& wish = it->second;
        if (inserted) {
            wish.id = id;
            wish.priority = priority;
            return;
        }
        if (wish.state == State::Failed && m_Frame >= wish.retryAt) {
            wish.state = State::Wanted;
            wish.priority = priority;
        } else if (wish.state == State::Wanted) {
            wish.priority = std::max(wish.priority, priority);
        }
    }

    TileBinding TilePageCache::Peek(const TileId& id)
    {
        TileBinding binding;

        // The tile itself, or the nearest ancestor that is loaded
        for (uint32_t up = 0; up <= id.level; ++up) {
            const TileId candidate = id.Ancestor(up);
            const auto found = m_Resident.find(candidate.Key());
            if (found == m_Resident.end())
                continue;

            m_Pages[found->second].lastUsed = m_Frame;
            binding.layer = int32_t(found->second);
            binding.levelsUp = up;
            binding.scale = 1.0f / float(1u << up);
            const uint32_t mask = (1u << up) - 1u;
            binding.offsetX = float(id.x & mask) * binding.scale;
            binding.offsetY = float(id.y & mask) * binding.scale;
            break;
        }
        return binding;
    }

    TileBinding TilePageCache::Bind(const TileId& id, float priority)
    {
        const TileBinding binding = Peek(id);
        const bool wantedOwn = binding.layer < 0 || binding.levelsUp != 0;

        if (binding.layer < 0)
            ++m_Misses;
        else if (binding.levelsUp != 0)
            ++m_Fallbacks;

        if (wantedOwn) {
            // Ask for it, and for every parent that is missing : the parents are what the fallback will be made of, and they are what the children's data is made from
            Want(id, priority);
            for (TileId parent = id.Parent(); parent.level < id.level && !IsResident(parent); parent = parent.Parent()) {
                // A parent weighs more the nearer to the root it is : the first ones that are needed are the ones everything under them falls back to
                Want(parent, priority + float(kMaxLevel - parent.level));
                if (parent.level == 0)
                    break;
            }
        }
        return binding;
    }

    std::vector<TileRequest> TilePageCache::TakeRequests(size_t maxCount)
    {
        std::vector<TileRequest> ready;
        for (auto& [key, wish] : m_Wanted) {
            (void)key;
            if (wish.state == State::Wanted)
                ready.push_back({ wish.id, wish.priority });
        }

        // Coarser first : a page is only useful at once when what it falls back to exists. Within a level, the most needed first. The key breaks ties so
        // the order does not depend on the hash map.
        std::sort(ready.begin(), ready.end(), [](const TileRequest& a, const TileRequest& b) {
            if (a.id.level != b.id.level) return a.id.level < b.id.level;
            if (a.priority != b.priority) return a.priority > b.priority;
            return a.id.Key() < b.id.Key();
        });
        if (ready.size() > maxCount)
            ready.resize(maxCount);

        for (const TileRequest& request : ready)
            m_Wanted[request.id.Key()].state = State::InFlight;
        return ready;
    }

    int32_t TilePageCache::Insert(const TileId& id)
    {
        if (const auto found = m_Resident.find(id.Key()); found != m_Resident.end()) {
            m_Wanted.erase(id.Key());
            m_Pages[found->second].lastUsed = m_Frame;
            return int32_t(found->second);
        }

        uint32_t layer = 0;
        if (!m_FreeLayers.empty()) {
            layer = m_FreeLayers.back();
            m_FreeLayers.pop_back();
        } else {
            // The page unused for the longest goes. A page bound this frame is in the picture being built : never taken, and none is free, so the caller waits.
            uint64_t oldest = ~uint64_t(0);
            bool found = false;
            for (uint32_t i = 0; i < m_Capacity; ++i) {
                const Page& page = m_Pages[i];
                if (!page.used || page.lastUsed >= m_Frame)
                    continue;
                if (!found || page.lastUsed < oldest || (page.lastUsed == oldest && page.id.Key() < m_Pages[layer].id.Key())) {
                    oldest = page.lastUsed;
                    layer = i;
                    found = true;
                }
            }
            if (!found)
                return -1;
            m_Resident.erase(m_Pages[layer].id.Key());
            ++m_Evictions;
        }

        Page& page = m_Pages[layer];
        page.id = id;
        page.used = true;
        page.lastUsed = m_Frame;
        m_Resident[id.Key()] = layer;
        m_Wanted.erase(id.Key());
        return int32_t(layer);
    }

    void TilePageCache::Fail(const TileId& id)
    {
        auto it = m_Wanted.find(id.Key());
        if (it == m_Wanted.end())
            return;
        it->second.state = State::Failed;
        it->second.retryAt = m_Frame + m_RetryFrames;
    }

    void TilePageCache::Cancel(const TileId& id)
    {
        m_Wanted.erase(id.Key());
    }

    void TilePageCache::Invalidate(const TileId& id)
    {
        const auto found = m_Resident.find(id.Key());
        if (found == m_Resident.end())
            return;
        Page& page = m_Pages[found->second];
        page.used = false;
        m_FreeLayers.push_back(found->second);
        m_Resident.erase(found);
        Want(id, 0.0f);
    }

    void TilePageCache::Clear()
    {
        m_Resident.clear();
        m_Wanted.clear();
        m_FreeLayers.clear();
        for (uint32_t i = m_Capacity; i > 0; --i) {
            m_Pages[i - 1] = Page{};
            m_FreeLayers.push_back(i - 1);
        }
    }

    PageCacheStats TilePageCache::Stats() const
    {
        PageCacheStats stats;
        stats.capacity = m_Capacity;
        stats.resident = uint32_t(m_Resident.size());
        for (const auto& [key, wish] : m_Wanted) {
            (void)key;
            if (wish.state != State::Failed)
                ++stats.pending;
        }
        stats.evictions = m_Evictions;
        stats.fallbacks = m_Fallbacks;
        stats.misses = m_Misses;
        return stats;
    }
}
