#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

#include "engine/renderer/features/tiled_surface/tile_topology.hpp"

// Which tiles of a surface to draw for one view : the quadtree, refined where the eye is close and the tile's own error would show.
//
// A tile is refined (replaced by its four children) while its geometric error, projected on the screen, is above `maxScreenError` pixels. The error of a tile is
// its sample spacing (it cannot show anything finer), so a tile always looks as detailed as a pixel, wherever it is : a mountain at the horizon is a few big
// tiles, the ground under the camera is the finest level. Tiles outside the frustum or behind the planet's horizon are never visited, so the cost follows what is
// on screen, not the size of the world.
//
// Pure CPU code on doubles, no GPU object : a view is selected on any thread, and the same input always gives the same tiles in the same order.
namespace Shard::Engine::Rendering::TiledSurface {

    using Core::DMat4;

    // How the projection maps depth, to read the frustum out of a view-projection matrix
    enum class ClipDepth : uint8_t {
        MinusOneToOne,       // OpenGL : z / w in [-1, 1], near at -1
        ZeroToOne,           // Direct3D, Vulkan : z / w in [0, 1], near at 0
        ReversedZeroToOne,   // z / w in [0, 1] with near at 1 (and far, if there is one, at 0). An infinite far plane has no far plane to test.
    };

    // Six planes of a frustum in world space as (nx, ny, nz, d) with the normal pointing in : a point is inside when dot(n, p) + d >= 0. A plane the projection does not
    // have (the far one of an infinite projection) is left as (0, 0, 0, 1), which every point passes.
    using FrustumPlanes = std::array<Core::DVec4, 6>;

    // From a view-projection matrix (the matrix that takes a world position, relative to the same origin as the tiles, to clip space).
    FrustumPlanes ExtractFrustum(const DMat4& viewProjection, ClipDepth depth);

    struct SurfaceView {
        DVec3 eye{ 0.0 };
        FrustumPlanes frustum{};
        // Pixels one radian of field of view spans on screen : viewportHeight / (2 tan(fovY / 2)). A tile of error e at distance d covers e * projectionScale / d pixels.
        // Orthographic : pixels per metre, and a tile of error e covers e * projectionScale pixels wherever it is.
        double projectionScale = 1000.0;
        bool orthographic = false;
    };

    struct SelectionParams {
        // Refine while a tile's error is above this many pixels
        double maxScreenError = 2.0;
        // The tile's grid : a tile has gridQuads x gridQuads quads, so its sample spacing (the error) is its size over this
        uint32_t gridQuads = 64;
        uint8_t maxLevel = 18;
        // A tile is never taken to be nearer than this (metres) when its error is projected : the ground under the camera is as fine as a tile of this distance
        // would be, not infinitely fine. Without it a camera in the terrain's height range would refine the tile it stands in down to the last level.
        double minDistance = 1.0;
        // The tiles of the result never exceed this many : the worst error is traded for the count when the budget is short
        uint32_t maxTiles = 4096;
        // The range of the heights of the data above the reference surface, to bound the tiles (a tile is as tall as the terrain in it can be)
        double minHeight = -500.0;
        double maxHeight = 9000.0;
        // The heights the data of one tile really spans, when the owner knows (from the statistics of its coarser pages, or of the tile itself) : returns false to
        // use the range above. A tight range is what keeps the tiles near the camera from being refined for a mountain that is ten kilometres away.
        std::function<bool(const TileId&, double& minHeight, double& maxHeight)> heightRange;
        // Hide the tiles the planet hides from the eye (curved topologies only, see ITileTopology::HorizonRadius)
        bool horizonCulling = true;
        // Tiles further than this from the eye are left out (0 : no limit). What a shadow map needs stops at the shadow distance.
        double maxDistance = 0.0;
    };

    struct SelectedTile {
        TileId id;
        BoundingSphere bounds;
        double distance = 0.0;      // from the eye to the nearest point of the bounds, never less than 0
        double screenError = 0.0;   // pixels, what the tile's error is on screen
    };

    struct SelectionStats {
        uint32_t visited = 0;       // tiles looked at (bounds tested)
        uint32_t culledFrustum = 0;
        uint32_t culledHorizon = 0;
        bool budgetReached = false; // refinement stopped for lack of tiles, not because the error was small enough
    };

    // The tiles to draw, nearest first (so that depth testing rejects the most). `out` is cleared first.
    void SelectTiles(const ITileTopology& topology, const SurfaceView& view, const SelectionParams& params, std::vector<SelectedTile>& out,
                     SelectionStats* stats = nullptr);

    // The distance under which a tile of `level` is refined : where its error covers params.maxScreenError pixels (perspective views)
    double RefinementRange(const ITileTopology& topology, uint32_t level, double projectionScale, const SelectionParams& params);

    // A frustum every point is inside of : selection of what is around the eye, whatever the camera looks at
    inline FrustumPlanes EverywhereFrustum()
    {
        FrustumPlanes planes;
        planes.fill(Core::DVec4(0.0, 0.0, 0.0, 1.0));
        return planes;
    }

    // Is the sphere inside the frustum ? Conservative : true when it might be visible.
    bool SphereInFrustum(const FrustumPlanes& frustum, const BoundingSphere& sphere);

    // Is the sphere hidden from `eye` by the sphere (`centre`, `radius`) ? Conservative : true only when it surely is. The sphere is brought towards the eye by its
    // own radius first, so that a tile is culled only when all of it is behind.
    bool SphereBehindHorizon(const DVec3& eye, const DVec3& centre, double radius, const BoundingSphere& sphere);
}
