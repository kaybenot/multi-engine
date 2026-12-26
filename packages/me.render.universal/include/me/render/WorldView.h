#pragma once
// Turning a World into draw items, lights and the view of its camera entity.
// Used by the game client and by the editor (Scene and Game views).
#include <algorithm>
#include <cmath>
#include <vector>

#include "me/core/Math.h"
#include "me/render/RendererExtension.h"
#include "me/render/SceneRenderer.h"
#include "me/rendering/DeformedMesh.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/SkinnedPose.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me {
class ClientHost;
}

namespace me::render {

// Per-instance data of an entity: transform + model (tint, mesh). Only entities with a Model are drawn (an entity
// without one is nothing for the renderer; the editor shows it as an icon).
inline DrawItem makeDrawItem(SceneRenderer& renderer, const Transform& t, const Model* model) {
    DrawItem item;
    SceneInstance& in = item.instance;
    in.position[0] = t.position.x;
    in.position[1] = t.position.y;
    in.position[2] = t.position.z;
    item.positionRest = t.position.rest;
    toYawPitchRoll(t.rotation, in.yaw, in.pitch, in.roll);
    in.scale[0] = t.scale.x;
    in.scale[1] = t.scale.y;
    in.scale[2] = t.scale.z;
    if (model) {
        item.mesh = renderer.meshFor(model->mesh);
        item.material = renderer.materialFor(model->material);
        item.castShadows = (model->flags & kModelNoShadowCasting) == 0;
        item.layers = model->layers;
        in.tint = model->tint;
    }
    return item;
}

// Skinned models: this frame's pose of the entity (package me.animation), if anything poses it.
inline void applySkinPose(const World& world, EntityId e, DrawItem& item) {
    SkinPoseSource* source = skinPoseSource();
    SkinPose pose;
    if (!source || !source->pose(world, e, pose)) return;
    item.bones = pose.matrices;
    item.boneCount = pose.boneCount;
    item.boundsMin = pose.boundsMin;
    item.boundsMax = pose.boundsMax;
}

// Models with blend shapes (docs/design/blend-shapes.md): what the entity's component, its clips and the client's code make of
// them. Only for meshes that have some, and after the pose.
void applyBlendShapes(SceneRenderer& renderer, const World& world, EntityId e, DrawItem& item);

// Models whose vertices something else moves this frame (me/rendering/DeformedMesh.h: cloth, ropes): what to draw of them.
struct DeformedModel {
    DeformedMesh mesh;
    Model replaced;
    bool found = false;
};
// The model to draw: `model` itself, or `out.replaced` when the source gives another mesh in its place.
inline const Model* deformedModel(const World& world, EntityId e, const Model* model, DeformedModel& out) {
    const DeformedMeshSource* source = deformedMeshSource();
    out.found = source && model && source->deformed(world, e, out.mesh);
    if (!out.found || out.mesh.mesh == 0) return model;
    out.replaced = *model;
    out.replaced.mesh = out.mesh.mesh;
    return &out.replaced;
}
// The item's vertices: the deformed ones, or the entity's pose and blend shapes when it has none.
inline void applyDeformedOrPose(SceneRenderer& renderer, const World& world, EntityId e, const DeformedModel& d, DrawItem& item) {
    if (!d.found || !d.mesh.vertices) {
        applySkinPose(world, e, item);
        if (renderer.meshShapes(item.mesh)) applyBlendShapes(renderer, world, e, item);
        return;
    }
    item.vertices = d.mesh.vertices;
    item.vertexCount = d.mesh.vertexCount;
    item.boundsMin = d.mesh.boundsMin;
    item.boundsMax = d.mesh.boundsMax;
}

// Adds the draw items of a model: one per part of its mesh (SubMesh), each with the material the
// importer made for it when the Model has the built-in Default Lit (parts without one: the default lit
// material); any other material (and 0, the error material) is used for every part.
inline void appendModelItems(SceneRenderer& renderer, const DrawItem& item, const Model* model, std::vector<DrawItem>& out) {
    const std::vector<SubMesh>& parts = renderer.submeshes(item.mesh);
    if (parts.empty()) {
        out.push_back(item);
        return;
    }
    const bool own = model && model->material != static_cast<uint64_t>(BuiltinMaterial::DefaultLit);
    for (const SubMesh& part : parts) {
        DrawItem p = item;
        p.firstIndex = part.firstIndex;
        p.indexCount = part.indexCount;
        if (!own) p.material = part.material ? renderer.materialFor(part.material) : 0;
        out.push_back(p);
    }
}

// A Model drawn with the error material or as the error mesh (its material or mesh is missing or broken): one
// warning in the log per entity and reason (the entity's name and why), never one per frame.
void reportModelProblems(const World& world, EntityId e, const Model& model, const DrawItem& item, SceneRenderer& renderer);

// Every entity with a Transform and a Model (a Model without a mesh draws nothing), and Foliage. With a
// client, positions are interpolated (what the player sees). Entities without a Model (sounds, effects, lights,
// cameras, colliders, markers) and ServerOnly entities are not drawn.
void collectDrawItems(const World& world, SceneRenderer& renderer, const ClientHost* client, std::vector<DrawItem>& out);

// What packages add to the objects of a world near these cameras (ExtensionType::items: the trees of me.vegetation).
void collectExtensionItems(const World& world, SceneRenderer& renderer, const std::vector<ItemView>& views, std::vector<DrawItem>& out);
// After every item is there: the light baked for them (ExtensionType::light). The same views.
void lightDrawItems(const World& world, SceneRenderer& renderer, const std::vector<ItemView>& views, std::vector<DrawItem>& items);
ItemView itemView(const SceneView& view);

// What the pose source needs to know of a view (package me.animation poses models outside every view less often):
// `camera` the Camera entity it is of, none for a free one.
SkinPoseView skinPoseView(const SceneView& view, EntityId camera = kInvalidEntity);

// What a bake of the light does with an entity (its Static marker, Model and LightBaking component).
LightBakingRole lightBakingOf(const World& world, EntityId e);

// True for entities that are only a light (any light component, no Model).
bool isLightOnly(const World& world, EntityId e, ComponentId modelId);
// True for entities that are only a camera (a Camera, no Model).
bool isCameraOnly(const World& world, EntityId e, ComponentId modelId);

// Lights of a world: the first DirectionalLight is the main light (its Transform's rotation aims
// it: lights shine along the entity's forward axis, -Z), the first AmbientLight the ambient;
// point / spot / area lights and further directional lights go to out.lights. Missing main /
// ambient lights keep the defaults of SceneLighting. With a client, light positions are
// interpolated like everything else.
void collectLighting(const World& world, SceneLighting& out, const ClientHost* client = nullptr);

// Exposure, post-processing, sky, fog and clouds for a camera: the project's default volume
// profile (0 = built-in defaults), then every Volume whose layers match the camera's
// volumeLayers and that reaches `position` (the camera's volumeTrigger entity when it has one),
// lowest priority first. camera may be kInvalidEntity (the editor's Scene view: every layer).
void collectEnvironment(const World& world, EntityId camera, Vec3 position, uint64_t defaultProfile, EnvironmentSettings& out,
                        const ClientHost* client = nullptr);

// The camera that draws: an entity with a Camera and a Transform, the highest priority first
// (ties: the lowest id). Cameras that draw into a render texture (Camera::targetTexture) are never it.
// kInvalidEntity when the world has no camera.
EntityId findActiveCamera(const World& world);

// Every camera of a world and where it draws this frame (Camera::targetTexture, Camera::viewport*).
struct CameraPlan {
    // Cameras that draw into render textures, lower priority first: drawn before the screen, so the screen (and a
    // camera that sees another one's texture, later in the list) shows this frame's picture. Two cameras with the
    // same texture: the later one's picture stays.
    std::vector<EntityId> textures;
    // The highest-priority camera whose viewport is the whole screen (kInvalidEntity: none, the screen starts black).
    EntityId screen = kInvalidEntity;
    // Cameras with a smaller viewport, drawn over it, lower priority first (split screen, picture in picture).
    std::vector<EntityId> overlays;
    bool empty() const { return textures.empty() && screen == kInvalidEntity && overlays.empty(); }
    // Something is drawn on the screen.
    bool showsScreen() const { return screen != kInvalidEntity || !overlays.empty(); }
};
void planCameras(const World& world, CameraPlan& out);

// The pixels of a viewport in a picture of width x height (rounded to whole pixels, inside the picture). Empty
// (0 x 0) only for an empty viewport.
struct PixelRect {
    uint32_t x = 0, y = 0, width = 0, height = 0;
    bool operator==(const PixelRect&) const = default;
};
PixelRect viewportPixels(const CameraViewport& viewport, uint32_t width, uint32_t height);

// What a camera sees (aspect = width / height): view and projection from its Transform (looking
// along -Z) and its Camera settings, its background, no editor grid. Lighting is filled
// separately (collectLighting()).
SceneView cameraView(const Transform& transform, const Camera& camera, float aspect);
// The same for a camera entity; false if it is not one. With a client, the camera's Transform is
// what the client shows (interpolated when the camera is a replicated entity).
bool cameraView(const World& world, EntityId camera, float aspect, SceneView& out, const ClientHost* client = nullptr);

// When a game's picture jumps (SceneView::cut): another client or session, a map change, the map's
// first state arriving, the camera appearing; and for a few frames after, while the new map settles
// (sky, streaming). Call once per rendered frame of a view.
class ViewCuts {
public:
    bool update(const ClientHost* client, bool hasCamera);

private:
    const ClientHost* client_ = nullptr;
    uint32_t epoch_ = ~0u;
    bool ready_ = false, camera_ = false;
    int frames_ = 0;
};

}  // namespace me::render
