#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "engine/renderer/features/tiled_surface/tile_id.hpp"

// The residency of the tiles of a surface in a page atlas (a texture array whose layers hold one tile each) : which tile is in which layer, which are asked for, which
// leave when the atlas is full. Pure bookkeeping on the CPU : the owner uploads the data (Texture2DArray::UpdateLayers) into the layer Insert gave, and draws with the
// layer Bind answers.
//
// A tile that is not there yet is never a hole : Bind answers the nearest ancestor that is, with the part of its page the tile covers, so the ground shows blurry
// and sharpens as the finer pages arrive. The ancestors are asked for first (a request for a tile asks for its missing parents before it), so there is always a coarse
// page to fall back to once the first ones are loaded.
namespace Shard::Engine::Rendering::TiledSurface {

    // How to read a tile from the atlas : `layer` is the page, and the tile's (0..1) coordinates map into it as uv * scale + offset. A fallback to an ancestor `levelsUp`
    // above has scale 1 / 2^levelsUp, and the offset of the tile's place inside the ancestor.
    struct TileBinding {
        int32_t layer = -1;         // -1 : nothing is loaded for this tile or any ancestor : draw nothing, or the flat base
        float scale = 1.0f;
        float offsetX = 0.0f;
        float offsetY = 0.0f;
        uint32_t levelsUp = 0;      // 0 : the tile's own page
    };

    // The heights the samples of one page stand for : offset + s / 65535 * scale metres above the reference surface
    struct PageHeightRange {
        float offset = 0.0f;
        float scale = 1000.0f;
    };

    struct TileRequest {
        TileId id;
        // The larger, the sooner (the screen error of the tile that needs it, plus a boost for the levels the others depend on)
        float priority = 0.0f;
    };

    struct PageCacheStats {
        uint32_t capacity = 0;
        uint32_t resident = 0;
        uint32_t pending = 0;       // asked for and not delivered
        uint32_t evictions = 0;     // total since the cache was made
        uint32_t fallbacks = 0;     // Bind answers this frame that were not the tile's own page
        uint32_t misses = 0;        // Bind answers this frame with no page at all
    };

    class TilePageCache {
    public:
        // `capacity` pages. `retryFrames` : how long a tile whose data failed to load is left alone before it is asked for again.
        explicit TilePageCache(uint32_t capacity, uint32_t retryFrames = 120);

        // Starts a frame : the pages Bind touches from now on are the ones in use, and are not evicted before the next frame.
        void BeginFrame(uint64_t frame);

        // The page to draw `id` with this frame, whatever is loaded. A tile that is not resident is queued for loading (with its missing ancestors) with `priority`.
        TileBinding Bind(const TileId& id, float priority = 0.0f);

        // The page Bind would answer, kept in use for this frame, without asking for what is missing : for a tile only a shadow map sees
        TileBinding Peek(const TileId& id);

        // The tiles to load, the most useful first (coarser levels before finer, then by priority), at most `maxCount`. They are marked in flight : they are not returned
        // again until Insert, Fail or Cancel.
        std::vector<TileRequest> TakeRequests(size_t maxCount);

        // The data of `id` has arrived : takes a layer for it (evicting the page nobody used for the longest if the atlas is full) and returns it, ready to be filled.
        // -1 when every page is in use this frame : try again next frame, the request stays open. A tile already resident returns its layer.
        int32_t Insert(const TileId& id);

        // The data of `id` is not available (no source covers it) : do not ask again for `retryFrames` frames.
        void Fail(const TileId& id);

        // Forget a request that is no longer needed (the view moved on) : it can be asked again at once.
        void Cancel(const TileId& id);

        // Drops a page whose data changed (an edit) : the tile is asked for again, and Bind shows the ancestor until it is.
        void Invalidate(const TileId& id);

        // Drops every page and request (a new landscape)
        void Clear();

        bool IsResident(const TileId& id) const { return m_Resident.count(id.Key()) != 0; }
        bool IsPending(const TileId& id) const { auto it = m_Wanted.find(id.Key()); return it != m_Wanted.end() && it->second.state != State::Failed; }
        uint32_t Capacity() const { return m_Capacity; }

        PageCacheStats Stats() const;

    private:
        enum class State : uint8_t { Wanted, InFlight, Failed };

        struct Page {
            TileId id;
            uint64_t lastUsed = 0;   // the frame it was last bound in
            bool used = false;       // false : the layer is free
        };

        struct Wish {
            TileId id;
            float priority = 0.0f;
            State state = State::Wanted;
            uint64_t retryAt = 0;    // Failed : the frame it can be asked for again
        };

        void Want(const TileId& id, float priority);

        uint32_t m_Capacity;
        uint32_t m_RetryFrames;
        uint64_t m_Frame = 0;
        uint32_t m_Evictions = 0;
        uint32_t m_Fallbacks = 0;
        uint32_t m_Misses = 0;

        std::vector<Page> m_Pages;
        std::vector<uint32_t> m_FreeLayers;
        std::unordered_map<uint64_t, uint32_t> m_Resident;   // tile key -> layer
        std::unordered_map<uint64_t, Wish> m_Wanted;
    };
}
