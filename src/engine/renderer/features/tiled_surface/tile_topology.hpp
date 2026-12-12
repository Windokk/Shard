#pragma once

#include <array>
#include <cstdint>

#include "engine/core/math/ellipsoid.hpp"
#include "engine/core/math/math.hpp"
#include "engine/renderer/features/tiled_surface/tile_id.hpp"

// What shape a tiled surface covers. The tiles, their selection and their cache do not care : they ask the topology where a tile is and how big it is.
//
//   PlaneTopology      a flat square of terrain, in the engine's own axes (x east, z south, y up)
//   EllipsoidTopology  a planet : the six faces of a cube pushed onto an ellipsoid of revolution (the sphere, the flattened Earth)
//
// A topology is immutable once built and has no state, so any thread may use it. Everything is in double precision : at planet scale a float cannot tell
// two points half a metre apart.
namespace Shard::Engine::Rendering::TiledSurface {

    using Core::DVec3;

    // A sphere that holds a tile, with its height range : what the frustum and the horizon are tested against. The axis aligned box of the same samples is kept too, a
    // much better measure of the distance to a tile than the sphere's (the eye stands inside the sphere of the tile it is over, and of its neighbours).
    struct BoundingSphere {
        DVec3 centre{ 0.0 };
        double radius = 0.0;
        DVec3 boxMin{ 0.0 };
        DVec3 boxMax{ 0.0 };
    };

    class ITileTopology {
    public:
        virtual ~ITileTopology() = default;

        virtual uint32_t FaceCount() const = 0;

        // The point of the reference surface (height 0) at (u, v) in [0, 1] x [0, 1] of a face, in world space, and its unit normal there. These two
        // define where everything lies : a tile is the part of a face from (x, y) / 2^level to (x + 1, y + 1) / 2^level.
        virtual DVec3 Surface(uint32_t face, double u, double v) const = 0;
        virtual DVec3 Up(uint32_t face, double u, double v) const = 0;

        // The length of the side of a level 0 tile, in metres, as the surface is walked : sets how fine the tiles of each level are
        virtual double FaceSize() const = 0;

        // A sphere centred on HorizonCentre that lies entirely inside the body (its radius, 0 for a flat surface) : a tile that this sphere hides from the eye
        // is behind the horizon and is not drawn.
        virtual double HorizonRadius() const { return 0.0; }
        virtual DVec3 HorizonCentre() const { return DVec3(0.0); }

        // The tile's sphere, over the heights [minHeight, maxHeight] above the reference surface (the highest peak and the deepest valley of the data).
        // Sampled on a 3 x 3 grid of the tile : exact for a plane, and for a curved tile within the sag, which the radius includes.
        BoundingSphere Bounds(const TileId& tile, double minHeight, double maxHeight) const
        {
            const double scale = 1.0 / double(tile.TilesPerSide());
            DVec3 low(1e300), high(-1e300);
            for (int j = 0; j <= 2; ++j)
                for (int i = 0; i <= 2; ++i) {
                    const double u = (double(tile.x) + 0.5 * i) * scale, v = (double(tile.y) + 0.5 * j) * scale;
                    const DVec3 base = Surface(tile.face, u, v), up = Up(tile.face, u, v);
                    for (const double height : { minHeight, maxHeight }) {
                        const DVec3 p = base + up * height;
                        low = glm::min(low, p);
                        high = glm::max(high, p);
                    }
                }
            BoundingSphere out;
            out.centre = (low + high) * 0.5;
            out.radius = glm::length(high - low) * 0.5;
            out.boxMin = low;
            out.boxMax = high;
            return out;
        }
    };

    // A square of flat terrain whose corner (u = 0, v = 0) is `origin` : u runs along +X, v along +Z, up is +Y. One face.
    class PlaneTopology final : public ITileTopology {
    public:
        PlaneTopology(const DVec3& origin, double size) : m_Origin(origin), m_Size(size > 1e-6 ? size : 1e-6) {}

        uint32_t FaceCount() const override { return 1; }
        DVec3 Surface(uint32_t, double u, double v) const override { return m_Origin + DVec3(u * m_Size, 0.0, v * m_Size); }
        DVec3 Up(uint32_t, double, double) const override { return DVec3(0.0, 1.0, 0.0); }
        double FaceSize() const override { return m_Size; }

    private:
        DVec3 m_Origin;
        double m_Size;
    };

    // A planet : a cube pushed onto an ellipsoid, six faces of equal size (the "equal angle" cube map : the faces are warped by tan so that their tiles are of nearly
    // the same size from the middle of a face to its corner, where a plain cube map stretches them by 1.7). Face 0 is the north pole, 1 the south, 2 to 5 the equator
    // (+X, -X, +Z, -Z). u and v run as the face's first and second tangent in FaceBasis.
    class EllipsoidTopology final : public ITileTopology {
    public:
        explicit EllipsoidTopology(const Core::Ellipsoid& ellipsoid, const DVec3& centre = DVec3(0.0)) : m_Ellipsoid(ellipsoid), m_Centre(centre) {}

        uint32_t FaceCount() const override { return 6; }

        DVec3 Surface(uint32_t face, double u, double v) const override
        {
            const DVec3 d = Direction(face, u, v);
            // Radial projection : the point of the ellipsoid on the ray from the centre along d
            const double a = m_Ellipsoid.Equatorial(), b = m_Ellipsoid.Polar();
            const double t = 1.0 / std::sqrt((d.x * d.x + d.z * d.z) / (a * a) + d.y * d.y / (b * b));
            return m_Centre + d * t;
        }

        DVec3 Up(uint32_t face, double u, double v) const override
        {
            return m_Ellipsoid.NormalAtSurface(Surface(face, u, v) - m_Centre);
        }

        // A quarter of the circumference : the arc of a face along the equator (or a meridian, for the polar faces)
        double FaceSize() const override { return 0.5 * 3.14159265358979323846 * m_Ellipsoid.MeanRadius(); }

        double HorizonRadius() const override { return m_Ellipsoid.Polar(); }
        DVec3 HorizonCentre() const override { return m_Centre; }

        const Core::Ellipsoid& Shape() const { return m_Ellipsoid; }

    private:
        // The unit direction from the centre through (u, v) of a face
        static DVec3 Direction(uint32_t face, double u, double v)
        {
            struct Basis { DVec3 normal, tangentU, tangentV; };
            static const Basis kBases[6] = {
                { DVec3(0, 1, 0),  DVec3(1, 0, 0),  DVec3(0, 0, -1) },
                { DVec3(0, -1, 0), DVec3(1, 0, 0),  DVec3(0, 0, 1) },
                { DVec3(1, 0, 0),  DVec3(0, 0, -1), DVec3(0, 1, 0) },
                { DVec3(-1, 0, 0), DVec3(0, 0, 1),  DVec3(0, 1, 0) },
                { DVec3(0, 0, 1),  DVec3(1, 0, 0),  DVec3(0, 1, 0) },
                { DVec3(0, 0, -1), DVec3(-1, 0, 0), DVec3(0, 1, 0) },
            };
            const Basis& basis = kBases[face < 6 ? face : 0];
            constexpr double kQuarterPi = 0.78539816339744830962;
            const double a = std::tan(kQuarterPi * (2.0 * u - 1.0)), b = std::tan(kQuarterPi * (2.0 * v - 1.0));
            return glm::normalize(basis.normal + basis.tangentU * a + basis.tangentV * b);
        }

        Core::Ellipsoid m_Ellipsoid;
        DVec3 m_Centre;
    };
}
