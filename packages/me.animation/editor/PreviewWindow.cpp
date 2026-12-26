#include "PreviewWindow.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Undo.h"
#include "me/render/SceneRenderer.h"

namespace me::editor {
using namespace me::anim;
namespace fs = std::filesystem;

namespace {
double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// The bone whose position carries the motion: the shallowest with animated translation (else the first).
int motionBone(const Skeleton& s, const AnimationClip* clip) {
    int best = 0, bestDepth = 1 << 30;
    if (!clip) return 0;
    for (const AnimationTrack& t : clip->tracks) {
        if (t.translations.size() < 2) continue;
        const int b = s.findHash(t.boneHash);
        if (b < 0) continue;
        int depth = 0;
        for (int p = b; s.bones[static_cast<size_t>(p)].parent >= 0; p = s.bones[static_cast<size_t>(p)].parent) ++depth;
        if (depth < bestDepth) bestDepth = depth, best = b;
    }
    return best;
}
}  // namespace

PreviewWindow::PreviewWindow(EditorContext& context) : context_(context) {}

void PreviewWindow::show(uint64_t model, const PreviewMotion& motion) {
    model_ = model;
    skeleton_ = AnimationAssets::instance().skeleton(model);
    a_ = motion;
    time_ = 0.0f;
    playing_ = true;
    framed_ = false;
    bindMotions();
}

void PreviewWindow::bindMotions() {
    sa_.bind(a_, skeleton_);
    sb_.bind(b_, skeleton_);
}

std::vector<uint64_t> PreviewWindow::skinnedModels() {
    std::vector<std::pair<std::string, uint64_t>> list;
    for (const AssetInfo* info : context_.assets().all())
        if (info->type == AssetType::Model)
            if (auto s = AnimationAssets::instance().skeleton(info->id); s && !s->bones.empty()) list.emplace_back(info->relative, info->id);
    std::sort(list.begin(), list.end());
    std::vector<uint64_t> out;
    for (const auto& [name, id] : list) out.push_back(id);
    return out;
}

bool PreviewWindow::motionCombo(const char* id, PreviewMotion& motion) {
    bool changed = false;
    const std::string label = motion.valid() ? motion.label() : std::string(tr("(none)"));
    ImGui::SetNextItemWidth(220);
    if (!ImGui::BeginCombo(id, label.c_str())) return false;
    AssetDatabase& assets = context_.assets();
    auto clipsOfFile = [&](uint64_t file) {
        if (auto set = AnimationAssets::instance().clips(file, ClipLoad::Metadata))
            for (const AnimationClip& c : set->clips)
                if (ImGui::Selectable((c.name + "##" + AssetDatabase::idToString(file)).c_str(), motion.asset == file && motion.clip == c.name)) {
                    motion = {file, c.name};
                    changed = true;
                }
    };
    if (model_) {
        ImGui::SeparatorText(tr("This model"));
        clipsOfFile(model_);
    }
    std::vector<const AssetInfo*> files = assets.all();
    std::sort(files.begin(), files.end(), [](auto* a, auto* b) { return a->relative < b->relative; });
    ImGui::SeparatorText(tr("Clips and blend trees"));
    for (const AssetInfo* info : files) {
        if (info->type != AssetType::Animation || (info->path.extension() != ".clip" && info->path.extension() != ".blendtree")) continue;
        if (ImGui::Selectable(info->relative.c_str(), motion.asset == info->id)) {
            motion = {info->id, {}};
            changed = true;
        }
    }
    if (ImGui::BeginMenu(tr("Other models"))) {
        for (const AssetInfo* info : files)
            if (info->type == AssetType::Model && info->id != model_ && ImGui::BeginMenu(info->relative.c_str())) {
                clipsOfFile(info->id);
                ImGui::EndMenu();
            }
        ImGui::EndMenu();
    }
    if (ImGui::Selectable(tr("(none)"), !motion.valid())) motion = {}, changed = true;
    ImGui::EndCombo();
    return changed;
}

void PreviewWindow::drawToolbar() {
    UndoService::Ignore ignore;  // what is shown, not data
    ImGui::SetNextItemWidth(220);
    const std::string modelLabel = model_ ? context_.assets().displayName(model_) : std::string(tr("(pick a skinned model)"));
    if (ImGui::BeginCombo("##model", modelLabel.c_str())) {
        if (ImGui::IsWindowAppearing()) models_ = skinnedModels();
        for (uint64_t id : models_)
            if (ImGui::Selectable(context_.assets().find(id) ? context_.assets().find(id)->relative.c_str() : "?", id == model_)) {
                model_ = id;
                skeleton_ = AnimationAssets::instance().skeleton(id);
                framed_ = false;
                if (!a_.valid())
                    if (auto set = AnimationAssets::instance().clips(id, ClipLoad::Metadata); set && !set->clips.empty()) a_ = {id, set->clips.front().name};
                bindMotions();
            }
        ImGui::EndCombo();
    }
    // a model dropped from the Project panel
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
            AssetId id;
            std::memcpy(&id, p->Data, sizeof(id));
            if (auto s = AnimationAssets::instance().skeleton(id); s && !s->bones.empty()) {
                model_ = id;
                skeleton_ = s;
                framed_ = false;
                bindMotions();
            } else if (const AssetInfo* info = context_.assets().find(id); info && info->type == AssetType::Animation) {
                a_ = {id, {}};
                bindMotions();
            }
        }
        ImGui::EndDragDropTarget();
    }
    ImGui::SameLine();
    if (motionCombo("##a", a_)) bindMotions(), time_ = 0.0f;
    ImGui::SameLine();
    if (ImGui::Checkbox(tr("Compare"), &compare_)) bindMotions();
    if (compare_) {
        ImGui::SameLine();
        if (motionCombo("##b", b_)) bindMotions();
        ImGui::SameLine();
        int mode = sideBySide_ ? 0 : 1;
        const char* modes[] = {tr("side by side"), tr("overlaid")};
        ImGui::SetNextItemWidth(110);
        if (ImGui::Combo("##mode", &mode, modes, 2)) sideBySide_ = mode == 0;
    }
    // playback
    if (ui::iconButton("##play", playing_ ? ui::Icon::Pause : ui::Icon::Play, tr("Play / pause"))) playing_ = !playing_;
    ImGui::SameLine();
    const float length = std::max(sa_.length(), 1e-3f);
    if (ui::iconButton("##step", ui::Icon::Step, tr("A frame forward"))) playing_ = false, time_ = std::fmod(time_ + 1.0f / 30.0f, length);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220);
    float shown = std::fmod(time_, length);
    if (ImGui::SliderFloat("##time", &shown, 0.0f, length, "%.2f s")) time_ = shown, playing_ = false;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    ImGui::SliderFloat("##speed", &speed_, 0.0f, 3.0f, "x%.2f");
    ImGui::SameLine();
    ImGui::Checkbox(tr("Skeleton"), &skeletonShown_);
    ImGui::SameLine();
    ImGui::Checkbox(tr("Root path"), &trail_);
    ImGui::SameLine();
    ImGui::Checkbox(tr("Floor"), &preview_.ground);
    // blend tree parameters
    if (const BlendTree* tree = sa_.tree()) {
        float lo = 0, hi = 1, loY = -1, hiY = 1;
        for (const BlendMotion& m : tree->motions) {
            lo = std::min(lo, tree->type == BlendTreeType::Simple1D ? m.threshold : m.x);
            hi = std::max(hi, tree->type == BlendTreeType::Simple1D ? m.threshold : m.x);
            loY = std::min(loY, m.y), hiY = std::max(hiY, m.y);
        }
        bool moved = false;
        ImGui::SetNextItemWidth(200);
        moved |= ImGui::SliderFloat(tree->parameterX.c_str(), &a_.x, lo, hi, "%.2f");
        if (tree->type == BlendTreeType::Freeform2D) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(200);
            moved |= ImGui::SliderFloat(tree->parameterY.c_str(), &a_.y, loY, hiY, "%.2f");
        }
        if (moved) bindMotions();
        const std::vector<float>& w = sa_.weights();
        for (size_t i = 0; i < w.size() && i < tree->motions.size(); ++i) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s %.0f%%", tree->motions[i].clip.c_str(), w[i] * 100.0f);
        }
    }
}

void PreviewWindow::drawWindow(bool& open) {
    ImGui::SetNextWindowSize(ImVec2(760, 560), ImGuiCond_FirstUseEver);
    const std::string title = std::string(tr("Animation Preview")) + "###AnimationPreview";
    if (!ImGui::Begin(title.c_str(), &open)) {
        ImGui::End();
        return;
    }
    context_.undo().bindNone();  // a viewer: nothing here is edited
    if (!initTried_) {
        initTried_ = true;
        preview_.init(context_.renderer().device(), render::defaultAssetLoader(context_.assets()), "Animation preview");
    }
    drawToolbar();
    // time
    const double now = nowSeconds();
    const float dt = last_ < 0 ? 0.0f : static_cast<float>(std::min(now - last_, 0.1));
    last_ = now;
    if (playing_) time_ += dt * speed_;
    const float length = sa_.length();
    // the figures
    preview_.figures.clear();
    if (model_ && skeleton_) {
        PosePreview::Figure a;
        a.model = model_;
        a.skeleton = skeleton_;
        if (sa_.ready()) {
            sa_.sample(time_, a.pose);
            sa_.sampleShapes(time_, a.shapes);
        } else {
            a.pose.resize(skeleton_->bones.size());
            for (size_t i = 0; i < a.pose.size(); ++i) a.pose[i] = skeleton_->bones[i].rest;  // the rest pose
        }
        preview_.figures.push_back(std::move(a));
        if (compare_ && sb_.ready() && sideBySide_) {
            PosePreview::Figure b;
            b.model = model_;
            b.skeleton = skeleton_;
            b.tinted = true;
            const float lb = sb_.length();
            const float tb = length > 0 && lb > 0 ? time_ / length * lb : time_;  // in step: the same share of each
            sb_.sample(tb, b.pose);
            sb_.sampleShapes(tb, b.shapes);
            preview_.figures.push_back(std::move(b));
        }
        // the camera frames the model once (its bind pose bounds)
        if (!framed_ && !preview_.figures.front().pose.empty()) {
            std::vector<Mat34> model;
            localToModel(*skeleton_, preview_.figures.front().pose, model);
            Vec3 mn, mx;
            if (posedBounds(*skeleton_, model, mn, mx)) {
                const Vec3 size = mx - mn;
                preview_.frame((mn + mx) * 0.5f, std::max({size.x, size.y, size.z, 0.5f}) * 0.6f);
                framed_ = true;
            }
        }
        if (preview_.figures.size() == 2) {  // side by side: a model's width apart
            std::vector<Mat34> model;
            localToModel(*skeleton_, preview_.figures.front().pose, model);
            Vec3 mn, mx;
            const float gap = posedBounds(*skeleton_, model, mn, mx) ? std::max(mx.x - mn.x, 0.5f) * 1.4f : 1.0f;
            preview_.figures[0].offset = {-gap * 0.5f, 0, 0};
            preview_.figures[1].offset = {gap * 0.5f, 0, 0};
        }
    }
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    preview_.draw(ImVec2(avail.x, std::max(80.0f, avail.y - ImGui::GetTextLineHeightWithSpacing())));
    drawOverlays();
    // the clip's numbers
    if (const AnimationClip* c = sa_.clip()) {
        const float v = std::sqrt(c->rootVelocity.x * c->rootVelocity.x + c->rootVelocity.z * c->rootVelocity.z);
        ImGui::TextDisabled("%s %.2f s  |  %s %.2f m/s  |  %s %.2f ms", tr("length"), c->duration, tr("root speed (import)"), v, tr("render"), preview_.lastRenderMs());
    } else if (!model_) {
        ImGui::TextDisabled("%s", tr("Pick a skinned model (or drop one here) and a clip to play on it."));
    }
    ImGui::End();
}

void PreviewWindow::drawOverlays() {
    if (!model_ || !skeleton_ || preview_.figures.empty()) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const Skeleton& s = *skeleton_;
    auto drawSkeleton = [&](const PosePreview::Figure& f, ImU32 color) {
        std::vector<Mat34> model;
        localToModel(s, f.pose, model);
        for (size_t b = 0; b < s.bones.size(); ++b) {
            const int p = s.bones[b].parent;
            ImVec2 a, c;
            if (p >= 0 && preview_.project(model[static_cast<size_t>(p)].translation() + f.offset, a) && preview_.project(model[b].translation() + f.offset, c))
                dl->AddLine(a, c, color, 2.0f);
        }
    };
    if (skeletonShown_) drawSkeleton(preview_.figures.front(), ui::overlayColor(ui::Hue::Cyan, 0.9f));
    // compared, overlaid: the second motion as a see-through skeleton on the first
    if (compare_ && !sideBySide_ && sb_.ready()) {
        PosePreview::Figure b = preview_.figures.front();
        const float la = std::max(sa_.length(), 1e-3f), lb = sb_.length();
        sb_.sample(lb > 0 ? time_ / la * lb : time_, b.pose);
        drawSkeleton(b, ui::overlayColor(ui::Hue::Orange, 0.67f));
    }
    // the root's path over one cycle (where the motion bone goes) and its speed
    if (trail_ && sa_.ready()) {
        const int bone = motionBone(s, sa_.clip());
        const float length = std::max(sa_.length(), 1e-3f);
        std::vector<BoneTransform> pose;
        std::vector<Mat34> model;
        ImVec2 prev;
        Vec3 first, last;
        for (int i = 0; i <= 32; ++i) {
            sa_.sample(length * static_cast<float>(i) / 32.0f, pose);
            localToModel(s, pose, model);
            const Vec3 p = model[static_cast<size_t>(bone)].translation() + preview_.figures.front().offset;
            if (i == 0) first = p;
            last = p;
            ImVec2 sp;
            if (!preview_.project(p, sp)) continue;
            if (i > 0) dl->AddLine(prev, sp, ui::overlayColor(ui::Hue::Yellow, 0.86f), 2.0f);
            prev = sp;
        }
        const float dx = last.x - first.x, dz = last.z - first.z;
        ImVec2 at;
        if (preview_.project(last, at)) {
            char text[64];
            std::snprintf(text, sizeof(text), "%s %.2f m/s", tr("root"), std::sqrt(dx * dx + dz * dz) / length);
            dl->AddText(ImVec2(at.x + 6, at.y - 16), ui::overlayColor(ui::Hue::Yellow), text);
        }
    }
}

void PreviewWindow::renderOffscreen(rhi::CommandList& cmd, uint32_t frameIndex) { preview_.renderOffscreen(cmd, frameIndex); }

}  // namespace me::editor
