#include <gtest/gtest.h>

#include <cmath>
#include <random>

#include "engine/core/math/ellipsoid.hpp"

using Shard::Engine::Core::DVec3;
using Shard::Engine::Core::Ellipsoid;
using Shard::Engine::Core::EllipsoidProjection;
using Shard::Engine::Core::GeodeticPosition;

namespace {
    constexpr double kPi = 3.14159265358979323846;
    double Rad(double degrees) { return degrees * kPi / 180.0; }

    // The three planets the tests walk over : a sphere, the Earth, and a body longer than it is wide (a prolate one exercises the swapped axes)
    const Ellipsoid kBodies[] = { Ellipsoid::Sphere(1737400.0), Ellipsoid::Wgs84(), Ellipsoid(1000.0, 3000.0), Ellipsoid(5000.0, 10.0) };
}

TEST(Ellipsoid, Wgs84MatchesPublishedNumbers)
{
    const Ellipsoid earth = Ellipsoid::Wgs84();
    EXPECT_NEAR(earth.Flattening(), 1.0 / 298.257223563, 1e-12);
    EXPECT_FALSE(earth.IsSphere());

    // The geocentric distance of the surface at 45 degrees north is a classic number : 6 367 489.5 m
    const DVec3 p = earth.FromGeodetic(Rad(45.0), 0.0, 0.0);
    EXPECT_NEAR(glm::length(p), 6367489.5, 0.1);
    // At the pole the surface is the polar radius, at the equator the equatorial one
    EXPECT_NEAR(earth.FromGeodetic(Rad(90.0), 0.0).y, 6356752.314245179, 1e-6);
    EXPECT_NEAR(earth.FromGeodetic(0.0, 0.0).x, 6378137.0, 1e-6);
}

TEST(Ellipsoid, LongitudeGrowsEastward)
{
    // Looking down from the north pole east is counter-clockwise : +X (0 degrees) then -Z (90 degrees east)
    const Ellipsoid sphere = Ellipsoid::Sphere(100.0);
    const DVec3 east = sphere.FromGeodetic(0.0, Rad(90.0));
    EXPECT_NEAR(east.x, 0.0, 1e-9);
    EXPECT_NEAR(east.z, -100.0, 1e-9);
    const GeodeticPosition back = sphere.ToGeodetic(east);
    EXPECT_NEAR(back.longitude, Rad(90.0), 1e-12);
}

TEST(Ellipsoid, GeodeticRoundTripEverywhere)
{
    for (const Ellipsoid& body : kBodies) {
        const double scale = std::max(body.Equatorial(), body.Polar());
        for (int lat = -90; lat <= 90; lat += 15) {
            for (int lon = -180; lon < 180; lon += 30) {
                for (const double heightFraction : { -0.4, -0.01, 0.0, 1e-6, 0.3, 5.0 }) {
                    // Inside the body the nearest surface point is not unique past the evolute (the surface of the centres of curvature), so a point below the surface
                    // is taken within the smallest radius of curvature of the body : b^2 / a at the rim of an oblate one, a^2 / b at the tip of a prolate one
                    const double a = body.Equatorial(), b = body.Polar();
                    const double depthLimit = std::min(b * b / a, a * a / b);
                    const double height = heightFraction < 0.0 ? heightFraction * depthLimit : heightFraction * std::min(a, b);
                    const DVec3 p = body.FromGeodetic(Rad(lat), Rad(lon), height);
                    const GeodeticPosition g = body.ToGeodetic(p);
                    const DVec3 again = body.FromGeodetic(g);
                    EXPECT_LT(glm::length(again - p), 1e-9 * scale + 1e-7) << "lat " << lat << " lon " << lon << " h " << height << " a " << body.Equatorial() << " b " << body.Polar();
                    EXPECT_NEAR(g.height, height, 1e-9 * scale + 1e-7);
                    if (std::abs(lat) < 90) EXPECT_NEAR(g.latitude, Rad(lat), 1e-9);
                }
            }
        }
    }
}

TEST(Ellipsoid, ProjectedPointIsOnTheSurfaceAndNormalIsOrthogonal)
{
    std::mt19937_64 rng(7);
    for (const Ellipsoid& body : kBodies) {
        const double scale = std::max(body.Equatorial(), body.Polar());
        std::uniform_real_distribution<double> any(-2.0 * scale, 2.0 * scale);
        for (int i = 0; i < 400; ++i) {
            const DVec3 p(any(rng), any(rng), any(rng));
            const EllipsoidProjection nearest = body.Project(p);
            const double a2 = body.Equatorial() * body.Equatorial(), b2 = body.Polar() * body.Polar();
            const DVec3 s = nearest.surface;
            EXPECT_NEAR((s.x * s.x + s.z * s.z) / a2 + s.y * s.y / b2, 1.0, 1e-9);
            EXPECT_NEAR(glm::length(nearest.up), 1.0, 1e-12);
            // The segment from the surface to the point runs along the normal : that is what makes it the *nearest* point
            const DVec3 along = p - s;
            EXPECT_LT(glm::length(glm::cross(along, nearest.up)), 1e-7 * scale);
            EXPECT_NEAR(glm::dot(along, nearest.up), nearest.height, 1e-7 * scale);
            // No other point of the surface is nearer
            for (int k = 0; k < 40; ++k) {
                const DVec3 other = body.FromGeodetic(Rad(rng() % 181 - 90.0), Rad(double(rng() % 360)), 0.0);
                EXPECT_GE(glm::length(p - other) + 1e-7 * scale, std::abs(nearest.height));
            }
        }
    }
}

TEST(Ellipsoid, CentreAndPolesAreHandled)
{
    for (const Ellipsoid& body : kBodies) {
        // Inside the middle of the body : negative height, a finite unit normal
        const EllipsoidProjection centre = body.Project(DVec3(0.0));
        EXPECT_LT(centre.height, 0.0);
        EXPECT_TRUE(std::isfinite(glm::length(centre.up)));
        EXPECT_NEAR(glm::length(centre.up), 1.0, 1e-12);

        // On the polar axis, above and below
        for (const double sign : { 1.0, -1.0 }) {
            const EllipsoidProjection pole = body.Project(DVec3(0.0, sign * (body.Polar() + 25.0), 0.0));
            EXPECT_NEAR(pole.height, 25.0, 1e-6);
            EXPECT_NEAR(pole.up.y, sign, 1e-12);
            const GeodeticPosition g = body.ToGeodetic(DVec3(0.0, sign * (body.Polar() + 25.0), 0.0));
            EXPECT_NEAR(g.latitude, sign * kPi / 2.0, 1e-12);
            EXPECT_EQ(g.longitude, 0.0);
        }
    }
}

TEST(Ellipsoid, SphereTakesTheExactPath)
{
    const Ellipsoid sphere = Ellipsoid::Sphere(6371000.0);
    EXPECT_TRUE(sphere.IsSphere());
    const DVec3 p(1.0e7, -3.0e6, 2.0e6);
    const EllipsoidProjection nearest = sphere.Project(p);
    EXPECT_DOUBLE_EQ(nearest.height, glm::length(p) - 6371000.0);
    EXPECT_NEAR(glm::length(nearest.up - p / glm::length(p)), 0.0, 1e-15);
    EXPECT_DOUBLE_EQ(sphere.MeanRadius(), 6371000.0);
}

TEST(Ellipsoid, GeodeticLatitudeDiffersFromGeocentricOnAFlattenedBody)
{
    const Ellipsoid earth = Ellipsoid::Wgs84();
    const DVec3 p = earth.FromGeodetic(Rad(45.0), 0.0, 0.0);
    const double geocentric = std::atan2(p.y, p.x);
    EXPECT_LT(geocentric, Rad(45.0));
    EXPECT_NEAR(Rad(45.0) - geocentric, Rad(0.1924), 1e-4);   // 11.5 arc minutes, the largest difference there is
}

TEST(Ellipsoid, LocalFrameIsOrthonormalAndPointsEastAndNorth)
{
    const Ellipsoid earth = Ellipsoid::Wgs84();
    const DVec3 up = earth.UpAt(earth.FromGeodetic(Rad(48.85), Rad(2.35), 0.0));
    DVec3 east, north;
    Ellipsoid::LocalFrame(up, east, north);
    EXPECT_NEAR(glm::length(east), 1.0, 1e-12);
    EXPECT_NEAR(glm::length(north), 1.0, 1e-12);
    EXPECT_NEAR(glm::dot(east, north), 0.0, 1e-12);
    EXPECT_NEAR(glm::dot(east, up), 0.0, 1e-12);
    EXPECT_GT(north.y, 0.0);                      // north goes towards the pole
    // Walking east a little raises the longitude, walking north raises the latitude
    const GeodeticPosition here = earth.ToGeodetic(earth.FromGeodetic(Rad(48.85), Rad(2.35), 0.0));
    const GeodeticPosition eastward = earth.ToGeodetic(earth.FromGeodetic(Rad(48.85), Rad(2.35), 0.0) + east * 100.0);
    const GeodeticPosition northward = earth.ToGeodetic(earth.FromGeodetic(Rad(48.85), Rad(2.35), 0.0) + north * 100.0);
    EXPECT_GT(eastward.longitude, here.longitude);
    EXPECT_GT(northward.latitude, here.latitude);
}
