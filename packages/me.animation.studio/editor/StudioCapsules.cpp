// Animation Studio: hit capsules (me/animation/HitCapsules.h). Every bone has one made from the vertices it moves; the
// rig can replace it with capsules of its own, or leave a bone without. The Capsules tool draws them over the posed model:
// a click picks one, its handles move it (the middle), its ends and its side (the radius). Saving the rig bakes them into
// the skeletons of the models that use it, which is what the game's hit tests read.
#include <algorithm>
#include <cmath>

#include "CapsuleLines.h"
#include "StudioWindow.h"
#include "me/animation/AnimationSettings.h"
#include "me/animation/HitCapsules.h"
#include "me/editor/Colors.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Widgets.h"
#include "me/runtime/ProjectSettings.h"

namespace me::editor {
using namespace me::anim;

namespace {
constexpr float kHandleRadius = 9.0f;  // pixels

// How much larger the bone's space is drawn in the model: capsules are stored in the bone's space, shown in meters.
float scaleOf(const Mat34& m) { return std::max({std::sqrt(lengthSq(m.vector({1, 0, 0}))), std::sqrt(lengthSq(m.vector({0, 1, 0}))), std::sqrt(lengthSq(m.vector({0, 0, 1})))}); }

Vec3 nearestOnSegment(Vec3 p, Vec3 a, Vec3 b) {
    const Vec3 ab = b - a;
    const float len2 = lengthSq(ab);
    return a + ab * (len2 > 0.0f ? std::clamp(dot(p - a, ab) / len2, 0.0f, 1.0f) : 0.0f);
}
}  // namespace

float StudioWindow::capsuleMinRadius() const { return context_.projectSettings().get<AnimationSettings>().hitCapsuleMinRadius; }

// The capsules a bone has now, in its own space: the rig's, or the automatic one.
std::vector<BoneCapsule> StudioWindow::capsulesOf(int bone) const {
    std::vector<BoneCapsule> out;
    for (const BoneCapsule& c : hitCapsules(skeleton_, capsuleMinRadius()))
        if (c.bone == bone) out.push_back(c);
    return out;
}

// What a bone starts with when it gets a capsule of its own: the one it has, the one its box gives (however thin), or one
// along the bone.
std::vector<BoneCapsule> StudioWindow::startCapsules(int bone) const {
    if (std::vector<BoneCapsule> now = capsulesOf(bone); !now.empty()) return now;
    for (const BoneCapsule& c : boxCapsules(skeleton_, 0.0f))
        if (c.bone == bone && c.radius > 0.0f) return {c};
    Vec3 along;
    for (const Bone& b : skeleton_.bones)
        if (b.parent == bone && lengthSq(b.rest.translation) > lengthSq(along)) along = b.rest.translation;
    const float scale = static_cast<size_t>(bone) < modelPose_.size() ? std::max(scaleOf(modelPose_[static_cast<size_t>(bone)]), 1e-6f) : 1.0f;
    const float length = std::sqrt(lengthSq(along));
    return {{bone, along * 0.2f, along * 0.8f, std::max(length * 0.2f, 0.03f / scale)}};
}

void StudioWindow::applyCapsules(int bone, const std::vector<BoneCapsule>& capsules) {
    const auto write = [&](int b, const std::vector<BoneCapsule>& list) { rig_.setHitCapsules(skeleton_.bones[static_cast<size_t>(b)].name, list); };
    write(bone, capsules);
    if (const int partner = mirrorOf(bone); symmetry_ && partner != bone) {
        std::vector<BoneCapsule> other;
        for (const BoneCapsule& c : capsules) other.push_back(mirrorCapsule(skeleton_, c, partner));
        write(partner, other);
    }
    applyRigToSkeleton();
}

int StudioWindow::mirrorOf(int bone) const {
    const int partner = static_cast<size_t>(bone) < mirror_.size() ? mirror_[static_cast<size_t>(bone)] : bone;
    return partner >= 0 ? partner : bone;
}

void StudioWindow::removeCapsule() {
    if (!hasRig_ || selectedBone_ < 0) return;
    std::vector<BoneCapsule> list = capsulesOf(selectedBone_);
    if (list.empty()) return;
    if (rig_.capsulesOf(skeleton_.bones[static_cast<size_t>(selectedBone_)].name) == Rig::Capsules::Custom && list.size() > 1)
        list.erase(list.begin() + std::clamp(selectedCapsule_, 0, static_cast<int>(list.size()) - 1));
    else
        list = {{selectedBone_, {}, {}, 0.0f}};  // the last one: the bone has none
    selectedCapsule_ = 0;
    applyCapsules(selectedBone_, list);
    doc_.changed("Hit capsules");
}

// ============================================================================ inspector

void StudioWindow::drawCapsulePanel(int bone) {
    const std::string& name = skeleton_.bones[static_cast<size_t>(bone)].name;
    const Rig::Capsules mode = rig_.capsulesOf(name);
    const char* names[] = {tr("Automatic"), tr("Custom"), tr("None")};
    if (!ui::sectionHeader(tr("Hit capsules"), ui::Icon::Material, names[static_cast<int>(mode)], tool_ == Tool::Capsules, 0, false).open) return;
    std::vector<BoneCapsule> list = capsulesOf(bone);
    bool edited = false;
    if (ui::beginProperties("##capsuleMode")) {
        ui::propertyRow(tr("Shape"), tr("What shots and blades hit of this bone (Animation.RaycastBones). Automatic: a capsule around the vertices it moves."));
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##mode", names[static_cast<int>(mode)])) {
            for (int i = 0; i < 3; ++i) {
                const Rig::Capsules choice = static_cast<Rig::Capsules>(i);
                const bool off = choice == Rig::Capsules::Automatic && !rig_.autoHitCapsules;  // the rig switched them off
                if (!ImGui::Selectable(names[i], choice == mode, off ? ImGuiSelectableFlags_Disabled : 0) || choice == mode) continue;
                if (choice == Rig::Capsules::Automatic) list.clear();
                else if (choice == Rig::Capsules::Custom) list = startCapsules(bone);
                else list = {{bone, {}, {}, 0.0f}};
                selectedCapsule_ = 0;
                edited = true;
            }
            ImGui::EndCombo();
        }
        ui::endProperties();
    }
    if (mode == Rig::Capsules::Custom && !edited && static_cast<size_t>(bone) < modelPose_.size()) {
        const float scale = std::max(scaleOf(modelPose_[static_cast<size_t>(bone)]), 1e-6f);
        int remove = -1;
        for (size_t i = 0; i < list.size(); ++i) {
            BoneCapsule& c = list[i];
            ImGui::PushID(static_cast<int>(i));
            if (list.size() > 1) {
                if (ImGui::Selectable(trf("Capsule {}", i + 1).c_str(), selectedCapsule_ == static_cast<int>(i), 0, ImVec2(ImGui::GetContentRegionAvail().x - 70.0f, 0)))
                    selectedCapsule_ = static_cast<int>(i);
                ImGui::SameLine();
                if (ui::smallButton(tr("Remove"))) remove = static_cast<int>(i);
            }
            if (ui::beginProperties("##capsule")) {
                const auto point = [&](const char* label, const char* id, Vec3& p) {
                    ui::propertyRow(label, tr("One end of the capsule's middle line: meters in the bone's frame"));
                    float v[3] = {p.x * scale, p.y * scale, p.z * scale};
                    if (!ImGui::DragFloat3(id, v, 0.002f, 0.0f, 0.0f, "%.3f")) return;
                    p = Vec3{v[0], v[1], v[2]} * (1.0f / scale);
                    edited = true;
                };
                point(tr("From"), "##from", c.a);
                point(tr("To"), "##to", c.b);
                ui::propertyRow(tr("Radius"), tr("How thick it is (meters)"));
                float radius = c.radius * scale;
                if (ui::dragFloat("##radius", &radius, 0.001f, 0.001f, 1000.0f, "%.3f")) {
                    c.radius = std::max(radius, 0.001f) / scale;
                    edited = true;
                }
                ui::endProperties();
            }
            ImGui::PopID();
        }
        if (remove >= 0) {
            list.erase(list.begin() + remove);
            selectedCapsule_ = 0;
            edited = true;
        }
        if (ui::smallButton(tr("Add capsule"), tr("A bone may have several, for shapes one capsule does not fit"))) {
            BoneCapsule more = list[static_cast<size_t>(std::clamp(selectedCapsule_, 0, static_cast<int>(list.size()) - 1))];
            const Vec3 shift = Vec3{more.radius, 0, 0};
            more.a = more.a + shift, more.b = more.b + shift;
            list.push_back(more);
            selectedCapsule_ = static_cast<int>(list.size()) - 1;
            edited = true;
        }
    }
    if (edited) {
        applyCapsules(bone, list);
        doc_.changed("Hit capsules");
        return;
    }
    // one capsule for the bone and everything below it (a hand with its fingers)
    std::vector<int> below;
    std::vector<char> in(skeleton_.bones.size(), 0);
    in[static_cast<size_t>(bone)] = 1;
    for (size_t b = static_cast<size_t>(bone) + 1; b < in.size(); ++b)
        if (const int parent = skeleton_.bones[b].parent; parent >= 0 && in[static_cast<size_t>(parent)]) in[b] = 1, below.push_back(static_cast<int>(b));
    if (!below.empty() && ui::button(tr("Merge the bones below"), ui::Icon::Collapse, tr("One capsule around this bone and all bones below it, which get none (a hand with its fingers)"))) {
        if (BoneCapsule c; coverCapsule(skeleton_, bone, c)) {
            for (int b : below) applyCapsules(b, {{b, {}, {}, 0.0f}});
            selectedCapsule_ = 0;
            applyCapsules(bone, {c});
            doc_.changed("Merge hit capsules");
        }
    }
    if (const int partner = mirrorOf(bone); partner != bone && mode != Rig::Capsules::Automatic) {
        if (ui::button(tr("Copy to the other side"), ui::Icon::Link, tr("The same for the bone's partner, mirrored (Symmetry does it with every change)"))) {
            std::vector<BoneCapsule> other;
            if (mode == Rig::Capsules::None) other.push_back({partner, {}, {}, 0.0f});
            for (const BoneCapsule& c : list) other.push_back(mirrorCapsule(skeleton_, c, partner));
            rig_.setHitCapsules(skeleton_.bones[static_cast<size_t>(partner)].name, other);
            applyRigToSkeleton();
            doc_.changed("Hit capsules");
        }
    }
}

// ============================================================================ viewport

void StudioWindow::drawCapsules(ImDrawList* dl) {
    if (tool_ != Tool::Capsules || modelPose_.size() != skeleton_.bones.size()) return;
    placeCapsules(hitCapsules(skeleton_, capsuleMinRadius()), modelPose_, {}, {}, {1, 1, 1}, capsules_);
    if (!shownCapsule()) selectedCapsule_ = 0;  // another bone was selected, or an undo took it
    int own = 0;  // which of the selected bone's this is
    for (const PlacedCapsule& c : capsules_) {
        const bool custom = hasRig_ && rig_.capsulesOf(skeleton_.bones[static_cast<size_t>(c.bone)].name) == Rig::Capsules::Custom;
        const bool selected = c.bone == selectedBone_ && own++ == selectedCapsule_;
        const ImU32 color = selected ? ui::color(ui::Role::PictureMark) : ui::overlayColor(custom ? ui::Hue::Magenta : ui::Hue::Teal, c.bone == selectedBone_ ? 0.9f : 0.55f);
        capsuleLines(c.a, c.b, c.radius, [&](Vec3 a, Vec3 b) {
            ImVec2 from, to;
            if (preview_.project(a, from) && preview_.project(b, to)) dl->AddLine(from, to, color, selected ? 2.0f : 1.0f);
        });
        if (!selected || !hasRig_) continue;
        Vec3 handles[4];
        capsuleHandles(c, handles);
        for (int i = 0; i < 4; ++i) {
            ImVec2 p;
            if (!preview_.project(handles[i], p)) continue;
            const bool hot = capsuleDrag_ == i || (capsuleDrag_ < 0 && capsuleHandleAt(c, ImGui::GetIO().MousePos) == i);
            const ImU32 fill = ui::overlayColor(i == 3 ? ui::Hue::Lime : i == 2 ? ui::Hue::Yellow : ui::Hue::Magenta);
            dl->AddCircleFilled(p, hot ? 7.0f : 5.0f, fill);
            dl->AddCircle(p, hot ? 7.0f : 5.0f, ui::color(ui::Role::PictureMark), 16, 1.5f);
        }
    }
}

// Where a capsule's handles are: its ends, its middle, and its side as the camera sees it (the radius).
void StudioWindow::capsuleHandles(const PlacedCapsule& c, Vec3 (&out)[4]) const {
    const Vec3 middle = (c.a + c.b) * 0.5f, view = preview_.cameraPosition() - middle, along = c.b - c.a;
    Vec3 side = cross(along, view);
    if (lengthSq(side) < 1e-10f) side = cross(Vec3{0, 1, 0}, view);  // a ball, or looked at along its line
    if (lengthSq(side) < 1e-10f) side = {1, 0, 0};
    out[0] = c.a;
    out[1] = c.b;
    out[2] = middle;
    out[3] = middle + normalize(side) * c.radius;
    // a ball: the two ends and the middle are one point; pull the ends out to its surface to have something to grab
    if (lengthSq(along) < c.radius * c.radius * 0.01f) {
        const Vec3 up = normalize(cross(view, side));
        out[0] = middle - up * c.radius;
        out[1] = middle + up * c.radius;
    }
}

int StudioWindow::capsuleHandleAt(const PlacedCapsule& c, ImVec2 mouse) const {
    Vec3 handles[4];
    capsuleHandles(c, handles);
    int best = -1;
    float nearest = kHandleRadius * kHandleRadius;
    for (int i = 0; i < 4; ++i) {
        ImVec2 p;
        if (!preview_.project(handles[i], p)) continue;
        const float dx = p.x - mouse.x, dy = p.y - mouse.y;
        if (const float d = dx * dx + dy * dy; d < nearest) nearest = d, best = i;
    }
    return best;
}

const PlacedCapsule* StudioWindow::shownCapsule() const {
    int own = 0;
    for (const PlacedCapsule& c : capsules_)
        if (c.bone == selectedBone_ && own++ == selectedCapsule_) return &c;
    return nullptr;
}

// The mouse in the viewport while the Capsules tool is active.
void StudioWindow::capsuleTool() {
    const ImGuiIO& io = ImGui::GetIO();
    Vec3 origin, direction;
    if (capsuleDrag_ >= 0) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            capsuleDrag_ = -1;
            if (capsuleMoved_) doc_.changed("Hit capsules");
            return;
        }
        if (io.MouseDelta.x == 0.0f && io.MouseDelta.y == 0.0f) return;
        if (!capsuleMoved_ && !ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3.0f)) return;  // a click on a handle changes nothing
        const int bone = selectedBone_;
        if (bone < 0 || static_cast<size_t>(bone) >= modelPose_.size() || static_cast<size_t>(selectedCapsule_) >= capsuleStart_.size()) return;
        if (!preview_.ray(io.MousePos, origin, direction)) return;
        const float facing = dot(direction, dragPlaneNormal_);
        if (std::fabs(facing) < 1e-6f) return;
        const Vec3 hit = origin + direction * (dot(dragPlanePoint_ - origin, dragPlaneNormal_) / facing);
        const Mat34& m = modelPose_[static_cast<size_t>(bone)];
        const Mat34 toBone = inverse(m);
        std::vector<BoneCapsule> list = capsuleStart_;  // from where the drag began: no drift
        BoneCapsule& c = list[static_cast<size_t>(selectedCapsule_)];
        if (capsuleDrag_ == 3) {
            const Vec3 a = m.point(c.a), b = m.point(c.b), p = hit - dragOffset_;
            c.radius = std::max(std::sqrt(lengthSq(p - nearestOnSegment(p, a, b))), 0.001f) / std::max(scaleOf(m), 1e-6f);
        } else {
            const Vec3 moved = toBone.vector(hit - dragOffset_ - dragPlanePoint_);
            if (capsuleDrag_ != 1) c.a = c.a + moved;
            if (capsuleDrag_ != 0) c.b = c.b + moved;
        }
        capsuleMoved_ = true;
        applyCapsules(bone, list);
        return;
    }
    if (!preview_.hovered() || io.KeyAlt || !ImGui::IsMouseClicked(ImGuiMouseButton_Left) || !preview_.ray(io.MousePos, origin, direction)) return;
    if (const PlacedCapsule* shown = shownCapsule(); shown && hasRig_ && canPose()) {
        if (const int handle = capsuleHandleAt(*shown, io.MousePos); handle >= 0) {
            Vec3 handles[4];
            capsuleHandles(*shown, handles);
            capsuleDrag_ = handle;
            capsuleMoved_ = false;
            capsuleStart_ = capsulesOf(selectedBone_);  // an automatic one becomes the rig's own with the first move
            dragPlanePoint_ = handles[handle];
            dragPlaneNormal_ = normalize(preview_.cameraPosition() - dragPlanePoint_);
            const float facing = dot(direction, dragPlaneNormal_);
            dragOffset_ = std::fabs(facing) > 1e-6f ? origin + direction * (dot(dragPlanePoint_ - origin, dragPlaneNormal_) / facing) - dragPlanePoint_ : Vec3{};
            return;
        }
    }
    // the capsule under the mouse, else the joint
    CapsuleHit hit;
    selectedSet_ = -1;
    selectedCapsule_ = 0;
    if (raycastCapsules(capsules_, origin, direction, 1e6f, 0.0f, hit)) {
        selectedBone_ = hit.bone;
        for (int i = 0; i < hit.capsule; ++i)
            if (capsules_[static_cast<size_t>(i)].bone == hit.bone) ++selectedCapsule_;
    } else {
        selectedBone_ = pickBone(io.MousePos);
    }
}

}  // namespace me::editor
