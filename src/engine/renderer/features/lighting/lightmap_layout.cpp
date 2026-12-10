#include "lightmap_layout.hpp"

#include <algorithm>
#include <cmath>

#include "engine/core/math/rect_packer.hpp"

namespace Shard::Engine::Rendering {

    namespace {

        constexpr uint32_t kGap = 1;

        uint32_t NextPowerOfTwo(uint32_t value)
        {
            uint32_t power = 1;
            while (power < value)
                power <<= 1;
            return power;
        }
    }

    uint32_t LightmapResolutionFor(const LightmapInstanceInput& instance, const LightmapSettings& settings)
    {
        const uint32_t largest = std::max(settings.minResolution, settings.maxResolution);
        const uint32_t limit = std::min(largest, std::max(settings.maxPageSize, 2u * kGap + 1u) - 2u * kGap);

        const uint32_t tiles = std::max(instance.tiles, 1u);
        if (instance.resolutionOverride > 0)
            return std::clamp((instance.resolutionOverride + tiles - 1) / tiles, 1u, limit);

        float wanted = float(settings.minResolution);
        if (instance.surfaceArea > 0.0f && instance.uvArea > 1e-6f)
            wanted = std::sqrt(instance.surfaceArea / instance.uvArea) * settings.texelsPerMeter / float(tiles);

        return std::clamp(uint32_t(std::lround(std::max(wanted, 0.0f))), std::min(settings.minResolution, limit), limit);
    }

    LightmapLayout PlanLightmapLayout(const std::vector<LightmapInstanceInput>& instances, const LightmapSettings& settings)
    {
        LightmapLayout layout;
        if (instances.empty())
            return layout;

        const uint32_t maxPage = std::max(NextPowerOfTwo(std::max(settings.maxPageSize, 16u)), 16u);

        // A tiled instance has one page per tile, so that all its tiles share the same place in their page.
        std::vector<Core::PackRect> rects;
        std::vector<size_t> packed;
        uint32_t tiledPages = 0;
        uint32_t pageSize = 16;
        double totalArea = 0.0;
        for (size_t i = 0; i < instances.size(); i++)
        {
            const uint32_t tiles = std::max(instances[i].tiles, 1u);
            const uint32_t resolution = LightmapResolutionFor(instances[i], settings);
            for (uint32_t tile = 0; tile < tiles * tiles; tile++)
            {
                LightmapPlacement placement;
                placement.key = instances[i].key;
                placement.instance = i;
                placement.tile = tile;
                placement.tiles = tiles;
                placement.resolution = resolution;
                if (tiles > 1)
                {
                    placement.page = tiledPages++;
                    placement.x = kGap;
                    placement.y = kGap;
                    pageSize = std::max(pageSize, std::min(maxPage, NextPowerOfTwo(resolution + 2 * kGap)));
                }
                else
                {
                    const float side = float(resolution + 2 * kGap);
                    Core::PackRect rect;
                    rect.w = side;
                    rect.h = side;
                    rects.push_back(rect);
                    packed.push_back(layout.placements.size());
                    totalArea += double(side) * side;
                }
                layout.placements.push_back(placement);
            }
        }

        int bins = 0;
        if (!rects.empty())
        {
            pageSize = std::min(maxPage, std::max(pageSize, NextPowerOfTwo(uint32_t(std::ceil(std::sqrt(totalArea * 1.1))))));
            for (;;)
            {
                bins = Core::PackRectsShelf(rects, float(pageSize), float(pageSize), 1);
                if (bins == 1 || pageSize >= maxPage)
                    break;
                pageSize *= 2;
            }

            if (bins != 1)
            {
                pageSize = maxPage;
                bins = Core::PackRectsShelf(rects, float(pageSize), float(pageSize));
            }
        }

        for (size_t i = 0; i < packed.size(); i++)
        {
            LightmapPlacement& placement = layout.placements[packed[i]];
            placement.page = tiledPages + uint32_t(std::max(rects[i].bin, 0));
            placement.x = uint32_t(rects[i].x) + kGap;
            placement.y = uint32_t(rects[i].y) + kGap;
        }

        layout.pageSize = pageSize;
        layout.pageCount = tiledPages + uint32_t(std::max(bins, 0));
        return layout;
    }
}
