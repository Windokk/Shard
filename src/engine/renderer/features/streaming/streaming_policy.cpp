#include "engine/renderer/features/streaming/streaming_policy.hpp"

#include <algorithm>
#include <cmath>
#include <queue>

namespace Shard::Engine::Rendering::Streaming {

    uint64_t BytesFrom(const std::vector<uint64_t>& mipBytes, uint32_t firstMip)
    {
        uint64_t total = 0;
        for (size_t i = firstMip; i < mipBytes.size(); i++)
            total += mipBytes[i];
        return total;
    }

    std::vector<uint32_t> FitToBudget(const std::vector<TextureDemand>& demands, uint64_t budget)
    {
        std::vector<uint32_t> mips(demands.size());
        uint64_t total = 0;
        for (size_t i = 0; i < demands.size(); i++)
        {
            mips[i] = std::min(demands[i].wantedMip, demands[i].coarsestMip);
            total += BytesFrom(demands[i].mipBytes, mips[i]);
        }
        if (budget == 0)
            return mips;

        // Cheapest first : little importance for many bytes. Each level dropped is a quarter the size, so the same texture gets dearer.
        using Drop = std::pair<double, size_t>;
        std::priority_queue<Drop, std::vector<Drop>, std::greater<Drop>> drops;
        const auto offer = [&](size_t i) {
            const TextureDemand& demand = demands[i];
            if (mips[i] < demand.coarsestMip && mips[i] < demand.mipBytes.size())
                drops.push({ double(demand.importance) / double(std::max<uint64_t>(1, demand.mipBytes[mips[i]])), i });
        };
        for (size_t i = 0; i < demands.size(); i++)
            offer(i);

        while (total > budget && !drops.empty())
        {
            const size_t i = drops.top().second;
            drops.pop();
            total -= demands[i].mipBytes[mips[i]];
            mips[i]++;
            offer(i);
        }
        return mips;
    }

    uint32_t MipForScreenSize(uint32_t textureSide, float pixelsPerUV, uint32_t coarsestMip)
    {
        if (!(pixelsPerUV > 0.0f))
            return coarsestMip;
        const float ratio = float(textureSide) / pixelsPerUV;
        if (!(ratio > 1.0f))
            return 0;
        return std::min(coarsestMip, uint32_t(std::min(std::floor(std::log2(ratio)), 31.0f)));
    }

    uint32_t MipForSide(uint32_t width, uint32_t height, uint32_t side)
    {
        uint32_t longest = std::max(width, height), mip = 0;
        while (longest > std::max(1u, side))
        {
            longest >>= 1;
            mip++;
        }
        return mip;
    }

    std::vector<size_t> PickEvictions(const std::vector<MeshCandidate>& candidates, uint64_t resident, uint64_t budget, uint64_t frame, uint64_t keepFrames)
    {
        std::vector<size_t> picked;
        if (budget == 0 || resident <= budget)
            return picked;

        std::vector<size_t> order;
        for (size_t i = 0; i < candidates.size(); i++)
            if (frame - candidates[i].lastWantedFrame > keepFrames)
                order.push_back(i);
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            if (candidates[a].lastWantedFrame != candidates[b].lastWantedFrame)
                return candidates[a].lastWantedFrame < candidates[b].lastWantedFrame;
            return candidates[a].bytes > candidates[b].bytes;
        });

        for (size_t i : order)
        {
            if (resident <= budget)
                break;
            resident -= std::min(resident, candidates[i].bytes);
            picked.push_back(i);
        }
        return picked;
    }
}
