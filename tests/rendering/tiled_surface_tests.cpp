#include <gtest/gtest.h>

#include <cmath>
#include <set>

#include "engine/renderer/features/tiled_surface/tile_grid.hpp"
#include "engine/renderer/features/tiled_surface/tiled_surface.hpp"
#include "engine/renderer/features/tiled_surface/tile_instance.hpp"
#include "engine/renderer/features/tiled_surface/tile_page_cache.hpp"
#include "engine/renderer/features/tiled_surface/tile_selector.hpp"

using namespace Shard::Engine::Rendering::TiledSurface;
using Shard::Engine::Core::DMat4;
using Shard::Engine::Core::DVec3;
using Shard::Engine::Core::Ellipsoid;

namespace {
    // A view looking along `direction` from `eye`, 60 degrees, 1920 x 1080, near 0.1, far 1e8 (or none)
    SurfaceView ViewFrom(const DVec3& eye, const DVec3& direction, ClipDepth depth = ClipDepth::MinusOneToOne, bool infiniteFar = false)
    {
        const double fovY = glm::radians(60.0), aspect = 1920.0 / 1080.0, zNear = 0.1, zFar = 1.0e8;
        const DMat4 view = glm::lookAt(eye, eye + direction, std::abs(direction.y) > 0.99 ? DVec3(0, 0, -1) : DVec3(0, 1, 0));
        DMat4 projection;
        switch (depth) {
            case ClipDepth::MinusOneToOne: projection = glm::perspectiveRH_NO(fovY, aspect, zNear, zFar); break;
            case ClipDepth::ZeroToOne:     projection = glm::perspectiveRH_ZO(fovY, aspect, zNear, zFar); break;
            case ClipDepth::ReversedZeroToOne:
                // Reversed : near maps to 1 and far to 0 (or infinitely far, which is the column below)
                projection = glm::perspectiveRH_ZO(fovY, aspect, zFar, zNear);
                if (infiniteFar) {
                    const double f = 1.0 / std::tan(fovY / 2.0);
                    projection = DMat4(0.0);
                    projection[0][0] = f / aspect;
                    projection[1][1] = f;
                    projection[2][3] = -1.0;
                    projection[3][2] = zNear;
                }
                break;
        }
        SurfaceView v;
        v.eye = eye;
        v.frustum = ExtractFrustum(projection * view, depth);
        v.projectionScale = 1080.0 / (2.0 * std::tan(fovY / 2.0));
        return v;
    }
}

TEST(TileId, ParentChildAncestor)
{
    const TileId t{ 2, 5, 21, 13 };
    for (uint32_t i = 0; i < 4; ++i) {
        const TileId c = t.Child(i);
        EXPECT_EQ(c.level, 6);
        EXPECT_EQ(c.Parent(), t);
    }
    EXPECT_EQ(t.Child(0).x, 42u); EXPECT_EQ(t.Child(1).x, 43u); EXPECT_EQ(t.Child(2).y, 27u); EXPECT_EQ(t.Child(3).y, 27u);
    EXPECT_EQ(t.Ancestor(2), (TileId{ 2, 3, 5, 3 }));
    EXPECT_EQ(t.Ancestor(99), (TileId{ 2, 0, 0, 0 }));   // stops at the face
    EXPECT_EQ((TileId{ 1, 0, 0, 0 }).Parent(), (TileId{ 1, 0, 0, 0 }));
    // Distinct tiles have distinct keys
    std::set<uint64_t> keys;
    for (uint32_t f = 0; f < 6; ++f) for (uint32_t l = 0; l < 4; ++l) for (uint32_t x = 0; x < (1u << l); ++x) for (uint32_t y = 0; y < (1u << l); ++y) keys.insert(TileId{ uint8_t(f), uint8_t(l), x, y }.Key());
    EXPECT_EQ(keys.size(), 6u * (1 + 4 + 16 + 64));
}

TEST(TileTopology, PlaneFollowsTheAxes)
{
    const PlaneTopology plane(DVec3(1000, 5, -200), 4096.0);
    EXPECT_EQ(plane.FaceCount(), 1u);
    EXPECT_EQ(plane.Surface(0, 0.0, 0.0), DVec3(1000, 5, -200));
    EXPECT_EQ(plane.Surface(0, 1.0, 0.5), DVec3(1000 + 4096, 5, -200 + 2048));
    EXPECT_EQ(plane.Up(0, 0.3, 0.3), DVec3(0, 1, 0));

    const BoundingSphere b = plane.Bounds(TileId{ 0, 1, 1, 0 }, 0.0, 100.0);   // the +x half
    EXPECT_NEAR(b.centre.x, 1000 + 3072, 1e-6);
    EXPECT_GT(b.radius, 1024.0);   // holds the tile's corners and its height
    EXPECT_LT(b.radius, 1024.0 * 1.5 + 100.0);
}

TEST(TileTopology, EllipsoidFacesCoverTheSurfaceOnItsEllipsoid)
{
    const Ellipsoid wgs = Ellipsoid::Wgs84();
    const EllipsoidTopology planet(wgs);
    ASSERT_EQ(planet.FaceCount(), 6u);

    for (uint32_t face = 0; face < 6; ++face)
        for (const double u : { 0.0, 0.25, 0.5, 1.0 })
            for (const double v : { 0.0, 0.5, 0.9 }) {
                const DVec3 p = planet.Surface(face, u, v);
                // On the ellipsoid : (x / a)^2 + (y / b)^2 + (z / a)^2 = 1
                const double e = (p.x * p.x + p.z * p.z) / (wgs.Equatorial() * wgs.Equatorial()) + p.y * p.y / (wgs.Polar() * wgs.Polar());
                EXPECT_NEAR(e, 1.0, 1e-12) << face << " " << u << " " << v;
                // Its normal is the ellipsoid's
                EXPECT_NEAR(glm::length(planet.Up(face, u, v) - wgs.NormalAtSurface(p)), 0.0, 1e-12);
            }

    // The centre of the polar faces are the poles, the others lie on the equator
    EXPECT_NEAR(planet.Surface(0, 0.5, 0.5).y, wgs.Polar(), 1e-6);
    EXPECT_NEAR(planet.Surface(1, 0.5, 0.5).y, -wgs.Polar(), 1e-6);
    EXPECT_NEAR(planet.Surface(2, 0.5, 0.5).x, wgs.Equatorial(), 1e-6);
    EXPECT_NEAR(planet.Surface(5, 0.5, 0.5).z, -wgs.Equatorial(), 1e-6);

    // Faces share their edges : the point at u = 1 of face 4 (+Z) is the point at u = 0 of face 2 (+X)?  Not by index, but every edge point of a face is on another face's edge
    const DVec3 edge = planet.Surface(4, 1.0, 0.5);
    bool shared = false;
    for (uint32_t other = 0; other < 6 && !shared; ++other)
        for (const double a : { 0.0, 1.0 }) for (double t = 0.0; t <= 1.0 && !shared; t += 0.5)
            shared = glm::length(planet.Surface(other, a, t) - edge) < 1e-6 || glm::length(planet.Surface(other, t, a) - edge) < 1e-6;
    EXPECT_TRUE(shared);

    // Tiles of a level are nearly the same size across a face (the equal angle map) : the biggest is not twice the smallest
    double smallest = 1e30, largest = 0.0;
    for (uint32_t x = 0; x < 8; ++x)
        for (uint32_t y = 0; y < 8; ++y) {
            const BoundingSphere b = planet.Bounds(TileId{ 0, 3, x, y }, 0.0, 0.0);
            smallest = std::min(smallest, b.radius);
            largest = std::max(largest, b.radius);
        }
    EXPECT_LT(largest / smallest, 1.6);
}

TEST(Frustum, EveryDepthConventionAgrees)
{
    const DVec3 eye(0, 0, 0), forward(0, 0, -1);
    const BoundingSphere inFront{ DVec3(0, 0, -100), 1.0 }, behind{ DVec3(0, 0, 100), 1.0 }, aside{ DVec3(5000, 0, -100), 1.0 };
    const BoundingSphere beyondFar{ DVec3(0, 0, -2.0e8), 1.0 };
    for (const ClipDepth depth : { ClipDepth::MinusOneToOne, ClipDepth::ZeroToOne, ClipDepth::ReversedZeroToOne }) {
        const SurfaceView view = ViewFrom(eye, forward, depth);
        EXPECT_TRUE(SphereInFrustum(view.frustum, inFront)) << int(depth);
        EXPECT_FALSE(SphereInFrustum(view.frustum, behind)) << int(depth);
        EXPECT_FALSE(SphereInFrustum(view.frustum, aside)) << int(depth);
        EXPECT_FALSE(SphereInFrustum(view.frustum, beyondFar)) << int(depth);
    }

    // An infinite far plane (reversed z) has no far plane : what is far is still in
    const SurfaceView infinite = ViewFrom(eye, forward, ClipDepth::ReversedZeroToOne, true);
    EXPECT_TRUE(SphereInFrustum(infinite.frustum, beyondFar));
    EXPECT_TRUE(SphereInFrustum(infinite.frustum, BoundingSphere{ DVec3(0, 0, -1.0e12), 1.0 }));
    EXPECT_FALSE(SphereInFrustum(infinite.frustum, behind));
}

TEST(Horizon, ThePlanetHidesTheFarSide)
{
    const double radius = 6356752.0;
    const DVec3 eye(0, 0, radius + 1000.0);   // 1 km above the +Z pole of the sphere
    const BoundingSphere farSide{ DVec3(0, 0, -radius), 100.0 };
    const BoundingSphere below{ DVec3(0, 0, radius), 10.0 };     // under the eye, on the ground
    const BoundingSphere nearGround{ DVec3(2000, 0, radius - 0.3), 10.0 };   // a couple of km away on the same surface
    EXPECT_TRUE(SphereBehindHorizon(eye, DVec3(0.0), radius, farSide));
    EXPECT_FALSE(SphereBehindHorizon(eye, DVec3(0.0), radius, below));
    EXPECT_FALSE(SphereBehindHorizon(eye, DVec3(0.0), radius, nearGround));
    EXPECT_FALSE(SphereBehindHorizon(eye, DVec3(0.0), 0.0, farSide));   // a flat surface has none
    // An eye inside the body sees everything of it
    EXPECT_FALSE(SphereBehindHorizon(DVec3(0.0), DVec3(0.0), radius, farSide));
}

TEST(TileSelection, RefinesNearTheEyeAndStaysCoarseFar)
{
    const PlaneTopology plane(DVec3(0, 0, 0), 16384.0);
    SelectionParams params;
    params.minHeight = 0.0; params.maxHeight = 60.0;   // rolling terrain : the tighter the range, the nearer the box is to the ground
    params.maxScreenError = 4.0;

    // Standing on the ground in the corner, looking along the terrain
    const SurfaceView view = ViewFrom(DVec3(100, 20, 100), glm::normalize(DVec3(1, -0.05, 1)));
    std::vector<SelectedTile> tiles;
    SelectionStats stats;
    SelectTiles(plane, view, params, tiles, &stats);

    ASSERT_FALSE(tiles.empty());
    EXPECT_FALSE(stats.budgetReached);
    uint8_t finest = 0, coarsest = 255;
    for (const SelectedTile& t : tiles) {
        finest = std::max(finest, t.id.level);
        coarsest = std::min(coarsest, t.id.level);
        if (t.id.level < params.maxLevel) EXPECT_LE(t.screenError, params.maxScreenError + 1e-9);   // refined enough, unless it is as fine as tiles go
    }
    EXPECT_GT(finest, coarsest + 3) << "detail near, coarse far";
    // Nearest first
    for (size_t i = 1; i < tiles.size(); ++i) EXPECT_LE(tiles[i - 1].distance, tiles[i].distance);
    // The nearest tiles are the finest
    EXPECT_EQ(tiles.front().id.level, finest);
    // Nothing selected is outside the frustum, and the count follows what is seen, not the 16 km square (a full level 9 would be 262144 tiles)
    for (const SelectedTile& t : tiles) EXPECT_TRUE(SphereInFrustum(view.frustum, t.bounds));
    EXPECT_LT(tiles.size(), 3000u);

    // Deterministic
    std::vector<SelectedTile> again;
    SelectTiles(plane, view, params, again);
    ASSERT_EQ(again.size(), tiles.size());
    for (size_t i = 0; i < tiles.size(); ++i) EXPECT_EQ(again[i].id, tiles[i].id);

    // The tiles do not overlap : no tile is the ancestor of another
    std::set<uint64_t> keys;
    for (const SelectedTile& t : tiles) keys.insert(t.id.Key());
    for (const SelectedTile& t : tiles)
        for (uint32_t up = 1; up <= t.id.level; ++up) EXPECT_EQ(keys.count(t.id.Ancestor(up).Key()), 0u);
}

TEST(TileSelection, BudgetCapsTheCountAndSpendsItWhereTheErrorIsWorst)
{
    const PlaneTopology plane(DVec3(0, 0, 0), 16384.0);
    SelectionParams params;
    params.minHeight = 0.0; params.maxHeight = 500.0;
    params.maxTiles = 64;
    const SurfaceView view = ViewFrom(DVec3(8000, 30, 8000), glm::normalize(DVec3(1, -0.3, 0.2)));
    std::vector<SelectedTile> tiles;
    SelectionStats stats;
    SelectTiles(plane, view, params, tiles, &stats);
    EXPECT_TRUE(stats.budgetReached);
    EXPECT_LE(tiles.size(), 64u);
    EXPECT_FALSE(tiles.empty());

    // A looser budget gives a better picture : the worst error shrinks
    auto worst = [](const std::vector<SelectedTile>& v) { double w = 0; for (const auto& t : v) w = std::max(w, t.screenError); return w; };
    const double tight = worst(tiles);
    params.maxTiles = 512;
    std::vector<SelectedTile> more;
    SelectTiles(plane, view, params, more);
    EXPECT_LT(worst(more), tight);
}

TEST(TileSelection, APlanetFromOrbitIsAFewCoarseTilesWithoutTheFarSide)
{
    const Ellipsoid wgs = Ellipsoid::Wgs84();
    const EllipsoidTopology planet(wgs);
    SelectionParams params;
    params.minHeight = -500.0; params.maxHeight = 9000.0;
    // 3000 km above the equator at longitude 0 (+X), looking at the centre
    const DVec3 eye(wgs.Equatorial() + 3.0e6, 0, 0);
    const SurfaceView view = ViewFrom(eye, DVec3(-1, 0, 0));

    std::vector<SelectedTile> tiles;
    SelectionStats stats;
    SelectTiles(planet, view, params, tiles, &stats);
    ASSERT_FALSE(tiles.empty());
    EXPECT_GT(stats.culledHorizon, 0u);
    for (const SelectedTile& t : tiles)
        EXPECT_GT(glm::dot(planet.Up(t.id.face, (t.id.x + 0.5) / t.id.TilesPerSide(), (t.id.y + 0.5) / t.id.TilesPerSide()), glm::normalize(eye)), -0.25)
            << "a tile of the far side was selected";
    EXPECT_LT(tiles.size(), 1500u);

    // Close to the ground, the same code picks centimetre-level detail below the camera : a tile of a few metres
    const DVec3 ground = wgs.FromGeodetic(glm::radians(45.0), glm::radians(7.0), 0.0);
    const DVec3 up = wgs.NormalAtSurface(ground);
    const SurfaceView low = ViewFrom(ground + up * 2.0, glm::normalize(Ellipsoid::Wgs84().NormalAtSurface(ground) * -0.1 + DVec3(0, 0, 1)));
    params.maxLevel = 20;
    // The data near here spans a few hundred metres, which the owner knows from its coarse pages : the tiles are bounded by that, not by the planet's extremes
    params.heightRange = [](const TileId&, double& lo, double& hi) { lo = -20.0; hi = 200.0; return true; };
    SelectTiles(planet, low, params, tiles, &stats);
    EXPECT_FALSE(stats.budgetReached);
    ASSERT_FALSE(tiles.empty());
    uint8_t finest = 0;
    for (const SelectedTile& t : tiles) finest = std::max(finest, t.id.level);
    EXPECT_GE(finest, 16);
    EXPECT_LT(tiles.size(), 4096u);
}

TEST(PageCache, FallsBackToAnAncestorAndAsksParentsFirst)
{
    TilePageCache cache(8);
    cache.BeginFrame(1);

    const TileId deep{ 0, 3, 5, 2 };
    TileBinding none = cache.Bind(deep, 10.0f);
    EXPECT_EQ(none.layer, -1);

    // The tile and its three ancestors are wanted, the root first
    const auto requests = cache.TakeRequests(10);
    ASSERT_EQ(requests.size(), 4u);
    EXPECT_EQ(requests[0].id.level, 0);
    EXPECT_EQ(requests[1].id.level, 1);
    EXPECT_EQ(requests[2].id.level, 2);
    EXPECT_EQ(requests[3].id, deep);
    EXPECT_TRUE(cache.TakeRequests(10).empty()) << "in flight : not asked twice";

    // The level 2 page arrives : the tile falls back to it, with the part of it that the tile covers
    const int32_t layer = cache.Insert(deep.Ancestor(1));
    ASSERT_GE(layer, 0);
    cache.BeginFrame(2);
    const TileBinding fallback = cache.Bind(deep);
    EXPECT_EQ(fallback.layer, layer);
    EXPECT_EQ(fallback.levelsUp, 1u);   // level 3 -> 2
    EXPECT_FLOAT_EQ(fallback.scale, 0.5f);
    EXPECT_FLOAT_EQ(fallback.offsetX, 0.5f);   // x = 5 is the odd child
    EXPECT_FLOAT_EQ(fallback.offsetY, 0.0f);   // y = 2 is the even one

    // Its own page replaces the fallback, whole
    const int32_t own = cache.Insert(deep);
    cache.BeginFrame(3);
    const TileBinding exact = cache.Bind(deep);
    EXPECT_EQ(exact.layer, own);
    EXPECT_EQ(exact.levelsUp, 0u);
    EXPECT_FLOAT_EQ(exact.scale, 1.0f);
    EXPECT_FLOAT_EQ(exact.offsetX, 0.0f);
    EXPECT_EQ(cache.Stats().fallbacks, 0u);
}

TEST(PageCache, EvictsTheLeastRecentlyUsedAndNeverAPageOfTheFrame)
{
    TilePageCache cache(2);
    cache.BeginFrame(1);
    const TileId a{ 0, 1, 0, 0 }, b{ 0, 1, 1, 0 }, c{ 0, 1, 0, 1 };
    const int32_t la = cache.Insert(a), lb = cache.Insert(b);
    ASSERT_GE(la, 0); ASSERT_GE(lb, 0); ASSERT_NE(la, lb);

    // Full, and both pages belong to this frame : nothing can be taken
    EXPECT_EQ(cache.Insert(c), -1);

    // Next frame only `b` is used : `a` goes
    cache.BeginFrame(2);
    cache.Bind(b);
    const int32_t lc = cache.Insert(c);
    EXPECT_EQ(lc, la);
    EXPECT_FALSE(cache.IsResident(a));
    EXPECT_TRUE(cache.IsResident(b));
    EXPECT_TRUE(cache.IsResident(c));
    EXPECT_EQ(cache.Stats().evictions, 1u);

    // Inserting what is there is free and gives the same layer
    EXPECT_EQ(cache.Insert(c), lc);
}

TEST(PageCache, FailedTilesWaitBeforeBeingAskedAgainAndInvalidatedOnesReturn)
{
    TilePageCache cache(4, /*retryFrames*/ 10);
    cache.BeginFrame(1);
    const TileId t{ 0, 1, 1, 1 };
    cache.Bind(t);
    auto requests = cache.TakeRequests(10);
    ASSERT_EQ(requests.size(), 2u);   // the root, then t
    cache.Fail(t);

    cache.BeginFrame(5);
    cache.Bind(t);
    EXPECT_TRUE(cache.TakeRequests(10).empty()) << "still waiting";
    cache.BeginFrame(12);
    cache.Bind(t);
    const auto again = cache.TakeRequests(10);
    ASSERT_EQ(again.size(), 1u);
    EXPECT_EQ(again[0].id, t);

    // A page whose data changed leaves and is asked for again
    ASSERT_GE(cache.Insert(t), 0);
    EXPECT_TRUE(cache.IsResident(t));
    cache.Invalidate(t);
    EXPECT_FALSE(cache.IsResident(t));
    EXPECT_EQ(cache.TakeRequests(10).size(), 1u);

    cache.Clear();
    EXPECT_EQ(cache.Stats().resident, 0u);
    EXPECT_EQ(cache.Stats().pending, 0u);
}

TEST(TileInstanceRecord, HoldsThePatchRelativeToTheRenderOriginAtPlanetScale)
{
    static_assert(sizeof(TileInstance) == 224);
    const Ellipsoid wgs = Ellipsoid::Wgs84();
    const EllipsoidTopology planet(wgs);

    // A tile at level 16 near some place, the render origin 1 m from one corner : a float must still place the points to the millimetre
    const TileId id{ 2, 16, 40000, 20000 };
    const double scale = 1.0 / double(id.TilesPerSide());
    const DVec3 corner = planet.Surface(id.face, id.x * scale, id.y * scale);
    const DVec3 origin = corner + DVec3(1.0, 0.5, 0.25);

    TileBinding binding;
    binding.layer = 3; binding.scale = 0.5f; binding.offsetX = 0.5f; binding.levelsUp = 1;
    TileInstanceParams params;
    params.parentRange = 1000.0;
    params.heightRange = { 1250.0f, 80.0f };     // of the page, not of the surface
    const TileInstance instance = MakeTileInstance(planet, id, binding, origin, params);

    EXPECT_NEAR(instance.points[0][0], -1.0f, 1e-3);
    EXPECT_NEAR(instance.points[0][1], -0.5f, 1e-3);
    EXPECT_NEAR(instance.points[0][2], -0.25f, 1e-3);
    for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i) {
            const DVec3 expected = planet.Surface(id.face, (id.x + 0.5 * i) * scale, (id.y + 0.5 * j) * scale) - origin;
            const float* point = instance.points[j * 3 + i];
            EXPECT_NEAR(glm::length(DVec3(point[0], point[1], point[2]) - expected), 0.0, 1e-3);
        }
    EXPECT_EQ(instance.pageLayer, 3);
    EXPECT_FLOAT_EQ(instance.heightOffset, 1250.0f);
    EXPECT_FLOAT_EQ(instance.heightScale, 80.0f);
    EXPECT_FLOAT_EQ(instance.pageScaleOffset[0], 0.5f);
    EXPECT_FLOAT_EQ(instance.pageScaleOffset[2], 0.5f);
    EXPECT_EQ(instance.level, 16u);
    EXPECT_EQ(instance.flags, 1u);
    EXPECT_NEAR(instance.skirt, planet.FaceSize() * scale * kSkirtFraction, 1e-3);
    EXPECT_FLOAT_EQ(instance.morphEnd, 1000.0f);
    EXPECT_FLOAT_EQ(instance.morphStart, float(1000.0 * kMorphStartFraction));
    EXPECT_FLOAT_EQ(instance.orientation, 1.0f);
    // The texture repeats join : where this tile ends, the next one begins, whole repetitions apart
    const TileInstance next = MakeTileInstance(planet, TileId{ id.face, id.level, id.x + 1, id.y }, binding, origin, params);
    const double seam = double(instance.textureScaleOffset[2]) + instance.textureScaleOffset[0] - next.textureScaleOffset[2];
    EXPECT_NEAR(seam - std::round(seam), 0.0, 1e-4);
}

TEST(TileInstanceRecord, OrientationFollowsTheHandednessOfTheTopology)
{
    // u is +X and v is +Z on a plane, so u x v points down : the shader walks v backwards
    const PlaneTopology plane(DVec3(0.0), 1024.0);
    const TileInstance flat = MakeTileInstance(plane, TileId{}, TileBinding{}, DVec3(0.0));
    EXPECT_FLOAT_EQ(flat.orientation, -1.0f);
    // A root tile has no parent to morph to
    EXPECT_GT(flat.morphStart, 1e20f);
    // Every face of the planet is the other way round
    const EllipsoidTopology planet(Ellipsoid::Wgs84());
    for (uint8_t face = 0; face < 6; ++face)
        EXPECT_FLOAT_EQ(MakeTileInstance(planet, TileId{ face, 0, 0, 0 }, TileBinding{}, DVec3(0.0)).orientation, 1.0f) << int(face);
}

TEST(TileGridMesh, FacesUpAndItsSkirtFacesOutwards)
{
    const uint32_t quads = 4;
    const TileGrid grid = MakeTileGrid(quads);
    ASSERT_EQ(grid.vertices.size(), size_t((quads + 1) * (quads + 1) + 4 * (quads + 1)));
    ASSERT_EQ(grid.indices.size(), size_t(6 * (quads * quads + 4 * quads)));

    // Seen as points (u, v, -skirt) the surface lies in z = 0 and the skirt hangs below : u x v is +z
    for (size_t t = 0; t < grid.indices.size(); t += 3) {
        glm::vec3 p[3];
        for (int k = 0; k < 3; ++k) {
            ASSERT_LT(grid.indices[t + k], grid.vertices.size());
            const glm::vec3& v = grid.vertices[grid.indices[t + k]].position;
            p[k] = glm::vec3(v.x, v.y, -v.z);
        }
        const glm::vec3 normal = glm::cross(p[1] - p[0], p[2] - p[0]);
        ASSERT_GT(glm::length(normal), 0.0f);
        if (p[0].z == 0.0f && p[1].z == 0.0f && p[2].z == 0.0f) {
            EXPECT_GT(normal.z, 0.0f);
        } else {
            const glm::vec3 outwards = (p[0] + p[1] + p[2]) / 3.0f - glm::vec3(0.5f, 0.5f, 0.0f);
            EXPECT_GT(glm::dot(glm::vec2(normal), glm::vec2(outwards)), 0.0f);
        }
    }
    // Odd sizes are rounded up : geomorphing pairs the vertices
    EXPECT_EQ(MakeTileGrid(3).vertices.size(), grid.vertices.size());
}

TEST(TileSelection, RangeAndMaxDistanceBoundWhatIsSelected)
{
    const PlaneTopology plane(DVec3(0.0), 4096.0);
    SurfaceView view;
    view.eye = DVec3(2048.0, 10.0, 2048.0);
    view.frustum = EverywhereFrustum();
    view.projectionScale = 500.0;
    SelectionParams params;
    params.minHeight = 0.0;
    params.maxHeight = 1.0;
    params.maxLevel = 8;

    // A tile is refined exactly while it is nearer than its range
    EXPECT_DOUBLE_EQ(RefinementRange(plane, 0, view.projectionScale, params), 4096.0 / 64.0 * 500.0 / 2.0);
    EXPECT_DOUBLE_EQ(RefinementRange(plane, 3, view.projectionScale, params), RefinementRange(plane, 0, view.projectionScale, params) / 8.0);
    std::vector<SelectedTile> tiles;
    SelectTiles(plane, view, params, tiles);
    ASSERT_FALSE(tiles.empty());
    for (const SelectedTile& tile : tiles) {
        if (tile.id.level < params.maxLevel)
            EXPECT_GE(tile.distance, RefinementRange(plane, tile.id.level, view.projectionScale, params));
        if (tile.id.level > 0)   // what coarser neighbours rely on for morphing : the parent was in range
            EXPECT_LE(tile.distance, 2.0 * RefinementRange(plane, tile.id.level - 1, view.projectionScale, params));
    }

    params.maxDistance = 300.0;
    std::vector<SelectedTile> near;
    SelectTiles(plane, view, params, near);
    ASSERT_FALSE(near.empty());
    EXPECT_LT(near.size(), tiles.size());
    for (const SelectedTile& tile : near)
        EXPECT_LE(tile.distance, 300.0);
}

TEST(PageCache, PeekAnswersWithoutAsking)
{
    TilePageCache cache(4);
    cache.BeginFrame(1);
    EXPECT_EQ(cache.Peek(TileId{ 0, 2, 1, 1 }).layer, -1);
    EXPECT_TRUE(cache.TakeRequests(8).empty());
    ASSERT_GE(cache.Insert(TileId{}), 0);
    const TileBinding binding = cache.Peek(TileId{ 0, 2, 1, 1 });
    EXPECT_EQ(binding.levelsUp, 2u);
    EXPECT_FLOAT_EQ(binding.offsetX, 0.25f);
    EXPECT_TRUE(cache.TakeRequests(8).empty());
    EXPECT_EQ(cache.Stats().misses, 0u);
}

TEST(TiledSurfaceDescription, RefusesWhatCannotBeDrawn)
{
    TiledSurfaceDesc desc;
    EXPECT_STRNE(ValidateDesc(desc), "");
    desc.topology = std::make_shared<PlaneTopology>(DVec3(0.0), 100.0);
    desc.material = std::shared_ptr<Shard::Engine::Rendering::Material>(std::shared_ptr<void>(), reinterpret_cast<Shard::Engine::Rendering::Material*>(1));   // never used
    EXPECT_STREQ(ValidateDesc(desc), "");
    desc.gridQuads = 63;
    EXPECT_STRNE(ValidateDesc(desc), "");
    desc.gridQuads = 64;
    desc.pageSize = 100;
    EXPECT_STRNE(ValidateDesc(desc), "");
    desc.pageSize = 131;          // 2 samples per quad
    EXPECT_STREQ(ValidateDesc(desc), "");
    desc.pageSize = 1027;
    desc.pageCapacity = 2048;     // 4 GiB
    EXPECT_STRNE(ValidateDesc(desc), "");
}

TEST(TiledSurfaceDescription, ChecksTheChannelsAndTheHoleMask)
{
    TiledSurfaceDesc desc;
    desc.topology = std::make_shared<PlaneTopology>(DVec3(0.0), 100.0);
    desc.material = std::shared_ptr<Shard::Engine::Rendering::Material>(std::shared_ptr<void>(), reinterpret_cast<Shard::Engine::Rendering::Material*>(1));   // never used
    desc.channels = { ChannelFormat::RGBA8, ChannelFormat::RG8, ChannelFormat::R16, ChannelFormat::R8 };
    desc.holeChannel = 3;
    EXPECT_STREQ(ValidateDesc(desc), "");
    desc.holeChannel = 4;
    EXPECT_STRNE(ValidateDesc(desc), "");
    desc.holeChannel = -1;
    desc.channels.push_back(ChannelFormat::R8);
    EXPECT_STRNE(ValidateDesc(desc), "");
    desc.channels.assign(4, ChannelFormat::RGBA8);
    desc.pageSize = 515;
    desc.pageCapacity = 1024;     // the heights alone fit in 2 GiB, not with four RGBA8 channels
    EXPECT_STRNE(ValidateDesc(desc), "");
    desc.channels.clear();
    EXPECT_STREQ(ValidateDesc(desc), "");
    EXPECT_EQ(BytesPerSample(ChannelFormat::R8), 1u);
    EXPECT_EQ(BytesPerSample(ChannelFormat::RG8), 2u);
    EXPECT_EQ(BytesPerSample(ChannelFormat::R16), 2u);
    EXPECT_EQ(BytesPerSample(ChannelFormat::RGBA8), 4u);
}
