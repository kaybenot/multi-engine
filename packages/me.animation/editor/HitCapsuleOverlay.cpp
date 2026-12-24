#include "HitCapsuleOverlay.h"

#include <nlohmann/json.hpp>

#include "CapsuleLines.h"
#include "me/animation/AnimationClip.h"
#include "me/animation/AnimationSettings.h"
#include "me/animation/AnimationSystem.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/I18n.h"
#include "me/rendering/RenderComponents.h"
#include "me/runtime/PlaySession.h"
#include "me/runtime/ProjectSettings.h"

namespace me::editor {

using namespace me::anim;

namespace {
constexpr const char* kPackage = "me.animation";
constexpr const char* kSelected = "showHitCapsules";
constexpr const char* kAll = "showAllHitCapsules";
}  // namespace

bool HitCapsuleOverlay::setting(const char* key, bool fallback) const {
    const auto& s = context_.packageSettings(kPackage);
    return s.is_object() ? s.value(key, fallback) : fallback;
}

void HitCapsuleOverlay::drawMenu() {
    const auto item = [&](const char* label, const char* key, bool fallback, const char* tooltip) {
        bool on = setting(key, fallback);
        if (ImGui::MenuItem(label, nullptr, &on)) {
            context_.packageSettings(kPackage)[key] = on;
            context_.saveEditorSettings();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);
    };
    item(tr("Show hit capsules"), kSelected, true,
         tr("What Animation.RaycastBones hits of the selected character, bone by bone. Its rig can change them (Animation Studio)."));
    item(tr("Show all hit capsules"), kAll, false, tr("Of every character in the scene, selected or not."));
}

const HitCapsuleOverlay::Shape* HitCapsuleOverlay::shapeOf(uint64_t mesh) {
    auto skeleton = AnimationAssets::instance().skeleton(mesh);
    if (!skeleton || skeleton->bones.empty()) return nullptr;
    Shape& shape = shapes_[mesh];
    if (shape.skeleton != skeleton || shape.minRadius != minRadius_) {  // new, imported again, its rig saved
        shape.skeleton = std::move(skeleton);
        shape.minRadius = minRadius_;
        shape.capsules = hitCapsules(*shape.skeleton, minRadius_);
        std::vector<BoneTransform> local(shape.skeleton->bones.size());
        for (size_t b = 0; b < local.size(); ++b) local[b] = shape.skeleton->bones[b].rest;
        localToModel(*shape.skeleton, local, shape.rest);
    }
    return &shape;
}

bool HitCapsuleOverlay::place(const SceneOverlay& view, EntityId entity, uint64_t mesh) {
    World& world = *view.world;
    if (AnimationSystem* client = AnimationSystem::forWorld(world)) return client->hitCapsules(entity, placed_);
    if (view.playing) {
        // the server poses bones when asked: the capsules it would test a hit against now
        if (PlaySession* session = context_.playSession())
            for (const auto& instance : session->server().instances())
                if (&instance->world() == &world)
                    if (auto* server = instance->findSystem<AnimationServerSystem>()) return server->hitCapsules(entity, 0, placed_);
        return false;
    }
    const Shape* shape = shapeOf(mesh);
    if (!shape) return false;
    const auto* at = static_cast<const Transform*>(world.get(world.registry().idOf(kTransformName), entity));
    if (!at) return false;
    // the pose the Animation window shows on it, else the model at rest
    model_ = shape->rest;
    for (size_t b = 0; b < model_.size(); ++b)
        if (!PoseOverrides::instance().boneMatrix(world, entity, static_cast<int>(b), model_[b])) break;
    placeCapsules(shape->capsules, model_, at->position, at->rotation, at->scale, placed_);
    return true;
}

void HitCapsuleOverlay::draw(const SceneOverlay& view) {
    if (!view.world) return;
    const bool all = setting(kAll, false);
    if (!all && (!setting(kSelected, true) || view.selected == kInvalidEntity || !view.world->alive(view.selected))) return;
    const ComponentId modelId = view.world->registry().idOf(kModelName);
    if (modelId == kInvalidComponent) return;
    minRadius_ = context_.projectSettings().get<AnimationSettings>().hitCapsuleMinRadius;
    const auto drawEntity = [&](EntityId e) {
        const auto* model = static_cast<const Model*>(view.world->get(modelId, e));
        if (!model || !model->mesh || !place(view, e, model->mesh)) return;
        const ImU32 color = ui::overlayColor(ui::Hue::Magenta, e == view.selected ? 0.9f : 0.5f);
        for (const PlacedCapsule& c : placed_) capsuleLines(c.a, c.b, c.radius, [&](Vec3 a, Vec3 b) { view.line(a, b, color, e == view.selected ? 1.5f : 1.0f); });
    };
    if (all) {
        for (EntityId e : view.world->entitiesWith(modelId)) drawEntity(e);
    } else {
        drawEntity(view.selected);
    }
}

}  // namespace me::editor
