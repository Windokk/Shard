#include "mesh_lod.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <queue>
#include <unordered_map>
#include <utility>

namespace Shard::Engine::Rendering {

    namespace {

        constexpr uint32_t kSmallPartTriangles = 64;    // a part no bigger than this is a blade or a leaf
        constexpr size_t kFoliageParts = 32;            // that many of them make a mesh foliage
        constexpr double kBorderWeight = 16.0;          // how much the outline of an open surface resists
        constexpr float kMinNormalDot = 0.2f;           // a collapse may not turn a triangle more than this

        // Sum of squared distances to a set of planes, as a symmetric 4x4 matrix
        struct Quadric {
            double a = 0, b = 0, c = 0, d = 0, e = 0, f = 0, g = 0, h = 0, i = 0, j = 0;

            void AddPlane(const glm::dvec3& n, double k, double weight)
            {
                a += weight * n.x * n.x; b += weight * n.x * n.y; c += weight * n.x * n.z; d += weight * n.x * k;
                e += weight * n.y * n.y; f += weight * n.y * n.z; g += weight * n.y * k;
                h += weight * n.z * n.z; i += weight * n.z * k;
                j += weight * k * k;
            }

            void Add(const Quadric& o)
            {
                a += o.a; b += o.b; c += o.c; d += o.d; e += o.e; f += o.f; g += o.g; h += o.h; i += o.i; j += o.j;
            }

            double Error(const glm::dvec3& p) const
            {
                return p.x * (a * p.x + 2 * b * p.y + 2 * c * p.z + 2 * d) + p.y * (e * p.y + 2 * f * p.z + 2 * g) + p.z * (h * p.z + 2 * i) + j;
            }
        };

        struct PositionHash {
            size_t operator()(const std::array<uint32_t, 3>& k) const
            {
                uint64_t x = 1469598103934665603ULL;
                for (uint32_t v : k) x = (x ^ v) * 1099511628211ULL;
                return size_t(x);
            }
        };

        // The triangles of one submesh over welded positions. A corner keeps the vertex it came from, which carries its attributes.
        struct Surface {
            struct Triangle {
                std::array<uint32_t, 3> point;
                std::array<uint32_t, 3> vertex;
                bool alive = true;
            };

            std::vector<glm::dvec3> points;
            std::vector<Triangle> triangles;
        };

        uint32_t Find(std::vector<uint32_t>& parent, uint32_t x)
        {
            while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; }
            return x;
        }

        glm::vec3 Position(const std::vector<uint8_t>& vertices, uint32_t stride, uint32_t offset, uint32_t vertex)
        {
            glm::vec3 p;
            std::memcpy(&p, vertices.data() + size_t(vertex) * stride + offset, sizeof(p));
            return p;
        }

        Surface Weld(const std::vector<uint8_t>& vertices, const std::vector<uint32_t>& indices, const SubMesh& submesh, uint32_t stride, uint32_t offset)
        {
            Surface surface;
            std::unordered_map<std::array<uint32_t, 3>, uint32_t, PositionHash> welded;
            const size_t vertexCount = vertices.size() / stride;
            const size_t end = std::min(indices.size(), submesh.indexOffset + submesh.indexCount);

            for (size_t first = submesh.indexOffset; first + 2 < end; first += 3)
            {
                Surface::Triangle triangle;
                bool valid = true;
                for (int k = 0; k < 3 && valid; ++k)
                {
                    const uint32_t vertex = indices[first + k];
                    if (vertex >= vertexCount) { valid = false; break; }
                    const glm::vec3 p = Position(vertices, stride, offset, vertex);
                    std::array<uint32_t, 3> key;
                    std::memcpy(key.data(), &p, sizeof(p));
                    const auto [it, added] = welded.try_emplace(key, uint32_t(surface.points.size()));
                    if (added) surface.points.emplace_back(p);
                    triangle.point[k] = it->second;
                    triangle.vertex[k] = vertex;
                }
                if (valid && triangle.point[0] != triangle.point[1] && triangle.point[1] != triangle.point[2] && triangle.point[0] != triangle.point[2])
                    surface.triangles.push_back(triangle);
            }
            return surface;
        }

        // The part (connected component) of every triangle, numbered from 0
        std::vector<uint32_t> Parts(const Surface& surface, uint32_t& count)
        {
            std::vector<uint32_t> parent(surface.points.size());
            std::iota(parent.begin(), parent.end(), 0u);
            for (const Surface::Triangle& t : surface.triangles)
                for (int k = 1; k < 3; ++k)
                    parent[Find(parent, t.point[k])] = Find(parent, t.point[0]);

            std::unordered_map<uint32_t, uint32_t> number;
            std::vector<uint32_t> of(surface.triangles.size());
            for (size_t i = 0; i < surface.triangles.size(); ++i)
                of[i] = number.try_emplace(Find(parent, surface.triangles[i].point[0]), uint32_t(number.size())).first->second;
            count = uint32_t(number.size());
            return of;
        }

        // Dominant direction of a symmetric matrix, by power iteration
        glm::dvec3 Dominant(const glm::dmat3& m, glm::dvec3 v)
        {
            for (int i = 0; i < 24; ++i)
            {
                const glm::dvec3 next = m * v;
                const double length = glm::length(next);
                if (length < 1e-30) break;
                v = next / length;
            }
            return v;
        }

        // Widens one blade across its width : the direction across both its length and the way its faces look, so that a bent blade is not bent further
        void Widen(Surface& surface, const std::vector<size_t>& triangles, double widen)
        {
            std::vector<uint32_t> points;
            glm::dvec3 facing(0.0);
            for (size_t i : triangles)
            {
                const Surface::Triangle& t = surface.triangles[i];
                points.insert(points.end(), t.point.begin(), t.point.end());
                const glm::dvec3 n = glm::cross(surface.points[t.point[1]] - surface.points[t.point[0]], surface.points[t.point[2]] - surface.points[t.point[0]]);
                facing += glm::dot(n, facing) < 0.0 ? -n : n;     // both sides of a blade count the same way
            }
            std::sort(points.begin(), points.end());
            points.erase(std::unique(points.begin(), points.end()), points.end());
            if (points.size() < 3) return;

            glm::dvec3 centre(0.0);
            for (uint32_t p : points) centre += surface.points[p];
            centre /= double(points.size());

            glm::dmat3 covariance(0.0);
            for (uint32_t p : points)
            {
                const glm::dvec3 d = surface.points[p] - centre;
                covariance += glm::outerProduct(d, d);
            }
            const glm::dvec3 along = Dominant(covariance, glm::normalize(glm::dvec3(0.31, 0.89, 0.33)));
            glm::dvec3 across = glm::cross(along, facing);
            if (glm::length(across) < 1e-20) return;
            across = glm::normalize(across);

            for (uint32_t p : points)
                surface.points[p] += across * (glm::dot(surface.points[p] - centre, across) * (widen - 1.0));
        }

        // Keeps a share of the small parts of a foliage mesh, spread evenly, and widens them. Other meshes are left as they are.
        void Thin(Surface& surface, const MeshLodTarget& target)
        {
            uint32_t partCount = 0;
            const std::vector<uint32_t> partOf = Parts(surface, partCount);
            std::vector<std::vector<size_t>> trianglesOf(partCount);
            for (size_t i = 0; i < surface.triangles.size(); ++i) trianglesOf[partOf[i]].push_back(i);

            std::vector<uint32_t> small;
            for (uint32_t part = 0; part < partCount; ++part)
                if (trianglesOf[part].size() <= kSmallPartTriangles) small.push_back(part);
            if (small.size() < kFoliageParts) return;

            // every n-th part of a shuffled order : the same for every run, and a level keeps a subset of the finer one
            std::sort(small.begin(), small.end(), [](uint32_t a, uint32_t b) {
                const uint32_t x = a * 2654435761u, y = b * 2654435761u;
                return x != y ? x < y : a < b;
            });
            const size_t kept = std::max<size_t>(1, size_t(std::ceil(double(small.size()) * std::clamp(target.parts, 0.f, 1.f))));

            for (size_t i = 0; i < small.size(); ++i)
            {
                if (i < kept) Widen(surface, trianglesOf[small[i]], double(target.widen));
                else
                    for (size_t t : trianglesOf[small[i]]) surface.triangles[t].alive = false;
            }
        }

        // Collapses edges, cheapest first, until `goal` triangles are left or nothing can go. A collapse moves a point onto a neighbour : no new vertex.
        void Collapse(Surface& surface, size_t goal)
        {
            auto& points = surface.points;
            auto& triangles = surface.triangles;

            std::vector<std::vector<uint32_t>> around(points.size());
            std::vector<Quadric> quadric(points.size());
            size_t alive = 0;

            uint32_t partCount = 0;
            const std::vector<uint32_t> partOf = Parts(surface, partCount);
            std::vector<uint32_t> left(partCount, 0);       // triangles of each part : none is collapsed away

            std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> edges;     // edge : number of triangles, one of them
            const auto edgeKey = [](uint32_t a, uint32_t b) { return (uint64_t(std::min(a, b)) << 32) | std::max(a, b); };
            const auto normalOf = [&](const std::array<uint32_t, 3>& p) {
                return glm::cross(points[p[1]] - points[p[0]], points[p[2]] - points[p[0]]);
            };

            for (uint32_t t = 0; t < triangles.size(); ++t)
            {
                if (!triangles[t].alive) continue;
                ++alive;
                ++left[partOf[t]];
                const glm::dvec3 n = normalOf(triangles[t].point);
                const double area = glm::length(n);
                for (int k = 0; k < 3; ++k)
                {
                    const uint32_t p = triangles[t].point[k];
                    around[p].push_back(t);
                    if (area > 0.0) quadric[p].AddPlane(n / area, -glm::dot(n / area, points[p]), area);
                    auto& edge = edges[edgeKey(p, triangles[t].point[(k + 1) % 3])];
                    ++edge.first;
                    edge.second = t;
                }
            }

            // the outline of an open surface : a plane through each border edge, across its triangle
            for (const auto& [key, edge] : edges)
            {
                if (edge.first != 1) continue;
                const uint32_t a = uint32_t(key >> 32), b = uint32_t(key);
                const glm::dvec3 along = points[b] - points[a];
                const glm::dvec3 n = glm::cross(along, normalOf(triangles[edge.second].point));
                const double length = glm::length(n);
                if (length <= 0.0) continue;
                const double weight = kBorderWeight * glm::dot(along, along);
                quadric[a].AddPlane(n / length, -glm::dot(n / length, points[a]), weight);
                quadric[b].AddPlane(n / length, -glm::dot(n / length, points[b]), weight);
            }

            struct Candidate {
                double cost;
                uint32_t from, to, fromVersion, toVersion;
                bool operator>(const Candidate& o) const { return cost != o.cost ? cost > o.cost : from != o.from ? from > o.from : to > o.to; }
            };
            std::priority_queue<Candidate, std::vector<Candidate>, std::greater<Candidate>> queue;
            std::vector<uint32_t> version(points.size(), 0);

            const auto offer = [&](uint32_t from, uint32_t to) {
                Quadric sum = quadric[from];
                sum.Add(quadric[to]);
                queue.push({ sum.Error(points[to]), from, to, version[from], version[to] });
            };
            for (const auto& [key, edge] : edges)
            {
                offer(uint32_t(key >> 32), uint32_t(key));
                offer(uint32_t(key), uint32_t(key >> 32));
            }

            const auto has = [](const Surface::Triangle& t, uint32_t p) { return t.point[0] == p || t.point[1] == p || t.point[2] == p; };
            std::vector<std::pair<uint32_t, uint32_t>> wedges;     // a vertex at `from`, the vertex at `to` it turns into

            while (alive > goal && !queue.empty())
            {
                const Candidate c = queue.top();
                queue.pop();
                if (c.fromVersion != version[c.from] || c.toVersion != version[c.to]) continue;

                // the vertices on each side of the edge : across a UV seam there is one pair per side, and every corner of `from` needs one
                wedges.clear();
                size_t dying = 0;
                uint32_t part = 0;
                for (uint32_t t : around[c.from])
                {
                    if (!triangles[t].alive || !has(triangles[t], c.to)) continue;
                    ++dying;
                    part = partOf[t];
                    uint32_t fromVertex = 0, toVertex = 0;
                    for (int k = 0; k < 3; ++k)
                    {
                        if (triangles[t].point[k] == c.from) fromVertex = triangles[t].vertex[k];
                        if (triangles[t].point[k] == c.to) toVertex = triangles[t].vertex[k];
                    }
                    wedges.emplace_back(fromVertex, toVertex);
                }
                if (dying == 0 || left[part] <= dying + 1) continue;

                const auto partner = [&](uint32_t vertex) {
                    for (const auto& w : wedges)
                        if (w.first == vertex) return int64_t(w.second);
                    return int64_t(-1);
                };

                bool allowed = true;
                for (uint32_t t : around[c.from])
                {
                    const Surface::Triangle& triangle = triangles[t];
                    if (!triangle.alive || has(triangle, c.to)) continue;
                    std::array<uint32_t, 3> moved = triangle.point;
                    for (int k = 0; k < 3; ++k)
                        if (moved[k] == c.from)
                        {
                            moved[k] = c.to;
                            if (partner(triangle.vertex[k]) < 0) allowed = false;
                        }
                    const glm::dvec3 before = normalOf(triangle.point), after = normalOf(moved);
                    const double lengths = glm::length(before) * glm::length(after);
                    if (lengths <= 0.0 || glm::dot(before, after) < kMinNormalDot * lengths) allowed = false;
                    if (!allowed) break;
                }
                if (!allowed) continue;

                for (uint32_t t : around[c.from])
                {
                    Surface::Triangle& triangle = triangles[t];
                    if (!triangle.alive) continue;
                    if (has(triangle, c.to))
                    {
                        triangle.alive = false;
                        --alive;
                        --left[partOf[t]];
                        continue;
                    }
                    for (int k = 0; k < 3; ++k)
                        if (triangle.point[k] == c.from)
                        {
                            triangle.point[k] = c.to;
                            triangle.vertex[k] = uint32_t(partner(triangle.vertex[k]));
                        }
                    around[c.to].push_back(t);
                }
                around[c.from].clear();
                quadric[c.to].Add(quadric[c.from]);
                ++version[c.from];
                ++version[c.to];

                for (uint32_t t : around[c.to])
                {
                    if (!triangles[t].alive) continue;
                    for (uint32_t p : triangles[t].point)
                    {
                        if (p == c.to) continue;
                        offer(c.to, p);
                        offer(p, c.to);
                    }
                }
            }
        }

        MeshCPUData BuildLevel(const MeshCPUData& source, const MeshLodTarget& target, uint32_t stride, uint32_t offset)
        {
            MeshCPUData level;
            level.layout = source.layout;
            level.lightmapTiles = source.lightmapTiles;

            std::unordered_map<uint32_t, uint32_t> moved;      // source vertex : vertex of the level
            for (const SubMesh& submesh : source.submeshes)
            {
                Surface surface = Weld(source.vertices, source.indices, submesh, stride, offset);
                const size_t goal = size_t(std::ceil(double(surface.triangles.size()) * std::clamp(target.triangles, 0.f, 1.f)));
                Thin(surface, target);
                Collapse(surface, goal);

                SubMesh made = submesh;
                made.indexOffset = level.indices.size();
                made.boundsMin = glm::vec3(std::numeric_limits<float>::max());
                made.boundsMax = glm::vec3(std::numeric_limits<float>::lowest());
                moved.clear();
                for (const Surface::Triangle& triangle : surface.triangles)
                {
                    if (!triangle.alive) continue;
                    for (int k = 0; k < 3; ++k)
                    {
                        const auto [it, added] = moved.try_emplace(triangle.vertex[k], uint32_t(level.vertices.size() / stride));
                        const glm::vec3 p(surface.points[triangle.point[k]]);
                        if (added)
                        {
                            const uint8_t* from = source.vertices.data() + size_t(triangle.vertex[k]) * stride;
                            level.vertices.insert(level.vertices.end(), from, from + stride);
                            std::memcpy(level.vertices.data() + size_t(it->second) * stride + offset, &p, sizeof(p));
                        }
                        level.indices.push_back(it->second);
                        made.boundsMin = glm::min(made.boundsMin, p);
                        made.boundsMax = glm::max(made.boundsMax, p);
                    }
                }
                made.indexCount = level.indices.size() - made.indexOffset;
                made.vertexCount = moved.size();
                if (made.indexCount == 0) made.boundsMin = made.boundsMax = glm::vec3(0.0f);
                else
                {
                    level.boundsMin = glm::min(level.boundsMin, made.boundsMin);
                    level.boundsMax = glm::max(level.boundsMax, made.boundsMax);
                }
                level.submeshes.push_back(made);
            }
            level.success = !level.indices.empty();
            return level;
        }
    }

    std::vector<MeshCPUData> BuildMeshLods(const MeshCPUData& source, const std::vector<MeshLodTarget>& targets)
    {
        std::vector<MeshCPUData> levels;
        const uint32_t stride = source.layout.GetStride();
        int64_t offset = -1;
        for (const VertexElement& element : source.layout.GetElements())
            if (element.name == "aPos") offset = element.offset;
        if (stride == 0 || offset < 0 || offset + sizeof(glm::vec3) > stride || source.vertices.size() % stride != 0)
            return levels;

        size_t previous = source.indices.size();
        for (const MeshLodTarget& target : targets)
        {
            MeshCPUData level = BuildLevel(source, target, stride, uint32_t(offset));
            if (!level.success || level.indices.size() * 10 > previous * 7)
                break;
            previous = level.indices.size();
            levels.push_back(std::move(level));
        }
        return levels;
    }
}
