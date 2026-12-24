// What stands in front of an in-game screen (a UiDocument in a render texture) and so takes the pointer from it: the solid
// models the renderer draws, as it draws them (interpolated, posed, deformed), and what its extensions draw (terrain, the
// trees of me.vegetation). Asked only for a pointer that is on a screen, for the ray from the camera to the place it hits: nothing here
// runs while no screen is under a pointer.
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include "me/core/Profiler.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneRenderer.h"
#include "me/render/WorldView.h"
#include "me/rendering/Foliage.h"
#include "me/rendering/RenderComponents.h"
#include "me/netcode/NetComponents.h"
#include "me/replication/ClientHost.h"
#include "me/ui/UiRender.h"
#include "me/ui/UiSystem.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

#include "UiSurfaceMeshes.h"

namespace me::ui {

namespace {

// Whether the segment can meet a box in an entity's space (a cheap test first: most models are nowhere near the ray).
bool nearBox(const Transform& t, Vec3 lo, Vec3 hi, Vec3 from, Vec3 to) {
    const Vec3 middle = (lo + hi) * 0.5f, half = (hi - lo) * 0.5f;
    const Vec3 center = t.position + rotate(t.rotation, Vec3{middle.x * t.scale.x, middle.y * t.scale.y, middle.z * t.scale.z});
    const float radius2 = lengthSq(Vec3{half.x * t.scale.x, half.y * t.scale.y, half.z * t.scale.z}) * 1.01f + 1e-6f;
    const Vec3 along = to - from;
    const float length2 = lengthSq(along);
    const float s = length2 > 0.0f ? std::clamp(dot(center - from, along) / length2, 0.0f, 1.0f) : 0.0f;
    return lengthSq(center - (from + along * s)) <= radius2;
}

// The parts of a model that hide what is behind them: not see-through ones. All of the mesh when `whole`.
struct SolidParts {
    std::vector<uint32_t> parts;
    bool whole = false;
    bool any() const { return whole || !parts.empty(); }
};
void solidParts(render::SceneRenderer& renderer, const Model& model, render::MeshHandle mesh, SolidParts& oneSided, SolidParts& twoSided) {
    const auto put = [&](render::MaterialHandle material, int part) {
        if (renderer.isTransparent(material)) return;
        SolidParts& to = renderer.isTwoSided(material) ? twoSided : oneSided;
        if (part < 0) to.whole = true;
        else to.parts.push_back(static_cast<uint32_t>(part));
    };
    const std::vector<SubMesh>& parts = renderer.submeshes(mesh);
    if (model.material != static_cast<uint64_t>(BuiltinMaterial::DefaultLit) || parts.empty()) {
        put(renderer.materialFor(model.material), -1);
        return;
    }
    for (size_t i = 0; i < parts.size(); ++i) put(parts[i].material ? renderer.materialFor(parts[i].material) : 0, static_cast<int>(i));  // (as appendModelItems)
}

// Whether a model's solid parts are in the way. `shape`: what moved its vertices.
template <class Shape>
bool modelBlocks(render::SceneRenderer& renderer, const Model& model, render::MeshHandle mesh, const Transform& pose, Vec3 from, Vec3 to, const Shape& shape) {
    SolidParts solid[2];  // [1]: its back shows too
    solidParts(renderer, model, mesh, solid[0], solid[1]);
    for (int k = 0; k < 2; ++k) {
        if (!solid[k].any()) continue;
        UiSurface::Part part;
        part.mesh = SurfaceMeshes::instance().get(model.mesh, solid[k].whole ? std::vector<uint32_t>{} : solid[k].parts, true);
        if (!part.mesh) continue;
        part.position = pose.position;
        part.rotation = pose.rotation;
        part.scale = pose.scale;
        part.twoSided = k == 1;
        shape(part);
        if (partBlocks(part, from, to)) return true;
    }
    return false;
}

bool drawable(const render::SceneRenderer& renderer, render::MeshHandle mesh) {
    return mesh != render::SceneRenderer::kMeshLoading && mesh != render::SceneRenderer::kMeshNone && !renderer.isErrorMesh(mesh);
}

}  // namespace

bool surfaceBlocked(World& world, const ClientHost* client, const UiSurfaceHit& hit) {
    render::SceneRenderer* renderer = ImGuiResources::instance().renderer();
    if (!renderer) return false;
    ME_PROFILE_SCOPE("UI: in front of a screen");
    // up to just before the screen: its own triangles, and the monitor's body right behind them, are not in its way
    const Vec3 way = hit.position - hit.from;
    const float distance = std::sqrt(lengthSq(way));
    const float reach = distance - (0.005f + 0.001f * distance);
    if (reach <= 0.0f) return false;
    const Vec3 direction = way * (1.0f / distance), to = hit.from + direction * reach;

    std::vector<render::ExtensionSolid> solids;
    for (const render::ExtensionType& type : render::RendererExtensionRegistry::instance().types()) {
        float at = 0.0f;
        if (type.raycast && type.raycast(world, hit.from, direction, reach, at)) return true;
        if (type.solids) type.solids(world, *renderer, hit.from, to, solids);
    }
    for (const render::ExtensionSolid& solid : solids) {
        const render::MeshHandle mesh = renderer->meshFor(solid.model.mesh);
        if (!drawable(*renderer, mesh)) continue;
        Vec3 lo, hi;
        renderer->meshBounds(mesh, lo, hi);
        if (nearBox(solid.pose, lo, hi, hit.from, to) && modelBlocks(*renderer, solid.model, mesh, solid.pose, hit.from, to, [](UiSurface::Part&) {})) return true;
    }

    struct Components {
        Components() = default;
        explicit Components(const ComponentRegistry& r) : transform(r, kTransformName), model(r, kModelName), serverOnly(r, kServerOnlyName), foliage(r, kFoliageName) {}
        ComponentHandle<Transform> transform;
        ComponentHandle<Model> model;
        ComponentHandle<ServerOnly> serverOnly;
        ComponentHandle<Foliage> foliage;
    };
    const Components& components = resolvedComponents<Components>(world.registry());
    if (components.model.id == kInvalidComponent || components.transform.id == kInvalidComponent) return false;
    const auto has = [&](ComponentId id, EntityId e) { return id != kInvalidComponent && world.has(id, e); };
    for (EntityId e : world.entitiesWith(components.model.id)) {
        const Model* model = static_cast<const Model*>(world.get(components.model.id, e));
        if (model->flags & kModelPointerPasses) continue;
        render::DeformedModel deformed;
        model = render::deformedModel(world, e, model, deformed);
        const auto* stored = static_cast<const Transform*>(world.get(components.transform.id, e));
        if (!stored || model->mesh == 0) continue;
        const render::MeshHandle mesh = renderer->meshFor(model->mesh);
        if (!drawable(*renderer, mesh)) continue;
        Transform pose = *stored;
        if (client) client->sampleTransform(e, pose);
        Vec3 lo, hi;
        renderer->meshBounds(mesh, lo, hi);
        SkinPose skin;
        const bool moved = deformed.found && deformed.mesh.vertices;
        const SkinPoseSource* source = moved ? nullptr : skinPoseSource();
        const bool posed = source && source->pose(world, e, skin);
        if (moved) lo = deformed.mesh.boundsMin, hi = deformed.mesh.boundsMax;
        if (posed) lo = skin.boundsMin, hi = skin.boundsMax;
        if (!nearBox(pose, lo, hi, hit.from, to)) continue;
        if (has(components.serverOnly.id, e) || has(components.foliage.id, e)) continue;  // (not drawn as a model)

        const bool blocks = modelBlocks(*renderer, *model, mesh, pose, hit.from, to, [&](UiSurface::Part& part) {
            if (moved) deformSurface(part, deformed.mesh.vertices, deformed.mesh.vertexCount);
            else if (posed && !part.mesh->skin.empty()) poseSurface(part, skin.matrices, skin.boneCount);
        });
        if (blocks) return true;
    }
    return false;
}

}  // namespace me::ui
