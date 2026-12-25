#include "SplineBake.h"

#include "ShownAlong.h"
#include "me/core/Hash.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/World.h"

namespace me {
namespace {

// Of something in the curve's space, `offset` from its origin.
Mat4 placeOf(const PlacedSpline& spline, Vec3 offset, const BakeRegion& region) {
    float r[3][3];
    rotationMatrix(spline.rotation, r);
    Mat4 m = Mat4::identity();
    for (int c = 0; c < 3; ++c)
        for (int row = 0; row < 3; ++row) m.m[c][row] = r[row][c];
    const Vec3 at = (spline.position - region.origin) + rotate(spline.rotation, offset);
    m.m[3][0] = at.x;
    m.m[3][1] = at.y;
    m.m[3][2] = at.z;
    return m;
}

}  // namespace

void splineBakeGeometry(const World& world, const BakeRegion& region, std::vector<BakeGeometry>& out) {
    const ComponentId objects = world.registry().idOf(kSplineObjectsName), meshes = world.registry().idOf(kSplineMeshName);
    if (objects != kInvalidComponent)
        world.forEachWith(objects, [&](EntityId e, const void* data) {
            const auto& c = *static_cast<const SplineObjects*>(data);
            const PlacedSpline spline = c.mesh ? placedSpline(world, splineOf(c.spline, e)) : PlacedSpline{};
            if (!spline) return;
            const std::shared_ptr<const ShownAlong> shown = shownAlong(world, e, c, spline.curve);
            if (shown->objects.empty()) return;
            BakeGeometry g;
            g.entity = e;
            g.needsStatic = true;
            g.model = c.mesh;
            g.material = c.material;
            g.transform = placeOf(spline, {}, region);
            if (region.pieces) g.stamp = hashCombine(0x53504F42, shown->serial) | 1;
            if (!region.pieces || !region.known || !region.known(g.stamp)) {
                g.places.reserve(shown->objects.size());
                for (const SplineObject& o : shown->objects) g.places.push_back({o.position, o.rotation, {o.scale, o.scale, o.scale}});
            }
            out.push_back(std::move(g));
        });
    if (meshes != kInvalidComponent)
        world.forEachWith(meshes, [&](EntityId e, const void* data) {
            const auto& c = *static_cast<const SplineMesh*>(data);
            const PlacedSpline spline = c.mesh ? placedSpline(world, splineOf(c.spline, e)) : PlacedSpline{};
            if (!spline) return;
            const std::shared_ptr<const MeshData> model = modelToBend(c.mesh, !region.pieces, region.missing);
            if (!model) return;
            const std::shared_ptr<const ShownAlong> shown = shownAlong(world, e, c, spline.curve, model);
            for (size_t i = 0; i < shown->parts.size(); ++i) {
                BakeGeometry g;
                g.entity = e;
                g.needsStatic = true;
                g.mesh = shown->parts[i].mesh;
                g.material = c.material ? c.material : static_cast<uint64_t>(BuiltinMaterial::DefaultLit);
                g.transform = placeOf(spline, shown->parts[i].origin, region);
                if (region.pieces) g.stamp = hashCombine(hashCombine(hashCombine(0x5350424D, shown->serial), i), c.material) | 1;
                out.push_back(std::move(g));
            }
        });
}

}  // namespace me
