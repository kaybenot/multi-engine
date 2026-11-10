#pragma once
// Turning a World into draw items, and a third-person camera that follows the player.
// Used by the game client and by the editor (play mode, "control player").
#include <algorithm>
#include <cmath>
#include <vector>

#include "me/core/Input.h"
#include "me/core/Math.h"
#include "me/render/SceneRenderer.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/SkinnedPose.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

namespace me {
class ClientHost;
}

namespace me::render {

// Per-instance data of an entity: transform + model (tint, mesh). Entities without a Model
// are drawn as a grey cube.
inline DrawItem makeDrawItem(SceneRenderer& renderer, const Transform& t, const Model* model) {
    DrawItem item;
    SceneInstance& in = item.instance;
    in.position[0] = t.position.x;
    in.position[1] = t.position.y;
    in.position[2] = t.position.z;
    in.yaw = t.yaw;
    in.pitch = t.pitch;
    in.roll = t.roll;
    in.scale[0] = t.scale.x;
    in.scale[1] = t.scale.y;
    in.scale[2] = t.scale.z;
    if (model) {
        item.mesh = renderer.meshFor(model->mesh);
        item.material = renderer.materialFor(model->material);
        item.castShadows = (model->flags & kModelNoShadowCasting) == 0;
        item.layers = model->layers;
        for (int i = 0; i < 4; ++i) in.color[i] = static_cast<float>((model->tint >> (i * 8)) & 255) / 255.0f;
    } else {
        in.color[0] = in.color[1] = 0.62f;
        in.color[2] = 0.68f;
        in.color[3] = 1.0f;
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

// Adds the draw items of a model: one per part of its mesh (SubMesh), each with the material the
// importer made for it unless the Model has a material of its own (then every part uses that).
inline void appendModelItems(SceneRenderer& renderer, const DrawItem& item, const Model* model, std::vector<DrawItem>& out) {
    const std::vector<SubMesh>& parts = renderer.submeshes(item.mesh);
    if (parts.empty()) {
        out.push_back(item);
        return;
    }
    const bool own = model && model->material != 0;
    for (const SubMesh& part : parts) {
        DrawItem p = item;
        p.firstIndex = part.firstIndex;
        p.indexCount = part.indexCount;
        if (!own) p.material = part.material ? renderer.materialFor(part.material) : 0;
        out.push_back(p);
    }
}

// Every entity with a Transform. With a client, positions are interpolated (what the player sees).
// Entities with lights only (DirectionalLight / AmbientLight and no Model) are not drawn.
void collectDrawItems(const World& world, SceneRenderer& renderer, const ClientHost* client, std::vector<DrawItem>& out);

// True for entities that are only a light (any light component, no Model).
bool isLightOnly(const World& world, EntityId e, ComponentId modelId);

// Lights of a world: the first DirectionalLight is the main light (its Transform's rotation aims
// it: lights shine along the entity's forward axis, -Z), the first AmbientLight the ambient;
// point / spot / area lights and further directional lights go to out.lights. Missing main /
// ambient lights keep the defaults of SceneLighting. With a client, light positions are
// interpolated like everything else.
void collectLighting(const World& world, SceneLighting& out, const ClientHost* client = nullptr);

// The entity this client controls (owned by it, with a Transform), or kInvalidEntity.
EntityId findOwnEntity(const World& world, const ClientHost& client);

// Third-person camera orbiting a target. Hold the right mouse button to look around, the
// wheel zooms.
struct FollowCamera {
    Vec3 target{0, 0, 0};
    float yaw = 0.0f;     // 0 = looking towards -Z (same convention as InputState::cameraYaw)
    float pitch = -0.45f;
    float distance = 14.0f;
    float fovY = 1.0472f;

    void handleInput(const InputState& input) {
        if (input.mouseButtons & 2u) {
            yaw -= input.mouseDeltaX * 0.005f;
            pitch = std::clamp(pitch - input.mouseDeltaY * 0.005f, -1.4f, 0.2f);
        }
        if (input.wheel != 0) distance = std::clamp(distance * (input.wheel > 0 ? 0.88f : 1.0f / 0.88f), 3.0f, 80.0f);
    }
    // Smoothly follows the target (dt in seconds).
    void follow(Vec3 newTarget, float dt) {
        float k = 1.0f - std::exp(-dt * 12.0f);
        target = target + (newTarget - target) * k;
    }
    Vec3 forward() const { return {-std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)}; }
    Vec3 position() const { return target + Vec3{0, 1.5f, 0} - forward() * distance; }
    Mat4 view() const { return lookAt(position(), target + Vec3{0, 1.5f, 0}, {0, 1, 0}); }
    static constexpr float kNear = 0.1f;
    static constexpr float kFar = 2000.0f;
    Mat4 projection(float aspect) const { return perspective(fovY, aspect, kNear, kFar); }
    Mat4 viewProj(float aspect) const { return projection(aspect) * view(); }

    // The scene view of this camera (lighting is filled separately: collectLighting()).
    SceneView sceneView(float aspect) const {
        SceneView v;
        v.view = view();
        v.projection = projection(aspect);
        v.cameraPosition = position();
        v.fovY = fovY;
        v.nearPlane = kNear;
        v.farPlane = kFar;
        return v;
    }
};

}  // namespace me::render
