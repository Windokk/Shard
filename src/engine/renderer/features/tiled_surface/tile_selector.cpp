#include "engine/renderer/features/tiled_surface/tile_selector.hpp"

#include <algorithm>
#include <cmath>
#include <queue>

namespace Shard::Engine::Rendering::TiledSurface {

    namespace {
        Core::DVec4 Normalised(Core::DVec4 plane)
        {
            const double length = glm::length(Core::DVec3(plane));
            // No normal : a plane the projection does not have (an infinite far plane is 0 x + 0 y + 0 z + w)
            if (length < 1e-12)
                return Core::DVec4(0.0, 0.0, 0.0, 1.0);
            return plane / length;
        }

        // The largest error first : the budget goes where the picture is the worst
        struct WorseFirst {
            bool operator()(const SelectedTile& a, const SelectedTile& b) const
            {
                if (a.screenError != b.screenError)
                    return a.screenError < b.screenError;
                return a.id.Key() > b.id.Key();   // equal error : the smaller key is served first, so the result does not depend on the heap's internals
            }
        };
    }

    FrustumPlanes ExtractFrustum(const DMat4& m, ClipDepth depth)
    {
        // Gribb and Hartmann : a point is inside when each row combination of the matrix, applied to it, is not negative. Rows of the matrix are m[0][i], m[1][i]... (glm is column major).
        auto row = [&](int i) { return Core::DVec4(m[0][i], m[1][i], m[2][i], m[3][i]); };
        const Core::DVec4 r0 = row(0), r1 = row(1), r2 = row(2), r3 = row(3);

        FrustumPlanes planes;
        planes[0] = Normalised(r3 + r0);   // left
        planes[1] = Normalised(r3 - r0);   // right
        planes[2] = Normalised(r3 + r1);   // bottom
        planes[3] = Normalised(r3 - r1);   // top
        switch (depth) {
            case ClipDepth::MinusOneToOne:
                planes[4] = Normalised(r3 + r2);   // near : z >= -w
                planes[5] = Normalised(r3 - r2);   // far  : z <= w
                break;
            case ClipDepth::ZeroToOne:
                planes[4] = Normalised(r2);        // near : z >= 0
                planes[5] = Normalised(r3 - r2);   // far  : z <= w
                break;
            case ClipDepth::ReversedZeroToOne:
                planes[4] = Normalised(r3 - r2);   // near : z <= w
                planes[5] = Normalised(r2);        // far  : z >= 0, which an infinite far projection has as (0, 0, 0, w) : no plane
                break;
        }
        return planes;
    }

    double RefinementRange(const ITileTopology& topology, uint32_t level, double projectionScale, const SelectionParams& params)
    {
        const double error = topology.FaceSize() / double(1u << std::min(level, kMaxLevel)) / double(std::max(params.gridQuads, 1u));
        return error * projectionScale / std::max(params.maxScreenError, 1e-3);
    }

    bool SphereInFrustum(const FrustumPlanes& frustum, const BoundingSphere& sphere)
    {
        for (const Core::DVec4& plane : frustum)
            if (glm::dot(Core::DVec3(plane), sphere.centre) + plane.w < -sphere.radius)
                return false;
        return true;
    }

    bool SphereBehindHorizon(const DVec3& eye, const DVec3& centre, double radius, const BoundingSphere& sphere)
    {
        if (radius <= 0.0)
            return false;

        // The nearest point of the tile to the eye, taken on its sphere : if even that is hidden, all of the tile is
        const DVec3 toEye = eye - sphere.centre;
        const double distance = glm::length(toEye);
        const DVec3 nearest = distance > sphere.radius ? sphere.centre + toEye * (sphere.radius / distance) : eye;

        // Does the segment eye -> nearest cross the sphere of the body ? Shortest approach of the centre to the segment, by the usual quadratic
        const DVec3 d = nearest - eye;
        const double length2 = glm::dot(d, d);
        if (length2 < 1e-12)
            return false;
        const DVec3 f = eye - centre;
        const double b = glm::dot(f, d), c = glm::dot(f, f) - radius * radius;
        if (c < 0.0)
            return false;   // the eye is inside the sphere : nothing of it is in the way
        const double discriminant = b * b - length2 * c;
        if (discriminant <= 0.0)
            return false;   // the line misses the sphere
        const double t = (-b - std::sqrt(discriminant)) / length2;
        return t > 0.0 && t < 1.0;   // the first crossing is on the segment, between the eye and the tile
    }

    void SelectTiles(const ITileTopology& topology, const SurfaceView& view, const SelectionParams& params, std::vector<SelectedTile>& out, SelectionStats* stats)
    {
        out.clear();
        SelectionStats local;
        SelectionStats& counters = stats ? *stats : local;
        counters = SelectionStats{};

        const double faceSize = topology.FaceSize();
        const double gridQuads = double(std::max(params.gridQuads, 1u));
        const uint8_t maxLevel = uint8_t(std::min<uint32_t>(params.maxLevel, kMaxLevel));
        const double horizonRadius = params.horizonCulling ? topology.HorizonRadius() : 0.0;
        const DVec3 horizonCentre = topology.HorizonCentre();

        // Looks at a tile : fills `tile` and says whether it is on screen
        auto assess = [&](const TileId& id, SelectedTile& tile) {
            ++counters.visited;
            tile.id = id;
            double minHeight = params.minHeight, maxHeight = params.maxHeight;
            if (params.heightRange)
                params.heightRange(id, minHeight, maxHeight);
            tile.bounds = topology.Bounds(id, minHeight, maxHeight);
            if (!SphereInFrustum(view.frustum, tile.bounds)) {
                ++counters.culledFrustum;
                return false;
            }
            if (SphereBehindHorizon(view.eye, horizonCentre, horizonRadius, tile.bounds)) {
                ++counters.culledHorizon;
                return false;
            }
            // The distance to the box of the tile, 0 when the eye is in it
            const DVec3 nearest = glm::clamp(view.eye, tile.bounds.boxMin, tile.bounds.boxMax);
            tile.distance = glm::length(nearest - view.eye);
            if (params.maxDistance > 0.0 && tile.distance > params.maxDistance)
                return false;

            // The tile's error is its sample spacing, seen from at least `minDistance`
            const double error = faceSize / double(1u << id.level) / gridQuads;
            tile.screenError = error * view.projectionScale / (view.orthographic ? 1.0 : std::max(tile.distance, params.minDistance));
            return true;
        };

        std::priority_queue<SelectedTile, std::vector<SelectedTile>, WorseFirst> pending;
        for (uint32_t face = 0; face < topology.FaceCount(); ++face) {
            SelectedTile tile;
            if (assess(TileId{ uint8_t(face), 0, 0, 0 }, tile))
                pending.push(tile);
        }

        // Refine the worst tile first, until every error is small enough or the budget is spent. A refinement replaces one tile by up to four.
        std::vector<SelectedTile> done;
        while (!pending.empty()) {
            SelectedTile top = pending.top();
            // The worst of what is left is good enough, so all of it is
            if (top.screenError <= params.maxScreenError)
                break;
            // As fine as it gets : it stays, and the next worst gets its turn
            if (top.id.level >= maxLevel) {
                pending.pop();
                done.push_back(top);
                continue;
            }
            if (done.size() + pending.size() + 3 > params.maxTiles) {
                counters.budgetReached = true;
                break;
            }
            pending.pop();

            // Children that are on screen. If none is, the parent was a false positive of its bigger sphere : it is dropped.
            for (uint32_t i = 0; i < 4; ++i) {
                SelectedTile child;
                if (assess(top.id.Child(i), child))
                    pending.push(child);
            }
        }

        while (!pending.empty()) {
            done.push_back(pending.top());
            pending.pop();
        }

        std::sort(done.begin(), done.end(), [](const SelectedTile& a, const SelectedTile& b) {
            return a.distance != b.distance ? a.distance < b.distance : a.id.Key() < b.id.Key();
        });
        out = std::move(done);
    }
}
