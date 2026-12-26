#include "InspectorPreview.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "PreviewWindow.h"
#include "me/animation/ClipSource.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"

namespace me::editor {
using namespace me::anim;

namespace {
double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
constexpr const char* kPackage = "me.animation";
}  // namespace

InspectorPreview::InspectorPreview(EditorContext& context) : context_(context) {}

void InspectorPreview::ensureInit() {
    if (initTried_) return;
    initTried_ = true;
    preview_.init(context_.renderer().device(), render::defaultAssetLoader(context_.assets()), "Inspector animation preview");
}

void InspectorPreview::play(uint64_t model, const PreviewMotion& motion, bool advance) {
    if (model != model_) {
        model_ = model;
        skeleton_ = AnimationAssets::instance().skeleton(model);
        if (skeleton_ && skeleton_->bones.empty()) skeleton_.reset();
        sampler_.bind(motion_, skeleton_);
        if (skeleton_) {  // the camera on the model's rest pose
            std::vector<BoneTransform> rest(skeleton_->bones.size());
            for (size_t i = 0; i < rest.size(); ++i) rest[i] = skeleton_->bones[i].rest;
            std::vector<Mat34> m;
            localToModel(*skeleton_, rest, m);
            Vec3 mn, mx;
            if (posedBounds(*skeleton_, m, mn, mx)) {
                const Vec3 size = mx - mn;
                preview_.frame((mn + mx) * 0.5f, std::max({size.x, size.y, size.z, 0.5f}) * 0.6f);
            }
        }
    }
    if (motion.asset != motion_.asset || motion.clip != motion_.clip || motion.x != motion_.x || motion.y != motion_.y) {
        const bool other = motion.asset != motion_.asset || motion.clip != motion_.clip;
        motion_ = motion;
        sampler_.bind(motion_, skeleton_);
        if (other) time_ = 0.0f;
    }
    const double now = nowSeconds();
    const float dt = last_ < 0 ? 0.0f : static_cast<float>(std::min(now - last_, 0.1));
    last_ = now;
    if (advance) time_ += dt;  // nothing under the mouse: paused
    preview_.figures.clear();
    if (!skeleton_) return;
    PosePreview::Figure f;
    f.model = model_;
    f.skeleton = skeleton_;
    if (sampler_.ready()) {
        sampler_.sample(time_, f.pose);
        sampler_.sampleShapes(time_, f.shapes);
    } else {
        f.pose.resize(skeleton_->bones.size());
        for (size_t i = 0; i < f.pose.size(); ++i) f.pose[i] = skeleton_->bones[i].rest;
    }
    preview_.figures.push_back(std::move(f));
}

void InspectorPreview::drawImage() {
    const float w = std::max(120.0f, ImGui::GetContentRegionAvail().x);
    preview_.draw(ImVec2(w, std::min(w * 0.75f, 260.0f)));
}

uint64_t InspectorPreview::pickModel() {
    nlohmann::json& settings = context_.packageSettings(kPackage);
    uint64_t model = AssetDatabase::idFromString(settings.value("previewModel", std::string()));
    const std::string label = model ? context_.assets().displayName(model) : std::string(tr("(pick a skinned model)"));
    UndoService::Ignore ignore;  // a preference of the preview, not the file
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##previewModel", label.c_str())) {
        std::vector<const AssetInfo*> models;
        for (const AssetInfo* info : context_.assets().all())
            if (info->type == AssetType::Model) models.push_back(info);
        std::sort(models.begin(), models.end(), [](auto* a, auto* b) { return a->relative < b->relative; });
        for (const AssetInfo* info : models) {
            auto s = AnimationAssets::instance().skeleton(info->id);
            if (!s || s->bones.empty()) continue;
            if (ImGui::Selectable(info->relative.c_str(), info->id == model)) {
                model = info->id;
                settings["previewModel"] = AssetDatabase::idToString(model);
                context_.saveEditorSettings();
            }
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The skinned model clips are previewed on"));
    return model;
}

void InspectorPreview::drawModel(const AssetInfo& model, PreviewWindow& openIn, bool& previewOpen) {
    auto set = AnimationAssets::instance().clips(model.id, ClipLoad::Metadata);
    auto skeleton = AnimationAssets::instance().skeleton(model.id);
    if (!set || set->clips.empty() || !skeleton || skeleton->bones.empty()) return;
    ensureInit();
    ImGui::SeparatorText(tr("Animation preview"));
    // the clip under the mouse plays
    int hovered = -1;
    for (size_t i = 0; i < set->clips.size(); ++i) {
        const AnimationClip& c = set->clips[i];
        ImGui::PushID(static_cast<int>(i));
        const bool current = motion_.asset == model.id && motion_.clip == c.name;
        ImGui::Selectable(c.name.c_str(), current);
        if (ImGui::IsItemHovered()) hovered = static_cast<int>(i);
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            openIn.show(model.id, {model.id, c.name});
            previewOpen = true;
            context_.focusWindow("AnimationPreview");
        }
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 50);
        ImGui::TextDisabled("%.2f s", c.duration);
        ImGui::PopID();
    }
    const PreviewMotion motion = hovered >= 0 ? PreviewMotion{model.id, set->clips[static_cast<size_t>(hovered)].name}
                                              : (motion_.asset == model.id ? motion_ : PreviewMotion{model.id, set->clips.front().name});
    play(model.id, motion, hovered >= 0);
    drawImage();
    ui::hint(tr("The clip under the mouse plays. Double-click: Animation Preview window."));
}

void InspectorPreview::drawMotion(const AssetInfo& asset, float x, float y, PreviewWindow& openIn, bool& previewOpen) {
    ensureInit();
    ImGui::SeparatorText(tr("Animation preview"));
    const uint64_t model = pickModel();
    if (!model) {
        ui::hint(tr("Pick a skinned model to see this animation on it."));
        return;
    }
    PreviewMotion motion{asset.id, {}};
    motion.x = x;
    motion.y = y;

    play(model, motion, true);  // one motion: it plays
    drawImage();
    if (ui::button(tr("Open in Preview"))) {
        openIn.show(model, motion);
        previewOpen = true;
        context_.focusWindow("AnimationPreview");
    }
}

}  // namespace me::editor
