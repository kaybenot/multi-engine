#pragma once
// What the components of a world show along their curves, worked out once for all who ask (the renderer, bakes of light) and
// again when the component, the curve or the model changes, not when the curve's entity moves.
#include <cstdint>
#include <memory>
#include <vector>

#include "me/splines/AlongSpline.h"

namespace me {

struct ShownAlong {
    uint64_t serial = 0;                // never the same for two of them
    std::vector<SplineObject> objects;  // SplineObjects
    struct Part {
        Vec3 origin;
        std::shared_ptr<const MeshData> mesh;
    };
    std::vector<Part> parts;            // SplineMesh
};

// Everything is in the space of `curve`. Any thread. What nobody asks for goes after a few seconds.
std::shared_ptr<const ShownAlong> shownAlong(const World& world, EntityId entity, const SplineObjects& settings, const std::shared_ptr<const SplineCurve>& curve);
std::shared_ptr<const ShownAlong> shownAlong(const World& world, EntityId entity, const SplineMesh& settings, const std::shared_ptr<const SplineCurve>& curve,
                                             const std::shared_ptr<const MeshData>& model);
void forgetShownAlong();

// The model of a SplineMesh: a built-in one, or a file. nullptr: it is not in memory yet (`loading`, unless `wait`), or there is none.
std::shared_ptr<const MeshData> modelToBend(uint64_t asset, bool wait = false, bool* loading = nullptr);

}  // namespace me
