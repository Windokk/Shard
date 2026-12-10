#include "lightmap_raster.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace Shard::Engine::Rendering {

    namespace {

        glm::vec3 ReadVec3(const uint8_t* vertex, uint32_t offset)
        {
            glm::vec3 v;
            std::memcpy(&v, vertex + offset, sizeof(v));
            return v;
        }

        glm::vec2 ReadVec2(const uint8_t* vertex, uint32_t offset)
        {
            glm::vec2 v;
            std::memcpy(&v, vertex + offset, sizeof(v));
            return v;
        }

        glm::vec2 PageTexel(const LightmapRasterInstance& instance, const glm::vec2& uv)
        {
            const glm::vec2 local = uv * float(instance.tiles) - glm::vec2(float(instance.tileX), float(instance.tileY));
            return glm::vec2(float(instance.x), float(instance.y)) + local * float(instance.resolution);
        }

        bool InTile(const LightmapRasterInstance& instance, const glm::vec2& texel)
        {
            const glm::vec2 local = texel - glm::vec2(float(instance.x), float(instance.y));
            const float limit = float(instance.resolution) + 0.01f;
            return local.x >= -0.01f && local.y >= -0.01f && local.x <= limit && local.y <= limit;
        }

        struct TexelSample
        {
            glm::vec3 position;
            glm::vec3 normal;
            glm::vec3 geometric;
            float texelWorldSize;
        };

        void WriteTexel(LightmapPageRaster& raster, uint32_t x, uint32_t y, const TexelSample& sample)
        {
            const size_t i = (size_t(y) * raster.size + x) * 4;
            raster.position[i + 0] = sample.position.x;
            raster.position[i + 1] = sample.position.y;
            raster.position[i + 2] = sample.position.z;
            raster.position[i + 3] = sample.texelWorldSize;
            raster.normal[i + 0] = sample.normal.x;
            raster.normal[i + 1] = sample.normal.y;
            raster.normal[i + 2] = sample.normal.z;
            raster.normal[i + 3] = 1.0f;
            raster.geometric[i + 0] = sample.geometric.x;
            raster.geometric[i + 1] = sample.geometric.y;
            raster.geometric[i + 2] = sample.geometric.z;
            raster.geometric[i + 3] = 1.0f;
        }

        void CollectSeams(const LightmapRasterInstance& instance, std::vector<LightmapSeam>& seams)
        {
            if (instance.normalOffset < 0)
                return;

            struct Key
            {
                int64_t x, y, z;
                bool operator==(const Key& o) const { return x == o.x && y == o.y && z == o.z; }
            };
            struct KeyHash
            {
                size_t operator()(const Key& k) const
                {
                    return size_t((uint64_t(k.x) * 0x9E3779B97F4A7C15ull) ^ (uint64_t(k.y) * 0xC2B2AE3D27D4EB4Full) ^ (uint64_t(k.z) * 0x165667B19E3779F9ull));
                }
            };
            struct Edge { uint64_t key; uint32_t from, to; };

            std::unordered_map<Key, uint32_t, KeyHash> positions;
            std::unordered_map<uint32_t, uint32_t> welded;
            auto weld = [&](uint32_t index) {
                const auto found = welded.find(index);
                if (found != welded.end())
                    return found->second;
                const glm::vec3 p = ReadVec3(instance.vertices + size_t(index) * instance.vertexStride, instance.positionOffset);
                const Key key{ std::llround(p.x * 1e5), std::llround(p.y * 1e5), std::llround(p.z * 1e5) };
                const uint32_t id = positions.emplace(key, uint32_t(positions.size())).first->second;
                welded.emplace(index, id);
                return id;
            };

            std::vector<Edge> edges;
            edges.reserve(instance.indexCount);
            for (size_t t = 0; t + 2 < instance.indexCount; t += 3)
                for (int k = 0; k < 3; k++)
                {
                    uint32_t from = instance.indices[t + k], to = instance.indices[t + (k + 1) % 3];
                    uint32_t a = weld(from), b = weld(to);
                    if (a == b)
                        continue;
                    if (a > b)
                    {
                        std::swap(a, b);
                        std::swap(from, to);
                    }
                    edges.push_back({ (uint64_t(a) << 32) | b, from, to });
                }
            std::sort(edges.begin(), edges.end(), [](const Edge& l, const Edge& r) { return l.key < r.key; });

            auto texel = [&](uint32_t index) {
                const glm::vec2 uv = ReadVec2(instance.vertices + size_t(index) * instance.vertexStride, instance.lightmapUVOffset);
                return PageTexel(instance, uv);
            };
            auto normal = [&](uint32_t index) {
                return ReadVec3(instance.vertices + size_t(index) * instance.vertexStride, uint32_t(instance.normalOffset));
            };
            auto smooth = [&](uint32_t l, uint32_t r) {
                const glm::vec3 a = normal(l), b = normal(r);
                const float length = glm::length(a) * glm::length(b);
                return length > 1e-12f && glm::dot(a, b) > 0.866f * length;
            };

            for (size_t i = 0; i < edges.size();)
            {
                size_t j = i + 1;
                while (j < edges.size() && edges[j].key == edges[i].key)
                    j++;

                if (j - i == 2 && smooth(edges[i].from, edges[i + 1].from) && smooth(edges[i].to, edges[i + 1].to))
                {
                    const LightmapSeam seam{ texel(edges[i].from), texel(edges[i].to), texel(edges[i + 1].from), texel(edges[i + 1].to) };
                    const bool inTile = InTile(instance, seam.a0) && InTile(instance, seam.a1) && InTile(instance, seam.b0) && InTile(instance, seam.b1);
                    if (inTile && (glm::length(seam.a0 - seam.b0) > 0.01f || glm::length(seam.a1 - seam.b1) > 0.01f))
                        seams.push_back(seam);
                }
                i = j;
            }
        }
    }

    std::shared_ptr<LightmapPageRaster> RasterizeLightmapPage(uint32_t pageSize, const std::vector<LightmapRasterInstance>& instances)
    {
        auto raster = std::make_shared<LightmapPageRaster>();
        raster->size = pageSize;
        const size_t count = size_t(pageSize) * pageSize * 4;
        raster->position.assign(count, 0.0f);
        raster->normal.assign(count, 0.0f);
        raster->geometric.assign(count, 0.0f);

        const int size = int(pageSize);

        for (const LightmapRasterInstance& instance : instances)
        {
            if (!instance.vertices || !instance.indices || instance.resolution == 0)
                continue;

            CollectSeams(instance, raster->seams);

            const glm::mat3 linear(instance.worldMatrix);
            const glm::mat3 normalMatrix = glm::transpose(glm::inverse(linear));
            for (size_t t = 0; t + 2 < instance.indexCount; t += 3)
            {
                const uint8_t* vertex[3] = {
                    instance.vertices + size_t(instance.indices[t]) * instance.vertexStride,
                    instance.vertices + size_t(instance.indices[t + 1]) * instance.vertexStride,
                    instance.vertices + size_t(instance.indices[t + 2]) * instance.vertexStride,
                };

                glm::vec3 world[3];
                glm::vec3 smooth[3];
                glm::vec2 texel[3];
                for (int k = 0; k < 3; k++)
                {
                    world[k] = glm::vec3(instance.worldMatrix * glm::vec4(ReadVec3(vertex[k], instance.positionOffset), 1.0f));
                    smooth[k] = instance.normalOffset >= 0 ? normalMatrix * ReadVec3(vertex[k], uint32_t(instance.normalOffset)) : glm::vec3(0.0f);
                    const glm::vec2 uv = ReadVec2(vertex[k], instance.lightmapUVOffset);
                    texel[k] = PageTexel(instance, uv);
                }

                if (instance.tiles > 1 && !InTile(instance, (texel[0] + texel[1] + texel[2]) / 3.0f))
                    continue;

                const glm::vec3 faceVector = glm::cross(world[1] - world[0], world[2] - world[0]);
                const float faceLength = glm::length(faceVector);
                const float worldArea = 0.5f * faceLength;
                if (faceLength < 1e-20f)
                    continue;
                const glm::vec3 faceNormal = faceVector / faceLength;

                const float texelArea2 = (texel[1].x - texel[0].x) * (texel[2].y - texel[0].y) - (texel[1].y - texel[0].y) * (texel[2].x - texel[0].x);
                if (std::abs(texelArea2) < 1e-9f)
                    continue;

                const float texelWorldSize = std::sqrt(worldArea / (0.5f * std::abs(texelArea2)));

                auto sampleAt = [&](float w0, float w1, float w2) {
                    TexelSample sample;
                    sample.position = world[0] * w0 + world[1] * w1 + world[2] * w2;
                    glm::vec3 n = smooth[0] * w0 + smooth[1] * w1 + smooth[2] * w2;
                    const float nl = glm::length(n);
                    n = nl > 1e-12f ? n / nl : faceNormal;
                    sample.normal = n;
                    sample.geometric = glm::dot(faceNormal, n) < 0.0f ? -faceNormal : faceNormal;
                    sample.texelWorldSize = texelWorldSize;
                    return sample;
                };

                const int x0 = std::max(0, int(std::floor(std::min({ texel[0].x, texel[1].x, texel[2].x }))));
                const int x1 = std::min(size - 1, int(std::ceil(std::max({ texel[0].x, texel[1].x, texel[2].x }))));
                const int y0 = std::max(0, int(std::floor(std::min({ texel[0].y, texel[1].y, texel[2].y }))));
                const int y1 = std::min(size - 1, int(std::ceil(std::max({ texel[0].y, texel[1].y, texel[2].y }))));

                bool coveredAny = false;
                for (int y = y0; y <= y1; y++)
                {
                    for (int x = x0; x <= x1; x++)
                    {
                        const glm::vec2 p(float(x) + 0.5f, float(y) + 0.5f);
                        const float w0 = ((texel[1].x - p.x) * (texel[2].y - p.y) - (texel[1].y - p.y) * (texel[2].x - p.x)) / texelArea2;
                        const float w1 = ((texel[2].x - p.x) * (texel[0].y - p.y) - (texel[2].y - p.y) * (texel[0].x - p.x)) / texelArea2;
                        const float w2 = 1.0f - w0 - w1;
                        constexpr float kInside = -1e-5f;
                        if (w0 < kInside || w1 < kInside || w2 < kInside)
                            continue;

                        coveredAny = true;
                        if (!raster->IsCovered(uint32_t(x), uint32_t(y)))
                            WriteTexel(*raster, uint32_t(x), uint32_t(y), sampleAt(w0, w1, w2));
                    }
                }

                if (!coveredAny)
                {
                    const glm::vec2 centre = (texel[0] + texel[1] + texel[2]) / 3.0f;
                    const int cx = int(std::floor(centre.x)), cy = int(std::floor(centre.y));
                    if (cx >= 0 && cy >= 0 && cx < size && cy < size && !raster->IsCovered(uint32_t(cx), uint32_t(cy)))
                        WriteTexel(*raster, uint32_t(cx), uint32_t(cy), sampleAt(1.0f / 3.0f, 1.0f / 3.0f, 1.0f / 3.0f));
                }
            }
        }

        for (uint32_t y = 0; y < pageSize; y++)
            for (uint32_t x = 0; x < pageSize; x++)
                if (raster->IsCovered(x, y))
                    raster->texelList.push_back((y << 16) | x);

        return raster;
    }
}
