#pragma once

#include <cstdint>
#include <vector>

namespace Shard::Engine::Rendering::Streaming {

    struct TextureDemand {
        std::vector<uint64_t> mipBytes;
        uint32_t wantedMip = 0;
        uint32_t coarsestMip = 0;
        float importance = 1.0f;
    };

    uint64_t BytesFrom(const std::vector<uint64_t>& mipBytes, uint32_t firstMip);

    // The first level to keep of every texture so that they hold in `budget` bytes (0 : no limit). Never finer than wanted, never coarser than coarsestMip.
    std::vector<uint32_t> FitToBudget(const std::vector<TextureDemand>& demands, uint64_t budget);

    uint32_t MipForScreenSize(uint32_t textureSide, float pixelsPerUV, uint32_t coarsestMip);

    uint32_t MipForSide(uint32_t width, uint32_t height, uint32_t side);

    struct MeshCandidate {
        uint64_t bytes = 0;
        uint64_t lastWantedFrame = 0;
    };

    // Which of the resident meshes to drop, least recently wanted first, until `resident` bytes hold in `budget`. Those wanted in the last `keepFrames` stay.
    std::vector<size_t> PickEvictions(const std::vector<MeshCandidate>& candidates, uint64_t resident, uint64_t budget, uint64_t frame, uint64_t keepFrames);
}
