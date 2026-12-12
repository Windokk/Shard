#pragma once

// An ellipsoid of revolution (a sphere, a flattened planet) : where a point is above its surface, which way is up, and how latitude, longitude and height
// turn into a position and back. Everything is double precision : a planet's coordinates are millions of metres, and a float step there is half a metre.
//
// Conventions, the same everywhere in the engine :
//   - the centre of the ellipsoid is the origin of the space the functions are given (move a point into it with `p - centre` first, and rotate by the inverse
//     of the body's rotation when it is turned)
//   - the polar axis is +Y (the engine's up), the north pole is at +Y
//   - longitude 0 is the +X axis, and it grows towards -Z, which is counter-clockwise when looking down from the north pole (east is where the sun rises)
//   - latitude is the *geodetic* one : the angle between the equatorial plane and the surface normal, not the angle seen from the centre. They are the same on a sphere
//   - height is the distance along the normal to the surface, positive above it, negative inside

#include <algorithm>
#include <cmath>

#include "engine/core/math/math.hpp"

namespace Shard::Engine::Core {

    // Where a point is relative to an ellipsoid's surface
    struct EllipsoidProjection {
        DVec3  surface{ 0.0 };     // the point of the surface nearest to the given point
        DVec3  up{ 0.0, 1.0, 0.0 };  // the unit normal of the surface there, pointing out : what "up" is for someone standing on it
        double height = 0.0;       // the distance to the surface along `up`, negative inside
    };

    // Latitude and longitude in radians, height in metres
    struct GeodeticPosition {
        double latitude = 0.0;
        double longitude = 0.0;
        double height = 0.0;
    };

    class Ellipsoid {
    public:
        // Semi-axes in metres : `equatorial` in the X-Z plane, `polar` along Y. Both are clamped to a micrometre so the maths never divides by zero.
        constexpr Ellipsoid(double equatorial, double polar) : m_Equatorial(std::max(equatorial, kMinRadius)), m_Polar(std::max(polar, kMinRadius)) {}

        static constexpr Ellipsoid Sphere(double radius) { return Ellipsoid(radius, radius); }

        // The Earth as the GPS and every DEM see it (WGS 84) : flattened by 1 / 298.257223563, 21 km shorter from pole to pole than across the equator
        static constexpr Ellipsoid Wgs84() { return Ellipsoid(6378137.0, 6356752.314245179); }

        constexpr double Equatorial() const { return m_Equatorial; }
        constexpr double Polar() const { return m_Polar; }

        // A sphere is the common case and has cheaper, exact formulas : every function below takes that path
        constexpr bool IsSphere() const { return m_Equatorial == m_Polar; }

        // (equatorial - polar) / equatorial : 0 for a sphere, positive for a planet flattened at the poles
        constexpr double Flattening() const { return (m_Equatorial - m_Polar) / m_Equatorial; }

        // The radius of the sphere that has the same volume, a good single number for "how big is this planet"
        double MeanRadius() const { return std::cbrt(m_Equatorial * m_Equatorial * m_Polar); }

        // The nearest point of the surface to `p`, the surface's normal there and the signed distance. Exact : the nearest point of an ellipse is found by
        // bisection on the root of a monotonic function (Eberly, "Distance from a Point to an Ellipse, an Ellipsoid, or a Hyperellipsoid"), which converges
        // for every point, the centre and the poles included, where a fixed-point iteration (Bowring...) diverges a few kilometres from the core.
        EllipsoidProjection Project(const DVec3& p) const
        {
            EllipsoidProjection out;
            if (IsSphere()) {
                const double length = glm::length(p);
                out.up = length > kTiny ? p / length : DVec3(0.0, 1.0, 0.0);
                out.surface = out.up * m_Equatorial;
                out.height = length - m_Equatorial;
                return out;
            }

            // Everything about a body of revolution happens in the half-plane through the polar axis and the point : (r, y)
            const double r = std::hypot(p.x, p.z);
            const DVec2 meridian = r > kTiny ? DVec2(p.x / r, p.z / r) : DVec2(1.0, 0.0);   // which way the half-plane points, arbitrary at a pole
            const double sy = p.y < 0.0 ? -1.0 : 1.0;                                         // the problem is solved in the first quadrant and mirrored

            double sr = 0.0, sy_ = 0.0, distance = 0.0;
            NearestOnEllipse(m_Equatorial, m_Polar, r, std::abs(p.y), sr, sy_, distance);

            // Outward normal of the ellipse at its nearest point : the gradient of (r / a)^2 + (y / b)^2
            const double nr = sr / (m_Equatorial * m_Equatorial);
            const double ny = sy_ / (m_Polar * m_Polar);
            const double nl = std::hypot(nr, ny);
            const double ur = nr / nl, uy = ny / nl;

            out.surface = DVec3(meridian.x * sr, sy * sy_, meridian.y * sr);
            out.up = DVec3(meridian.x * ur, sy * uy, meridian.y * ur);
            const double outside = (r / m_Equatorial) * (r / m_Equatorial) + (p.y / m_Polar) * (p.y / m_Polar);
            out.height = outside >= 1.0 ? distance : -distance;
            return out;
        }

        // Height above the surface, negative inside : Project(p).height without the rest
        double HeightAbove(const DVec3& p) const { return Project(p).height; }

        // The unit normal at the surface point nearest to `p` : the "up" of whoever stands there
        DVec3 UpAt(const DVec3& p) const { return Project(p).up; }

        // The unit normal at a point *on* the surface (cheaper than Project, and what a mesh's vertex normals are)
        DVec3 NormalAtSurface(const DVec3& surface) const
        {
            const DVec3 gradient(surface.x / (m_Equatorial * m_Equatorial), surface.y / (m_Polar * m_Polar), surface.z / (m_Equatorial * m_Equatorial));
            const double length = glm::length(gradient);
            return length > kTiny ? gradient / length : DVec3(0.0, 1.0, 0.0);
        }

        // Latitude, longitude, height of a point : the inverse of FromGeodetic. At a pole the longitude is 0.
        GeodeticPosition ToGeodetic(const DVec3& p) const
        {
            const EllipsoidProjection nearest = Project(p);
            GeodeticPosition out;
            out.height = nearest.height;
            out.latitude = std::atan2(nearest.up.y, std::hypot(nearest.up.x, nearest.up.z));
            out.longitude = (p.x == 0.0 && p.z == 0.0) ? 0.0 : std::atan2(-p.z, p.x);
            return out;
        }

        // The position of a latitude, longitude (radians) and a height above the surface
        DVec3 FromGeodetic(double latitude, double longitude, double height = 0.0) const
        {
            const double sinLat = std::sin(latitude), cosLat = std::cos(latitude);
            // N is the distance from the surface to the polar axis, measured along the normal
            const double n = m_Equatorial * m_Equatorial / std::sqrt(m_Equatorial * m_Equatorial * cosLat * cosLat + m_Polar * m_Polar * sinLat * sinLat);
            const double ring = (n + height) * cosLat;
            return DVec3(ring * std::cos(longitude), (n * (m_Polar * m_Polar) / (m_Equatorial * m_Equatorial) + height) * sinLat, -ring * std::sin(longitude));
        }
        DVec3 FromGeodetic(const GeodeticPosition& g) const { return FromGeodetic(g.latitude, g.longitude, g.height); }

        // East and north at a point whose normal is `up` : an orthonormal frame to orient something on the surface. At a pole east is +Z.
        static void LocalFrame(const DVec3& up, DVec3& east, DVec3& north)
        {
            east = glm::cross(DVec3(0.0, 1.0, 0.0), up);
            const double length = glm::length(east);
            east = length > 1e-12 ? east / length : DVec3(0.0, 0.0, 1.0);
            north = glm::cross(up, east);
        }

        constexpr bool operator==(const Ellipsoid& o) const { return m_Equatorial == o.m_Equatorial && m_Polar == o.m_Polar; }
        constexpr bool operator!=(const Ellipsoid& o) const { return !(*this == o); }

    private:
        using DVec2 = glm::dvec2;

        static constexpr double kMinRadius = 1e-6;
        static constexpr double kTiny = 1e-12;

        // The point of the ellipse (x / e0)^2 + (y / e1)^2 = 1 nearest to (y0, y1), both coordinates of the point positive, and its distance. Works for either
        // axis being the longer one.
        static void NearestOnEllipse(double e0, double e1, double y0, double y1, double& x0, double& x1, double& distance)
        {
            if (e0 < e1) {   // a prolate body : the algorithm wants e0 >= e1, so swap the axes and swap back
                NearestOnEllipse(e1, e0, y1, y0, x1, x0, distance);
                return;
            }
            if (y1 > 0.0) {
                if (y0 > 0.0) {
                    const double z0 = y0 / e0, z1 = y1 / e1;
                    const double g = z0 * z0 + z1 * z1 - 1.0;
                    if (g != 0.0) {
                        const double r0 = (e0 / e1) * (e0 / e1);
                        const double sbar = RootOfBisection(r0, z0, z1, g);
                        x0 = r0 * y0 / (sbar + r0);
                        x1 = y1 / (sbar + 1.0);
                        distance = std::hypot(x0 - y0, x1 - y1);
                    } else {
                        x0 = y0; x1 = y1; distance = 0.0;
                    }
                } else {   // on the axis of the short side
                    x0 = 0.0; x1 = e1; distance = std::abs(y1 - e1);
                }
            } else {   // on the axis of the long side (the equatorial plane of an oblate body)
                const double numerator = e0 * y0, denominator = e0 * e0 - e1 * e1;
                if (numerator < denominator) {
                    const double xde0 = numerator / denominator;   // inside the evolute : two nearest points, take the upper one
                    x0 = e0 * xde0;
                    x1 = e1 * std::sqrt(1.0 - xde0 * xde0);
                    distance = std::hypot(x0 - y0, x1);
                } else {
                    x0 = e0; x1 = 0.0; distance = std::abs(y0 - e0);
                }
            }
        }

        // The root s of G(s) = (r0 z0 / (s + r0))^2 + (z1 / (s + 1))^2 - 1, which is decreasing and changes sign once on the bracket below. Bisection never fails
        // and ends when the midpoint stops moving, at the precision of a double (about 60 steps).
        static double RootOfBisection(double r0, double z0, double z1, double g)
        {
            const double n0 = r0 * z0;
            double s0 = z1 - 1.0;
            double s1 = g < 0.0 ? 0.0 : std::hypot(n0, z1) - 1.0;
            double s = 0.0;
            for (int i = 0; i < kMaxBisections; ++i) {
                s = 0.5 * (s0 + s1);
                if (s == s0 || s == s1) break;
                const double ratio0 = n0 / (s + r0), ratio1 = z1 / (s + 1.0);
                const double value = ratio0 * ratio0 + ratio1 * ratio1 - 1.0;
                if (value > 0.0) s0 = s;
                else if (value < 0.0) s1 = s;
                else break;
            }
            return s;
        }

        static constexpr int kMaxBisections = 1100;   // the worst case of a double's exponent range, never reached in practice

        double m_Equatorial;
        double m_Polar;
    };
}
