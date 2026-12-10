#include "lightmap_data.hpp"
#include "engine/assets/hot_reloader.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <type_traits>

#include "engine/core/diagnostics/logger.hpp"
#include "engine/core/math/rgb9e5.hpp"

namespace Shard::Engine::Rendering {

    namespace {

        constexpr char kMagic[4] = { 'S', 'H', 'L', 'M' };
        constexpr uint32_t kVersion = 1;

        // Corrupt headers must not make the decoder allocate gigabytes. 16384 is the usual GL max texture size.
        constexpr uint32_t kMaxPageSize = 16384;
        constexpr uint32_t kMaxPages = 4096;

        struct FileHeader
        {
            char magic[4];
            uint32_t version;
            uint32_t pageCount;
            uint32_t reserved;
        };
        static_assert(std::is_trivially_copyable_v<FileHeader>, "FileHeader is written to disk as raw bytes");

        struct PageHeader
        {
            uint32_t width;
            uint32_t height;
        };
        static_assert(std::is_trivially_copyable_v<PageHeader>, "PageHeader is written to disk as raw bytes");

        struct SeamStencil
        {
            uint32_t texel[8];
            float weight[8];
            float kept[3];
        };

        bool AddBilinear(SeamStencil& stencil, int first, float sign, const glm::vec2& point, uint32_t width, uint32_t height, const std::vector<uint8_t>& covered)
        {
            const glm::vec2 c = point - glm::vec2(0.5f);
            const int x = int(std::floor(c.x)), y = int(std::floor(c.y));
            if (x < 0 || y < 0 || x + 1 >= int(width) || y + 1 >= int(height))
                return false;

            const float fx = c.x - float(x), fy = c.y - float(y);
            for (int k = 0; k < 4; k++)
            {
                const uint32_t index = uint32_t(y + (k >> 1)) * width + uint32_t(x + (k & 1));
                const float weight = ((k & 1) ? fx : 1.0f - fx) * ((k >> 1) ? fy : 1.0f - fy);
                if (!covered[index] && weight > 1e-3f)
                    return false;
                stencil.texel[first + k] = index;
                stencil.weight[first + k] = sign * weight;
            }
            return true;
        }

        bool SetKeptGap(SeamStencil& stencil, const std::vector<float>& color)
        {
            constexpr float kFullStitch = 0.75f;
            constexpr float kNoStitch = 1.5f;

            float gap[3];
            float difference = 0.0f, total = 0.0f;
            for (int c = 0; c < 3; c++)
            {
                float a = 0.0f, b = 0.0f;
                for (int k = 0; k < 4; k++)
                {
                    a += stencil.weight[k] * color[size_t(stencil.texel[k]) * 3 + c];
                    b -= stencil.weight[k + 4] * color[size_t(stencil.texel[k + 4]) * 3 + c];
                }
                gap[c] = a - b;
                difference += std::abs(a - b);
                total += a + b;
            }

            const float mismatch = difference / (0.5f * total + 0.02f);
            const float t = std::clamp((mismatch - kFullStitch) / (kNoStitch - kFullStitch), 0.0f, 1.0f);
            const float keep = t * t * (3.0f - 2.0f * t);
            for (int c = 0; c < 3; c++)
                stencil.kept[c] = gap[c] * keep;
            return keep < 1.0f;
        }

        void StitchSeams(uint32_t width, uint32_t height, std::vector<float>& color, const std::vector<uint8_t>& covered, const std::vector<LightmapSeam>& seams)
        {
            constexpr int kIterations = 64;
            constexpr float kPullToBaked = 0.02f;

            std::vector<SeamStencil> stencils;
            for (const LightmapSeam& seam : seams)
            {
                const float length = std::max(glm::length(seam.a1 - seam.a0), glm::length(seam.b1 - seam.b0));
                const int samples = std::clamp(int(std::ceil(length)) + 1, 2, 256);
                for (int i = 0; i < samples; i++)
                {
                    const float t = (float(i) + 0.5f) / float(samples);
                    SeamStencil stencil{};
                    if (AddBilinear(stencil, 0, 1.0f, glm::mix(seam.a0, seam.a1, t), width, height, covered) &&
                        AddBilinear(stencil, 4, -1.0f, glm::mix(seam.b0, seam.b1, t), width, height, covered) &&
                        SetKeptGap(stencil, color))
                        stencils.push_back(stencil);
                }
            }
            if (stencils.empty())
                return;

            std::vector<uint32_t> touched;
            std::vector<uint8_t> seen(size_t(width) * height, 0);
            for (const SeamStencil& stencil : stencils)
                for (uint32_t texel : stencil.texel)
                    if (!seen[texel])
                    {
                        seen[texel] = 1;
                        touched.push_back(texel);
                    }

            const std::vector<float> baked = color;
            for (int iteration = 0; iteration < kIterations; iteration++)
            {
                for (const SeamStencil& stencil : stencils)
                {
                    float difference[3] = { -stencil.kept[0], -stencil.kept[1], -stencil.kept[2] };
                    float norm = 0.0f;
                    for (int k = 0; k < 8; k++)
                    {
                        for (int c = 0; c < 3; c++)
                            difference[c] += stencil.weight[k] * color[size_t(stencil.texel[k]) * 3 + c];
                        norm += stencil.weight[k] * stencil.weight[k];
                    }
                    for (int k = 0; k < 8; k++)
                        for (int c = 0; c < 3; c++)
                            color[size_t(stencil.texel[k]) * 3 + c] -= stencil.weight[k] * difference[c] / norm;
                }

                if (iteration + 1 < kIterations)
                    for (uint32_t texel : touched)
                        for (int c = 0; c < 3; c++)
                        {
                            float& value = color[size_t(texel) * 3 + c];
                            value += (baked[size_t(texel) * 3 + c] - value) * kPullToBaked;
                        }
            }

            for (uint32_t texel : touched)
                for (int c = 0; c < 3; c++)
                    color[size_t(texel) * 3 + c] = std::max(color[size_t(texel) * 3 + c], 0.0f);
        }
    }

    bool WriteLightmapFile(const Filesystem::Path& path, const LightmapData& data)
    {
        for (const LightmapPageData& page : data.pages)
        {
            if (page.width == 0 || page.height == 0 || page.width > kMaxPageSize || page.height > kMaxPageSize ||
                page.texels.size() != size_t(page.width) * page.height)
            {
                DEBUG_ERROR("Lightmap : refusing to write '" + path.full + "', a page doesn't match its own size.");
                return false;
            }
        }
        if (data.pages.size() > kMaxPages)
        {
            DEBUG_ERROR("Lightmap : refusing to write '" + path.full + "', it has too many pages.");
            return false;
        }

        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(path.full).parent_path(), ec);

        // Binary mode, text mode on Windows would turn every 0x0A into CRLF.
        std::ofstream out(path.full, std::ios::binary | std::ios::trunc);
        if (!out.is_open())
        {
            DEBUG_ERROR("Lightmap : couldn't open '" + path.full + "' for writing.");
            return false;
        }

        FileHeader header{};
        std::memcpy(header.magic, kMagic, sizeof(kMagic));
        header.version = kVersion;
        header.pageCount = uint32_t(data.pages.size());
        out.write(reinterpret_cast<const char*>(&header), sizeof(header));

        for (const LightmapPageData& page : data.pages)
        {
            const PageHeader pageHeader{ page.width, page.height };
            out.write(reinterpret_cast<const char*>(&pageHeader), sizeof(pageHeader));
            out.write(reinterpret_cast<const char*>(page.texels.data()), std::streamsize(page.texels.size() * sizeof(uint32_t)));
        }
        out.flush();

        if (!out.good())
        {
            DEBUG_ERROR("Lightmap : error while writing '" + path.full + "'.");
            return false;
        }

        out.close();
        Assets::NoteOwnWrite(path.full);
        return true;
    }

    std::shared_ptr<LightmapData> DecodeLightmapFile(const Filesystem::Path& path)
    {
        std::ifstream in(path.full, std::ios::binary | std::ios::ate);
        if (!in.is_open())
        {
            DEBUG_ERROR("Lightmap : couldn't open '" + path.full + "'.");
            return nullptr;
        }

        const uint64_t fileSize = uint64_t(in.tellg());
        in.seekg(0, std::ios::beg);

        FileHeader header{};
        if (fileSize < sizeof(header) || !in.read(reinterpret_cast<char*>(&header), sizeof(header)))
        {
            DEBUG_ERROR("Lightmap : '" + path.full + "' is too small to be a lightmap file.");
            return nullptr;
        }

        if (std::memcmp(header.magic, kMagic, sizeof(kMagic)) != 0)
        {
            DEBUG_ERROR("Lightmap : '" + path.full + "' is not a lightmap file.");
            return nullptr;
        }

        if (header.version != kVersion)
        {
            DEBUG_ERROR("Lightmap : '" + path.full + "' is version " + std::to_string(header.version) +
                        ", this build reads version " + std::to_string(kVersion) + " - bake the lightmaps again.");
            return nullptr;
        }

        if (header.pageCount > kMaxPages)
        {
            DEBUG_ERROR("Lightmap : '" + path.full + "' has an inconsistent header.");
            return nullptr;
        }

        auto data = std::make_shared<LightmapData>();
        data->pages.reserve(header.pageCount);

        uint64_t consumed = sizeof(header);
        for (uint32_t i = 0; i < header.pageCount; i++)
        {
            PageHeader pageHeader{};
            if (consumed + sizeof(pageHeader) > fileSize || !in.read(reinterpret_cast<char*>(&pageHeader), sizeof(pageHeader)))
            {
                DEBUG_ERROR("Lightmap : '" + path.full + "' is truncated.");
                return nullptr;
            }
            consumed += sizeof(pageHeader);

            if (pageHeader.width == 0 || pageHeader.height == 0 || pageHeader.width > kMaxPageSize || pageHeader.height > kMaxPageSize)
            {
                DEBUG_ERROR("Lightmap : '" + path.full + "' has a page of an impossible size.");
                return nullptr;
            }

            const uint64_t payload = uint64_t(pageHeader.width) * pageHeader.height * sizeof(uint32_t);
            if (consumed + payload > fileSize)
            {
                DEBUG_ERROR("Lightmap : '" + path.full + "' is truncated.");
                return nullptr;
            }

            LightmapPageData page;
            page.width = pageHeader.width;
            page.height = pageHeader.height;
            page.texels.resize(size_t(pageHeader.width) * pageHeader.height);
            if (!in.read(reinterpret_cast<char*>(page.texels.data()), std::streamsize(payload)))
            {
                DEBUG_ERROR("Lightmap : read error on '" + path.full + "'.");
                return nullptr;
            }
            consumed += payload;
            data->pages.push_back(std::move(page));
        }

        if (consumed != fileSize)
        {
            DEBUG_ERROR("Lightmap : '" + path.full + "' is " + std::to_string(fileSize) + " bytes, expected " +
                        std::to_string(consumed) + " (corrupt).");
            return nullptr;
        }

        return data;
    }

    LightmapPageData EncodeLightmapPage(uint32_t width, uint32_t height, const float* rgba, int gutterPasses, const std::vector<LightmapSeam>* seams)
    {
        LightmapPageData page;
        page.width = width;
        page.height = height;
        page.texels.assign(size_t(width) * height, 0u);

        const size_t texelCount = size_t(width) * height;
        std::vector<float> color(texelCount * 3);
        std::vector<uint8_t> covered(texelCount);
        std::vector<uint8_t> hole(texelCount);
        size_t holes = 0;
        for (size_t i = 0; i < texelCount; i++)
        {
            covered[i] = rgba[i * 4 + 3] > 0.5f ? 1 : 0;
            hole[i] = (!covered[i] && rgba[i * 4 + 3] > 0.1f) ? 1 : 0;
            holes += hole[i];
            for (int c = 0; c < 3; c++)
            {
                const float v = rgba[i * 4 + c];
                color[i * 3 + c] = (covered[i] && std::isfinite(v)) ? std::max(v, 0.0f) : 0.0f;
            }
        }

        std::vector<float> nextColor;
        std::vector<uint8_t> nextCovered;
        constexpr int kMaxHolePasses = 64;
        for (int pass = 0; pass < std::max(gutterPasses, holes ? kMaxHolePasses : 0); pass++)
        {
            const bool gutterPass = pass < gutterPasses;
            nextColor = color;
            nextCovered = covered;
            bool grew = false;

            for (uint32_t y = 0; y < height; y++)
            {
                for (uint32_t x = 0; x < width; x++)
                {
                    const size_t index = size_t(y) * width + x;
                    if (covered[index] || (!gutterPass && !hole[index]))
                        continue;

                    float sum[3] = { 0.0f, 0.0f, 0.0f };
                    int neighbours = 0;
                    for (int dy = -1; dy <= 1; dy++)
                    {
                        for (int dx = -1; dx <= 1; dx++)
                        {
                            const int nx = int(x) + dx, ny = int(y) + dy;
                            if ((dx == 0 && dy == 0) || nx < 0 || ny < 0 || nx >= int(width) || ny >= int(height))
                                continue;
                            const size_t n = size_t(ny) * width + size_t(nx);
                            if (!covered[n])
                                continue;
                            for (int c = 0; c < 3; c++)
                                sum[c] += color[n * 3 + c];
                            neighbours++;
                        }
                    }

                    if (neighbours > 0)
                    {
                        for (int c = 0; c < 3; c++)
                            nextColor[index * 3 + c] = sum[c] / float(neighbours);
                        nextCovered[index] = 1;
                        if (hole[index])
                            holes--;
                        grew = true;
                    }
                }
            }

            color.swap(nextColor);
            covered.swap(nextCovered);
            if (!grew || (pass + 1 >= gutterPasses && holes == 0))
                break;
        }

        if (seams)
            StitchSeams(width, height, color, covered, *seams);

        for (size_t i = 0; i < texelCount; i++)
            page.texels[i] = covered[i] ? Core::PackRGB9E5(color[i * 3], color[i * 3 + 1], color[i * 3 + 2]) : 0u;

        return page;
    }
}
