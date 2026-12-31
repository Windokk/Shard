#include "convex_decomposition.hpp"

#include <Jolt/Jolt.h>
#include <Jolt/Geometry/ConvexHullBuilder.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <future>
#include <limits>
#include <numeric>
#include <thread>
#include <unordered_map>

// 1. The mesh is rasterized in a voxel grid. What a flood fill from outside does not reach is material.
// 2. The triangles are grouped by connectivity.
// 3. A group whose hull strays too far from the material is cut in two by a plane, until every group is close to convex.
// 4. Groups are merged back while the hull of the two stays close to the material, or while there are too many of them.

namespace Shard::Engine::Physics
{
    namespace
    {
        using Points = std::vector<glm::vec3>;
        struct Triangle { glm::vec3 v[3]; };
        using Surface = std::vector<Triangle>;

        constexpr size_t kMaxStartingGroups = 96;
        constexpr size_t kMaxGroups = 192;
        constexpr size_t kMaxIslandsPerCut = 8;
        constexpr size_t kMaxTrianglesPerEvaluation = 3000;
        constexpr int kDirections = 162;

        struct Box
        {
            glm::vec3 low = glm::vec3(std::numeric_limits<float>::max());
            glm::vec3 high = glm::vec3(std::numeric_limits<float>::lowest());

            void Add(const glm::vec3& p) { low = glm::min(low, p); high = glm::max(high, p); }
            void Add(const Box& other) { low = glm::min(low, other.low); high = glm::max(high, other.high); }
            glm::vec3 Size() const { return high - low; }
            float Extent() const { const glm::vec3 size = Size(); return std::max({ size.x, size.y, size.z, 0.0f }); }
        };

        float Gap(const Box& a, const Box& b)
        {
            return glm::length(glm::max(glm::max(a.low - b.high, b.low - a.high), glm::vec3(0.0f)));
        }

        // Gives the same id to positions that are closer than the step.
        class Welder
        {
            public:
                explicit Welder(float step) : m_Scale(1.0 / double(step)) {}

                uint32_t Id(const glm::vec3& p)
                {
                    const Key key{ std::llround(double(p.x) * m_Scale), std::llround(double(p.y) * m_Scale), std::llround(double(p.z) * m_Scale) };
                    const auto [it, added] = m_Ids.try_emplace(key, uint32_t(m_Points.size()));
                    if (added)
                        m_Points.push_back(p);
                    return it->second;
                }

                Points& Unique() { return m_Points; }

            private:
                struct Key { long long x, y, z; bool operator==(const Key& o) const { return x == o.x && y == o.y && z == o.z; } };
                struct Hash { size_t operator()(const Key& k) const { return size_t(k.x * 73856093ll) ^ size_t(k.y * 19349663ll) ^ size_t(k.z * 83492791ll); } };

                double m_Scale;
                std::unordered_map<Key, uint32_t, Hash> m_Ids;
                Points m_Points;
        };

        std::vector<Surface> Islands(const Surface& surface, float weld)
        {
            Welder welder(weld);
            std::vector<uint32_t> ids;
            ids.reserve(surface.size() * 3);
            for (const Triangle& t : surface)
                for (const glm::vec3& v : t.v)
                    ids.push_back(welder.Id(v));

            std::vector<uint32_t> parent(welder.Unique().size());
            std::iota(parent.begin(), parent.end(), 0u);
            auto find = [&parent](uint32_t i) {
                while (parent[i] != i)
                    i = parent[i] = parent[parent[i]];
                return i;
            };
            for (size_t t = 0; t < surface.size(); ++t)
            {
                parent[find(ids[t * 3 + 1])] = find(ids[t * 3]);
                parent[find(ids[t * 3 + 2])] = find(ids[t * 3]);
            }

            std::unordered_map<uint32_t, size_t> islandOf;
            std::vector<Surface> islands;
            for (size_t t = 0; t < surface.size(); ++t)
            {
                const auto [it, added] = islandOf.try_emplace(find(ids[t * 3]), islands.size());
                if (added)
                    islands.emplace_back();
                islands[it->second].push_back(surface[t]);
            }
            return islands;
        }

        // Too many loose parts to compare two by two : neighbours are put together first.
        std::vector<Surface> Cluster(std::vector<Surface> islands, size_t count)
        {
            if (islands.size() <= count)
                return islands;

            std::vector<glm::vec3> centers(islands.size());
            for (size_t i = 0; i < islands.size(); ++i)
            {
                Box box;
                for (const Triangle& t : islands[i])
                    for (const glm::vec3& v : t.v)
                        box.Add(v);
                centers[i] = (box.low + box.high) * 0.5f;
            }

            std::vector<std::vector<size_t>> clusters(1);
            clusters[0].resize(islands.size());
            std::iota(clusters[0].begin(), clusters[0].end(), size_t(0));
            while (clusters.size() < count)
            {
                size_t widest = 0;
                int axis = 0;
                float spread = -1.0f;
                for (size_t c = 0; c < clusters.size(); ++c)
                {
                    if (clusters[c].size() < 2) continue;
                    Box box;
                    for (size_t i : clusters[c])
                        box.Add(centers[i]);
                    for (int a = 0; a < 3; ++a)
                        if (box.Size()[a] > spread) { spread = box.Size()[a]; widest = c; axis = a; }
                }
                if (spread < 0.0f)
                    break;
                std::vector<size_t>& members = clusters[widest];
                const auto middle = members.begin() + std::ptrdiff_t(members.size() / 2);
                std::nth_element(members.begin(), middle, members.end(), [&](size_t a, size_t b) { return centers[a][axis] < centers[b][axis]; });
                std::vector<size_t> upper(middle, members.end());
                members.erase(middle, members.end());
                clusters.push_back(std::move(upper));
            }

            std::vector<Surface> merged(clusters.size());
            for (size_t c = 0; c < clusters.size(); ++c)
                for (size_t i : clusters[c])
                    merged[c].insert(merged[c].end(), islands[i].begin(), islands[i].end());
            return merged;
        }

        // Distance from any point to the material of the mesh.
        class DistanceField
        {
            public:
                DistanceField(const Surface& surface, const Box& box, float cell) : m_Cell(cell)
                {
                    m_Origin = box.low - glm::vec3(cell * 2.0f);
                    m_Size = glm::ivec3(glm::ceil(box.Size() / cell)) + glm::ivec3(5);
                    const size_t count = size_t(m_Size.x) * size_t(m_Size.y) * size_t(m_Size.z);

                    std::vector<uint8_t> filled(count, 0);
                    for (const Triangle& t : surface)
                        Rasterize(t, filled);

                    std::vector<uint8_t> outside(count, 0);
                    std::vector<glm::ivec3> open{ glm::ivec3(0) };
                    outside[0] = 1;
                    while (!open.empty())
                    {
                        const glm::ivec3 at = open.back();
                        open.pop_back();
                        for (int side = 0; side < 6; ++side)
                        {
                            glm::ivec3 next = at;
                            next[side / 2] += (side & 1) ? 1 : -1;
                            if (next.x < 0 || next.y < 0 || next.z < 0 || next.x >= m_Size.x || next.y >= m_Size.y || next.z >= m_Size.z)
                                continue;
                            const size_t i = Index(next);
                            if (outside[i] || filled[i])
                                continue;
                            outside[i] = 1;
                            open.push_back(next);
                        }
                    }

                    std::vector<double> squared(count);
                    for (size_t i = 0; i < count; ++i)
                        squared[i] = outside[i] ? 1.0e12 : 0.0;
                    Transform(squared, 0);
                    Transform(squared, 1);
                    Transform(squared, 2);

                    m_Distance.resize(count);
                    for (size_t i = 0; i < count; ++i)
                        m_Distance[i] = float(std::sqrt(squared[i])) * cell;
                }

                float At(const glm::vec3& p) const
                {
                    const glm::vec3 local = glm::clamp((p - m_Origin) / m_Cell - glm::vec3(0.5f), glm::vec3(0.0f), glm::vec3(m_Size - glm::ivec3(2)));
                    const glm::ivec3 base(local);
                    const glm::vec3 f = local - glm::vec3(base);
                    float value = 0.0f;
                    for (int corner = 0; corner < 8; ++corner)
                    {
                        const glm::ivec3 offset(corner & 1, (corner >> 1) & 1, (corner >> 2) & 1);
                        const float weight = (offset.x ? f.x : 1.0f - f.x) * (offset.y ? f.y : 1.0f - f.y) * (offset.z ? f.z : 1.0f - f.z);
                        value += weight * m_Distance[Index(base + offset)];
                    }
                    return value;
                }

            private:
                size_t Index(const glm::ivec3& c) const
                {
                    return size_t(c.x) + size_t(m_Size.x) * (size_t(c.y) + size_t(m_Size.y) * size_t(c.z));
                }

                void Rasterize(const Triangle& triangle, std::vector<uint8_t>& filled) const
                {
                    std::vector<Triangle> pending{ triangle };
                    while (!pending.empty())
                    {
                        const Triangle t = pending.back();
                        pending.pop_back();
                        int longest = 0;
                        float length = 0.0f;
                        for (int e = 0; e < 3; ++e)
                        {
                            const float l = glm::distance(t.v[e], t.v[(e + 1) % 3]);
                            if (l > length) { length = l; longest = e; }
                        }
                        if (length > m_Cell)
                        {
                            const glm::vec3 a = t.v[longest], b = t.v[(longest + 1) % 3], c = t.v[(longest + 2) % 3];
                            const glm::vec3 middle = (a + b) * 0.5f;
                            pending.push_back({ { a, middle, c } });
                            pending.push_back({ { middle, b, c } });
                            continue;
                        }
                        Box box;
                        for (const glm::vec3& v : t.v)
                            box.Add(v);
                        const glm::ivec3 first(glm::floor((box.low - m_Origin) / m_Cell));
                        const glm::ivec3 last(glm::floor((box.high - m_Origin) / m_Cell));
                        for (int z = first.z; z <= last.z; ++z)
                            for (int y = first.y; y <= last.y; ++y)
                                for (int x = first.x; x <= last.x; ++x)
                                    filled[Index({ x, y, z })] = 1;
                    }
                }

                // Exact squared euclidean distance transform, one axis at a time (Felzenszwalb and Huttenlocher).
                void Transform(std::vector<double>& grid, int axis) const
                {
                    const int n = m_Size[axis], u = (axis + 1) % 3, w = (axis + 2) % 3;
                    std::vector<double> values(n), bounds(size_t(n) + 1);
                    std::vector<int> sites(n);
                    for (int j = 0; j < m_Size[w]; ++j)
                        for (int i = 0; i < m_Size[u]; ++i)
                        {
                            glm::ivec3 cell(0);
                            cell[u] = i;
                            cell[w] = j;
                            for (int q = 0; q < n; ++q)
                            {
                                cell[axis] = q;
                                values[q] = grid[Index(cell)];
                            }
                            int k = 0;
                            sites[0] = 0;
                            bounds[0] = -std::numeric_limits<double>::infinity();
                            bounds[1] = std::numeric_limits<double>::infinity();
                            for (int q = 1; q < n; ++q)
                            {
                                auto meet = [&](int site) { return ((values[q] + double(q) * q) - (values[site] + double(site) * site)) / (2.0 * (q - site)); };
                                double s = meet(sites[k]);
                                while (s <= bounds[k])
                                    s = meet(sites[--k]);
                                sites[++k] = q;
                                bounds[k] = s;
                                bounds[size_t(k) + 1] = std::numeric_limits<double>::infinity();
                            }
                            k = 0;
                            for (int q = 0; q < n; ++q)
                            {
                                while (bounds[size_t(k) + 1] < q)
                                    ++k;
                                cell[axis] = q;
                                grid[Index(cell)] = double(q - sites[k]) * (q - sites[k]) + values[sites[k]];
                            }
                        }
                }

                float m_Cell;
                glm::vec3 m_Origin;
                glm::ivec3 m_Size;
                std::vector<float> m_Distance;
        };

        const Points& Directions()
        {
            static const Points directions = [] {
                Points out;
                const float golden = 3.14159265f * (3.0f - std::sqrt(5.0f));
                for (int i = 0; i < kDirections; ++i)
                {
                    const float y = 1.0f - 2.0f * (float(i) + 0.5f) / float(kDirections);
                    const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
                    out.emplace_back(std::cos(golden * float(i)) * r, y, std::sin(golden * float(i)) * r);
                }
                return out;
            }();
            return directions;
        }

        // Keeps the points that are the furthest in some direction. Reducing a union of reduced sets gives the same result as reducing the union.
        Points Reduce(Points points)
        {
            if (points.size() <= size_t(kDirections))
                return points;
            std::vector<uint8_t> keep(points.size(), 0);
            for (const glm::vec3& d : Directions())
            {
                size_t best = 0;
                float furthest = std::numeric_limits<float>::lowest();
                for (size_t i = 0; i < points.size(); ++i)
                {
                    const float s = glm::dot(points[i], d);
                    if (s > furthest) { furthest = s; best = i; }
                }
                keep[best] = 1;
            }
            Points out;
            for (size_t i = 0; i < points.size(); ++i)
                if (keep[i])
                    out.push_back(points[i]);
            return out;
        }

        // Calls face(corners) for every face of the hull of the points. A flat set of points has two faces.
        template<class Fn>
        bool ForEachHullFace(const Points& points, float tolerance, Fn&& face)
        {
            if (points.size() < 3)
                return false;
            glm::vec3 center(0.0f);
            for (const glm::vec3& p : points)
                center += p;
            center /= float(points.size());

            JPH::ConvexHullBuilder::Positions local;
            local.reserve(points.size());
            for (const glm::vec3& p : points)
                local.push_back(JPH::Vec3(p.x - center.x, p.y - center.y, p.z - center.z));

            JPH::ConvexHullBuilder builder(local);
            const char* error = nullptr;
            const auto result = builder.Initialize(std::numeric_limits<int>::max(), tolerance, error);
            if (result != JPH::ConvexHullBuilder::EResult::Success && result != JPH::ConvexHullBuilder::EResult::MaxVerticesReached)
                return false;

            Points corners;
            for (const JPH::ConvexHullBuilder::Face* f : builder.GetFaces())
            {
                corners.clear();
                const JPH::ConvexHullBuilder::Edge* edge = f->mFirstEdge;
                do
                {
                    corners.push_back(points[size_t(edge->mStartIdx)]);
                    edge = edge->mNextEdge;
                } while (edge != f->mFirstEdge);
                face(corners, center);
            }
            return true;
        }

        struct Hull
        {
            float stray = 0.0f;
            float volume = 0.0f;
        };

        struct Context
        {
            const DistanceField& field;
            float cell;
            float weld;
            float threshold;
            float extent;
        };

        Hull Measure(const Points& points, const Context& context)
        {
            Hull hull;
            const float step = std::max(context.cell * 2.0f, context.threshold);
            ForEachHullFace(points, context.cell * 0.05f, [&](const Points& corners, const glm::vec3& center) {
                const glm::vec3 a = corners[0];
                for (size_t i = 1; i + 1 < corners.size(); ++i)
                {
                    const glm::vec3 b = corners[i], c = corners[i + 1];
                    hull.volume += glm::dot(a - center, glm::cross(b - center, c - center)) / 6.0f;
                    const float longest = std::max({ glm::distance(a, b), glm::distance(b, c), glm::distance(c, a) });
                    const int n = std::clamp(int(std::ceil(longest / step)), 2, 24);
                    for (int u = 0; u <= n; ++u)
                        for (int v = 0; u + v <= n; ++v)
                            hull.stray = std::max(hull.stray, context.field.At(a + (b - a) * (float(u) / float(n)) + (c - a) * (float(v) / float(n))));
                }
            });
            hull.volume = std::max(0.0f, hull.volume);
            return hull;
        }

        struct Part
        {
            Surface surface;
            Points points;
            Box box;
            Hull hull;
            bool splittable = true;
        };

        Part MakePart(Surface surface, const Context& context)
        {
            Part part;
            Welder welder(context.weld);
            for (const Triangle& t : surface)
                for (const glm::vec3& v : t.v)
                    welder.Id(v);
            part.points = Reduce(std::move(welder.Unique()));
            for (const glm::vec3& p : part.points)
                part.box.Add(p);
            part.hull = Measure(part.points, context);
            part.surface = std::move(surface);
            return part;
        }

        // The point where an edge crosses the plane, the same whichever way the edge is walked.
        glm::vec3 Crossing(const glm::vec3& a, float da, const glm::vec3& b, float db, int axis, float at)
        {
            glm::vec3 p = da < db ? glm::mix(a, b, da / (da - db)) : glm::mix(b, a, db / (db - da));
            p[axis] = at;
            return p;
        }

        void Cut(const Surface& surface, int axis, float at, float epsilon, Surface& below, Surface& above)
        {
            for (const Triangle& t : surface)
            {
                float d[3];
                for (int i = 0; i < 3; ++i)
                {
                    d[i] = t.v[i][axis] - at;
                    if (std::abs(d[i]) <= epsilon) d[i] = 0.0f;
                }
                const bool under = d[0] < 0.0f || d[1] < 0.0f || d[2] < 0.0f;
                const bool over = d[0] > 0.0f || d[1] > 0.0f || d[2] > 0.0f;
                if (!under && !over)
                {
                    // A face in the plane belongs to the side its material is on.
                    (glm::cross(t.v[1] - t.v[0], t.v[2] - t.v[0])[axis] > 0.0f ? below : above).push_back(t);
                    continue;
                }
                if (!over) { below.push_back(t); continue; }
                if (!under) { above.push_back(t); continue; }

                glm::vec3 low[4], high[4];
                int lows = 0, highs = 0;
                for (int i = 0; i < 3; ++i)
                {
                    const int j = (i + 1) % 3;
                    if (d[i] <= 0.0f) low[lows++] = t.v[i];
                    if (d[i] >= 0.0f) high[highs++] = t.v[i];
                    if (d[i] * d[j] < 0.0f)
                        low[lows++] = high[highs++] = Crossing(t.v[i], d[i], t.v[j], d[j], axis, at);
                }
                for (int i = 1; i + 1 < lows; ++i)
                    below.push_back({ { low[0], low[i], low[i + 1] } });
                for (int i = 1; i + 1 < highs; ++i)
                    above.push_back({ { high[0], high[i], high[i + 1] } });
            }
        }

        // How loose the two halves of a cut are, the lower the better.
        float ScoreCut(const Part& part, const Context& context, int axis, float at, size_t stride)
        {
            Points below, above;
            for (const glm::vec3& p : part.points)
            {
                if (p[axis] <= at) below.push_back(p);
                if (p[axis] >= at) above.push_back(p);
            }
            for (size_t t = 0; t < part.surface.size(); t += stride)
            {
                const Triangle& triangle = part.surface[t];
                for (int i = 0; i < 3; ++i)
                {
                    const glm::vec3& a = triangle.v[i];
                    const glm::vec3& b = triangle.v[(i + 1) % 3];
                    const float da = a[axis] - at, db = b[axis] - at;
                    if (da < 0.0f) below.push_back(a);
                    if (da > 0.0f) above.push_back(a);
                    if (da * db < 0.0f)
                    {
                        const glm::vec3 p = Crossing(a, da, b, db, axis, at);
                        below.push_back(p);
                        above.push_back(p);
                    }
                }
            }
            if (below.size() < 3 || above.size() < 3)
                return std::numeric_limits<float>::max();
            const Hull first = Measure(Reduce(std::move(below)), context);
            const Hull second = Measure(Reduce(std::move(above)), context);
            return (first.volume + second.volume) / std::max(part.hull.volume, context.extent * context.extent * context.extent * 1e-6f)
                 + (first.stray + second.stray) / std::max(part.hull.stray, context.cell);
        }

        // The plane that leaves the two tightest halves, among planes through vertices and evenly spaced ones.
        bool BestCut(const Part& part, const Context& context, int& bestAxis, float& bestAt)
        {
            const size_t stride = (part.surface.size() + kMaxTrianglesPerEvaluation - 1) / kMaxTrianglesPerEvaluation;
            std::vector<std::pair<int, float>> candidates;
            for (int axis = 0; axis < 3; ++axis)
            {
                const float low = part.box.low[axis], size = part.box.Size()[axis];
                if (size < context.cell * 2.0f)
                    continue;
                const float margin = std::max(context.cell * 0.5f, size * 0.02f);

                std::vector<float> corners;
                for (size_t t = 0; t < part.surface.size(); t += stride)
                    for (const glm::vec3& v : part.surface[t].v)
                        if (v[axis] > low + margin && v[axis] < low + size - margin)
                            corners.push_back(v[axis]);
                std::sort(corners.begin(), corners.end());
                corners.erase(std::unique(corners.begin(), corners.end(), [&](float a, float b) { return b - a < context.weld * 4.0f; }), corners.end());

                const size_t picks = std::min<size_t>(corners.size(), 16);
                for (size_t i = 0; i < picks; ++i)
                    candidates.emplace_back(axis, corners[(i * corners.size() + corners.size() / 2) / picks]);
                for (int i = 1; i < 8; ++i)
                    candidates.emplace_back(axis, low + size * float(i) / 8.0f);
            }

            std::vector<float> scores(candidates.size(), std::numeric_limits<float>::max());
            std::atomic<size_t> next{ 0 };
            auto work = [&]() {
                for (size_t i = next++; i < candidates.size(); i = next++)
                    scores[i] = ScoreCut(part, context, candidates[i].first, candidates[i].second, stride);
            };
            std::vector<std::future<void>> helpers;
            for (unsigned t = 1; t < std::min(std::thread::hardware_concurrency(), 8u); ++t)
                helpers.push_back(std::async(std::launch::async, work));
            work();
            for (std::future<void>& helper : helpers)
                helper.get();

            const auto best = std::min_element(scores.begin(), scores.end());
            if (best == scores.end() || *best >= std::numeric_limits<float>::max())
                return false;
            bestAxis = candidates[size_t(best - scores.begin())].first;
            bestAt = candidates[size_t(best - scores.begin())].second;
            return true;
        }

        void SplitConcaveParts(std::vector<Part>& parts, const Context& context, size_t budget)
        {
            while (parts.size() < budget)
            {
                size_t worst = parts.size();
                float stray = context.threshold;
                for (size_t i = 0; i < parts.size(); ++i)
                    if (parts[i].splittable && parts[i].hull.stray > stray) { stray = parts[i].hull.stray; worst = i; }
                if (worst == parts.size())
                    return;

                int axis = 0;
                float at = 0.0f;
                Surface below, above;
                if (BestCut(parts[worst], context, axis, at))
                    Cut(parts[worst].surface, axis, at, context.weld, below, above);
                if (below.empty() || above.empty())
                {
                    parts[worst].splittable = false;
                    continue;
                }

                std::vector<Surface> pieces;
                for (Surface* side : { &below, &above })
                {
                    std::vector<Surface> islands = Islands(*side, context.weld);
                    if (islands.size() > kMaxIslandsPerCut)
                        pieces.push_back(std::move(*side));
                    else
                        for (Surface& island : islands)
                            pieces.push_back(std::move(island));
                }
                parts[worst] = MakePart(std::move(pieces[0]), context);
                for (size_t i = 1; i < pieces.size(); ++i)
                    parts.push_back(MakePart(std::move(pieces[i]), context));
            }
        }

        struct Piece
        {
            Points points;
            Box box;
            Hull hull;
        };

        struct Pair
        {
            Hull hull;
            bool known = false;
        };

        Points Union(const Points& a, const Points& b)
        {
            Points out = a;
            out.insert(out.end(), b.begin(), b.end());
            return Reduce(std::move(out));
        }

        void MergePieces(std::vector<Piece>& pieces, const Context& context, size_t maxPieces)
        {
            const size_t n = pieces.size();
            std::vector<Pair> pairs(n * n);
            std::vector<uint8_t> alive(n, 1);
            size_t count = n;
            const float cube = context.extent * context.extent * context.extent;

            auto evaluate = [&](size_t i, size_t j) -> const Hull& {
                Pair& pair = pairs[i * n + j];
                if (!pair.known)
                    pair = { Measure(Union(pieces[i].points, pieces[j].points), context), true };
                return pair.hull;
            };
            auto added = [&](size_t i, size_t j, const Hull& hull) { return hull.volume - pieces[i].hull.volume - pieces[j].hull.volume; };

            while (count > 1)
            {
                size_t first = n, second = n;
                float best = std::numeric_limits<float>::max();
                for (size_t i = 0; i < n; ++i)
                    for (size_t j = i + 1; j < n; ++j)
                    {
                        // A hull that bridges a gap strays at least half of it, such a pair is not worth measuring.
                        if (!alive[i] || !alive[j] || Gap(pieces[i].box, pieces[j].box) > context.threshold * 2.0f + context.cell)
                            continue;
                        const Hull& hull = evaluate(i, j);
                        if (hull.stray <= context.threshold && added(i, j, hull) < best) { best = added(i, j, hull); first = i; second = j; }
                    }

                if (first == n)
                {
                    if (count <= maxPieces)
                        return;
                    for (size_t i = 0; i < n; ++i)
                        for (size_t j = i + 1; j < n; ++j)
                        {
                            if (!alive[i] || !alive[j])
                                continue;
                            const Hull& hull = evaluate(i, j);
                            const float cost = hull.stray / context.extent + std::max(0.0f, added(i, j, hull)) / cube;
                            if (cost < best) { best = cost; first = i; second = j; }
                        }
                }

                Piece& into = pieces[first];
                into.hull = evaluate(first, second);
                into.points = Union(into.points, pieces[second].points);
                into.box.Add(pieces[second].box);
                alive[second] = 0;
                pieces[second].points.clear();
                for (size_t k = 0; k < n; ++k)
                    pairs[std::min(first, k) * n + std::max(first, k)].known = false;
                --count;
            }
        }

        // A physics hull needs some volume : a flat group of triangles is given a little thickness.
        void Thicken(Points& points, float thickness, float tolerance)
        {
            float width = std::numeric_limits<float>::max();
            glm::vec3 normal(0.0f);
            ForEachHullFace(points, tolerance, [&](const Points& corners, const glm::vec3&) {
                glm::vec3 n(0.0f);
                for (size_t i = 1; i + 1 < corners.size(); ++i)
                    n += glm::cross(corners[i] - corners[0], corners[i + 1] - corners[0]);
                const float length = glm::length(n);
                if (length < 1e-12f)
                    return;
                n /= length;
                float low = 0.0f, high = 0.0f;
                for (const glm::vec3& p : points)
                {
                    const float s = glm::dot(p - corners[0], n);
                    low = std::min(low, s);
                    high = std::max(high, s);
                }
                if (high - low < width) { width = high - low; normal = n; }
            });
            if (width >= thickness)
                return;
            const glm::vec3 offset = normal * ((thickness - width) * 0.5f);
            const size_t count = points.size();
            for (size_t i = 0; i < count; ++i)
            {
                points.push_back(points[i] + offset);
                points[i] -= offset;
            }
        }
    }

    std::vector<std::vector<glm::vec3>> DecomposeIntoConvexPieces(const std::vector<glm::vec3>& positions, const std::vector<uint32_t>& indices,
                                                                  const ConvexDecompositionSettings& settings)
    {
        Surface surface;
        surface.reserve(indices.size() / 3);
        Box box;
        for (size_t i = 0; i + 3 <= indices.size(); i += 3)
        {
            const uint32_t a = indices[i], b = indices[i + 1], c = indices[i + 2];
            if (a >= positions.size() || b >= positions.size() || c >= positions.size())
                continue;
            surface.push_back({ { positions[a], positions[b], positions[c] } });
            for (const glm::vec3& v : surface.back().v)
                box.Add(v);
        }
        const float extent = surface.empty() ? 0.0f : box.Extent();
        if (!(extent > 0.0f) || !std::isfinite(extent))
            return {};

        const float area = extent * extent * 1e-12f;
        surface.erase(std::remove_if(surface.begin(), surface.end(),
                                     [area](const Triangle& t) { return glm::length(glm::cross(t.v[1] - t.v[0], t.v[2] - t.v[0])) <= area; }),
                      surface.end());
        if (surface.empty())
            return {};

        const float concavity = std::clamp(settings.concavity, 0.01f, 1.0f);
        const float cell = extent / std::clamp(6.0f / concavity, 96.0f, 160.0f);
        const size_t maxPieces = size_t(std::max(1, settings.maxPieces));
        const DistanceField field(surface, box, cell);
        const Context context{ field, cell, extent * 1e-5f, concavity * extent * 0.5f, extent };

        std::vector<Part> parts;
        for (Surface& group : Cluster(Islands(surface, context.weld), kMaxStartingGroups))
            parts.push_back(MakePart(std::move(group), context));
        if (maxPieces > 1)
            SplitConcaveParts(parts, context, std::min(parts.size() + maxPieces * 4, kMaxGroups));

        std::vector<Piece> pieces;
        pieces.reserve(parts.size());
        for (Part& part : parts)
            pieces.push_back({ std::move(part.points), part.box, part.hull });
        MergePieces(pieces, context, maxPieces);

        std::vector<std::vector<glm::vec3>> result;
        for (Piece& piece : pieces)
        {
            if (piece.points.empty())
                continue;
            Thicken(piece.points, extent * 0.005f, cell * 0.05f);
            result.push_back(std::move(piece.points));
        }
        return result;
    }
}
