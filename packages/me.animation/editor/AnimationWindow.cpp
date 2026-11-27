#include "AnimationWindow.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#include <ImGuizmo.h>
#include <nlohmann/json.hpp>

#include "ClipTool.h"
#include "me/animation/AnimationComponents.h"
#include "me/animation/AnimationSystem.h"
#include "me/assets/AssetDatabase.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Undo.h"
#include "me/rendering/RenderComponents.h"
#include "me/replication/ClientHost.h"
#include "me/replication/MapInstance.h"
#include "me/runtime/PlaySession.h"
#include "me/world/Builtins.h"

namespace me::editor {
namespace fs = std::filesystem;
using namespace me::anim;
using nlohmann::json;

namespace {

constexpr float kRowHeight = 20.0f;
constexpr float kRulerHeight = 24.0f;
constexpr float kLaneHeight = 18.0f;
constexpr float kSideWidth = 270.0f;
constexpr float kKeyRadius = 5.0f;

// The curves of a track: x, y, z, w.
ImU32 curveColor(int curve) {
    static const ui::Hue kHues[] = {ui::Hue::Red, ui::Hue::Green, ui::Hue::Blue, ui::Hue::Gray};
    return ui::hueColor(kHues[std::clamp(curve, 0, 3)]);
}
const char* const kAxisNames[] = {"x", "y", "z", "w"};

double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

fs::path uniqueFile(const fs::path& folder, const std::string& stem, const std::string& extension) {
    std::error_code ec;
    fs::path p = folder / pathFromUtf8(stem + extension);
    for (int i = 2; fs::exists(p, ec); ++i) p = folder / pathFromUtf8(stem + " " + std::to_string(i) + extension);
    return p;
}

void diamond(ImDrawList* dl, ImVec2 c, float r, ImU32 fill, ImU32 border) {
    const ImVec2 pts[4] = {{c.x, c.y - r}, {c.x + r, c.y}, {c.x, c.y + r}, {c.x - r, c.y}};
    dl->AddConvexPolyFilled(pts, 4, fill);
    dl->AddQuad(pts[0], pts[1], pts[2], pts[3], border, 1.0f);
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

Mat4 toMat4(const Mat34& a) {
    Mat4 m = Mat4::identity();
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c) m.m[c][r] = a.m[r][c];
    return m;
}

Mat34 toMat34(const Mat4& a) {
    Mat34 m;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c) m.m[r][c] = a.m[c][r];
    return m;
}

// The values a track's curves have at a time (Euler degrees for rotations).
void trackValues(const SourceTrack& t, float time, float* out) {
    for (size_t c = 0; c < t.curves.size() && c < 4; ++c) out[c] = t.curves[c].empty() ? (t.isBone() && t.channel == BoneChannel::Scale ? 1.0f : 0.0f) : t.curves[c].evaluate(time);
}

}  // namespace

// ============================================================================ document

AnimationWindow::AnimationWindow(EditorContext& context) : context_(context), preview_(context) {
    doc_.bind({
        .snapshot = [this] { return clip_.toJson(); },
        .restore =
            [this](const json& j) {
                ClipSource::fromJson(j, clip_);
                selection_.clear();
                selectedEvent_ = selectedMarker_ = -1;
                rowsDirty_ = true;
                preview_.setClip(clip_);
            },
        .save =
            [this](std::string* error) {
                if (!writeClipSource(path_, clip_, error)) return false;
                context_.refreshAssets();  // compiles it: playing worlds pick it up
                return true;
            },
    });
}

AnimationWindow::~AnimationWindow() { preview_.end(); }

void AnimationWindow::open(const fs::path& file) {
    if (file == path_ && loaded_) return;
    doc_.guard([this, file] { load(file); });
}

void AnimationWindow::load(const fs::path& file) {
    path_ = file;
    std::string error;
    loaded_ = readClipSource(path_, clip_, &error);
    error_ = error;
    selection_.clear();
    selectedTracks_.clear();
    selectedEvent_ = selectedMarker_ = -1;
    pins_.clear();
    rowsDirty_ = true;
    fitCurves_ = true;
    time_ = std::clamp(time_, 0.0f, loaded_ ? clip_.length : 0.0f);
    loopEnd_ = -1.0f;
    if (loaded_) preview_.setClip(clip_);
    doc_.opened();
}

void AnimationWindow::reloadIfShowing(const fs::path& file) {
    if (!path_.empty() && file == path_ && !doc_.dirty()) load(file);  // changed by a tool; unsaved edits win
}

void AnimationWindow::changed(const char* step) {
    doc_.changed(tr(step));
    rowsDirty_ = true;
    preview_.setClip(clip_);
}

void AnimationWindow::onPlayStarted() {
    preview_.end();
    playing_ = false;
}

void AnimationWindow::onPlayStopped() {}

bool AnimationWindow::previewNow(EntityId entity, const fs::path& clip, float time, json& values, std::string* error) {
    if (path_ != clip || !loaded_) load(clip);
    if (!loaded_) {
        if (error) *error = error_;
        return false;
    }
    root_ = entity;
    previewInScene_ = true;
    time_ = std::clamp(time, 0.0f, clip_.length);
    playing_ = false;
    updatePreview();
    World& world = context_.editWorld();
    values = json::array();
    const auto& slots = preview_.properties().slots();
    const auto& infos = preview_.properties().slotInfo();
    for (size_t i = 0; i < slots.size(); ++i) {
        if (!slots[i].active) continue;
        const uint8_t* p = const_cast<EntityProperties&>(preview_.properties()).fieldMemory(world, i);
        if (!p) continue;
        json v = json::array();
        if (steppedType(slots[i].type)) {
            uint64_t raw = 0;
            std::memcpy(&raw, p, slots[i].size);
            v.push_back(raw);
        } else {
            float f[4] = {};
            std::memcpy(f, p, size_t{floatsOf(slots[i].type)} * 4);
            for (uint32_t c = 0; c < floatsOf(slots[i].type); ++c) v.push_back(f[c]);
        }
        values.push_back({{"target", targetToString(infos[i].target)}, {"component", infos[i].component}, {"field", infos[i].field}, {"value", v}});
    }
    return true;
}

void AnimationWindow::stopPreview() {
    preview_.end();
    playing_ = false;
    previewInScene_ = false;  // stays off until turned on (the toolbar's eye, or a tool)
}

void AnimationWindow::onSceneSaved() {}

EntityId AnimationWindow::target() const {
    const World& world = const_cast<EditorContext&>(context_).editWorld();
    const EntityId e = context_.selectedEntity();
    return e != kInvalidEntity && world.alive(e) ? e : kInvalidEntity;
}

std::vector<fs::path> AnimationWindow::clipsOfTarget() const {
    std::vector<fs::path> out;
    if (root_ == kInvalidEntity) return out;
    EditorContext& context = const_cast<EditorContext&>(context_);
    const World& world = context.editWorld();
    const AssetDatabase& assets = context.assets();
    auto add = [&](uint64_t id) {
        const AssetInfo* info = id ? assets.find(id) : nullptr;
        if (info && info->path.extension() == ".clip" && std::find(out.begin(), out.end(), info->path) == out.end()) out.push_back(info->path);
    };
    auto addTree = [&](uint64_t id) {
        if (auto tree = AnimationAssets::instance().blendTree(id))
            for (const BlendMotion& m : tree->motions) add(m.model);
    };
    if (const auto* p = static_cast<const AnimationPlayer*>(world.get(world.registry().idOf(kAnimationPlayerName), root_))) {
        add(p->clips);
        addTree(p->clips);
    }
    if (const auto* a = static_cast<const Animator*>(world.get(world.registry().idOf(kAnimatorName), root_)))
        if (auto c = AnimationAssets::instance().controller(a->controller))
            for (const AnimatorStateDef& s : c->states) {
                add(s.motion);
                addTree(s.motion);
            }
    return out;
}

// ============================================================================ the window

void AnimationWindow::drawWindow(bool& open) {
    ImGui::SetNextWindowSize(ImVec2(1150, 430), ImGuiCond_FirstUseEver);
    visible_ = ImGui::Begin(doc_.title(tr("Animation"), "Animation").c_str(), &open);
    if (visible_) {
        if (loaded_ && context_.playSession() == nullptr) doc_.handleShortcuts();  // the clip's undo, Ctrl+S
        else context_.undo().bindNone();  // no clip / play mode: nothing here is edited
        draw();
    }
    ImGui::End();
    if (!open && doc_.dirty()) {  // closing with unsaved changes: ask first (the window stays meanwhile)
        open = true;
        doc_.guard([&open] { open = false; });
    }
    doc_.endFrame();
    doc_.drawGuard();
    if (!open || !visible_) {  // the scene shows its own values again
        preview_.end();
        playing_ = false;
    }
}

void AnimationWindow::draw() {
    playMode_ = context_.playSession() != nullptr;
    if (playMode_) {
        drawPlayMode();
        return;
    }
    EntityId selected = target();
    // a part of the tree the open clip plays on (a door's lamp): the window stays on the root, so the part's fields
    // recorded in the Inspector become tracks of this clip
    if (selected != root_ && selected != kInvalidEntity && root_ != kInvalidEntity && loaded_ && context_.editWorld().alive(root_)) {
        const std::vector<EntityId> tree = entityTree(context_.editWorld(), root_);
        if (std::find(tree.begin(), tree.end(), selected) != tree.end()) selected = root_;
    }
    if (selected != root_) {
        root_ = selected;
        rowsDirty_ = true;
        selectedBone_ = -1;
        pins_.clear();
        // a target with its own clip: open it when no clip is open yet
        if (root_ != kInvalidEntity && !loaded_) {
            const auto clips = clipsOfTarget();
            if (!clips.empty()) load(clips.front());
        }
    }
    drawToolbar();
    if (!loaded_) {
        if (!error_.empty()) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", error_.c_str());
        ui::emptyState(tr("No clip"),
                       root_ == kInvalidEntity ? tr("Select an entity in the scene and press New Clip, or double-click a .clip file in the Project panel.")
                                               : tr("Press New Clip to make one for the selected entity, or pick one of its clips above."),
                       ui::Icon::Animation);
        return;
    }
    advance();
    updatePreview();
    handleKeyboard();
    const float height = ImGui::GetContentRegionAvail().y;
    ImGui::BeginChild("##main", ImVec2(ImGui::GetContentRegionAvail().x - kSideWidth, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    drawTimeline(height);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##side", ImVec2(0, height), ImGuiChildFlags_Borders);
    drawSidePanel();
    ImGui::EndChild();
}

void AnimationWindow::advance() {
    const double now = nowSeconds();
    const float dt = lastFrame_ < 0.0 ? 0.0f : static_cast<float>(std::min(now - lastFrame_, 0.1));
    lastFrame_ = now;
    if (!playing_) return;
    const float end = loopEnd_ > 0.0f ? std::min(loopEnd_, clip_.length) : clip_.length;
    const float start = std::clamp(loopStart_, 0.0f, end);
    time_ += dt * speed_;
    if (time_ > end) {
        if (loopPreview_) time_ = start + std::fmod(time_ - start, std::max(end - start, 1e-3f));
        else time_ = end, playing_ = false;
    }
    if (time_ < start && speed_ < 0) time_ = loopPreview_ ? end : start;
}

void AnimationWindow::updatePreview() {
    if (root_ == kInvalidEntity || !previewInScene_) {
        preview_.end();
        shots_.clear();
        return;
    }
    preview_.begin(root_);
    preview_.setRecording(recording_);
    preview_.show(time_);
    if (recording_) {
        applyRecordedEdits();
        recordUntracked();
    } else {
        shots_.clear();
    }
}

void AnimationWindow::recordUntracked() {
    World& world = context_.editWorld();
    const ComponentRegistry& reg = world.registry();
    std::vector<FieldShot> now;
    for (EntityId e : entityTree(world, root_)) {
        const auto* list = world.componentsOf(e);
        if (!list) continue;
        for (ComponentId c : *list) {
            const ComponentDesc& desc = reg.get(c);
            if (!animatableComponent(desc.name)) continue;
            const auto* data = static_cast<const uint8_t*>(world.get(c, e));
            for (const FieldDesc& f : desc.fields) {
                PropertyType type;
                if (!animatableField(desc.name, f, type)) continue;
                FieldShot s;
                s.entity = e;
                s.component = desc.name;
                s.field = f.name;
                s.type = type;
                s.size = std::min<uint32_t>(f.size, 16);
                std::memcpy(s.bytes, data + f.offset, s.size);
                now.push_back(std::move(s));
            }
        }
    }
    if (shotsRoot_ == root_) {
        bool any = false;
        for (const FieldShot& s : now) {
            auto before = std::find_if(shots_.begin(), shots_.end(), [&](const FieldShot& o) {
                return o.entity == s.entity && o.component == s.component && o.field == s.field;
            });
            if (before == shots_.end() || std::memcmp(before->bytes, s.bytes, s.size) == 0) continue;
            // a field without a track changed: it gets one, keyed with the new value; the scene keeps the old one
            uint64_t target = 0;  // the part's AnimationTarget (0: the root, or a part without one yet: no track has it)
            if (s.entity != root_)
                if (const auto* t = static_cast<const AnimationTarget*>(world.get(reg.idOf(kAnimationTargetName), s.entity))) target = t->id;
            bool tracked = false;
            if (s.entity == root_ || target != 0)
                for (const SourceTrack& t : clip_.tracks)
                    tracked = tracked || (!t.isBone() && t.target == target && t.component == s.component && t.field == s.field);
            if (tracked) continue;  // the preview reports edits of tracked fields
            const int index = addFieldTrack(s.entity, s.component, s.field, -1, s.type);
            const uint64_t id = clip_.tracks[static_cast<size_t>(index)].target;
            preview_.setClip(clip_);
            preview_.show(time_);
            preview_.setOriginalFor(id, s.component, s.field, -1, before->bytes);
            any = true;
        }
        if (any) changed("Record");
    }
    shots_ = std::move(now);
    shotsRoot_ = root_;
}

void AnimationWindow::applyRecordedEdits() {
    const std::vector<ClipPreview::Edit> edits = preview_.takeEdits();
    if (edits.empty()) return;
    for (const ClipPreview::Edit& e : edits) {
        const int t = clip_.findField(e.target, e.component, e.field, e.axis);
        if (t < 0 || clip_.tracks[static_cast<size_t>(t)].locked) continue;
        SourceTrack& track = clip_.tracks[static_cast<size_t>(t)];
        if (e.type == PropertyType::Quat && track.rotation == RotationMode::Euler) {
            float near[3];
            trackValues(track, time_, near);
            const Vec3 euler = quatToEuler(Quat{e.value[0], e.value[1], e.value[2], e.value[3]}, {near[0], near[1], near[2]});
            const float v[3] = {euler.x, euler.y, euler.z};
            setKeyAtTime(t, v, 3);
        } else if (steppedType(e.type)) {
            float v = 0.0f;
            if (e.type == PropertyType::Int) v = static_cast<float>(static_cast<int64_t>(e.raw));
            else if (e.type != PropertyType::Asset) v = static_cast<float>(e.raw);
            setKeyAtTime(t, &v, 1, e.raw);
        } else {
            setKeyAtTime(t, e.value, floatsOf(e.type));
        }
    }
    changed("Record");
}

void AnimationWindow::setKeyAtTime(int t, const float* values, uint32_t count, uint64_t raw) {
    SourceTrack& track = clip_.tracks[static_cast<size_t>(t)];
    const float frame = 1.0f / std::max(clip_.sampleRate, 1.0f);
    for (uint32_t c = 0; c < count && c < track.curves.size(); ++c) {
        Curve& curve = track.curves[c];
        const int k = curve.setKey(time_, values[c], frame * 0.25f);
        if (!track.isBone() && track.type == PropertyType::Asset) curve.keys[static_cast<size_t>(k)].asset = raw;
        if (!track.isBone() && steppedType(track.type)) curve.keys[static_cast<size_t>(k)].interpolation = Interpolation::Constant;
    }
    if (time_ > clip_.length) clip_.length = time_;
}

// ============================================================================ toolbar

void AnimationWindow::drawToolbar() {
    if (!ui::beginToolbar("##animationToolbar")) return;
    // the clip
    const std::vector<fs::path> clips = clipsOfTarget();
    const std::string current = loaded_ ? clip_.name + (doc_.dirty() ? " *" : "") : std::string(tr("(no clip)"));
    ImGui::SetNextItemWidth(180);
    if (ImGui::BeginCombo("##clip", current.c_str())) {
        for (const fs::path& p : clips)
            if (ImGui::Selectable(pathToUtf8(p.stem()).c_str(), p == path_)) open(p);
        if (!clips.empty()) ImGui::Separator();
        if (ImGui::Selectable(tr("New Clip..."))) createClipForTarget();
        ImGui::EndCombo();
    }
    if (ui::toolbarButton("##new", ui::Icon::Plus, tr("New Clip"), tr("A new .clip for the selected entity (it gets an AnimationPlayer playing it)")))
        createClipForTarget();
    if (loaded_) {
        if (ui::toolbarButton("##copy", ui::Icon::File, tr("Save Copy"), tr("Saves this clip as a new file"))) saveCopy();
        if (ui::toolbarButton("##tools", ui::Icon::Tool, tr("Tools"), tr("Key reduction, smoothing, loop repair, trimming, retiming, foot contacts, a clip of its own")))
            ImGui::OpenPopup("##tools");
        drawTools();
        ui::toolbarSeparator();
        if (ui::toolbarButton("##start", ui::Icon::Up, nullptr, tr("To the start (Home)"))) time_ = 0.0f;
        if (ui::toolbarButton("##back", ui::Icon::ChevronRight, nullptr, tr("A frame back (,)"))) time_ = snapTime(std::max(0.0f, time_ - 1.0f / clip_.sampleRate));
        if (ui::toolbarToggle("##play", playing_ ? ui::Icon::Pause : ui::Icon::Play, nullptr, playing_, tr("Play / pause (Space)"))) playing_ = !playing_;
        if (ui::toolbarButton("##fwd", ui::Icon::Step, nullptr, tr("A frame forward (.)"))) time_ = snapTime(std::min(clip_.length, time_ + 1.0f / clip_.sampleRate));
        ui::toolbarNextItem();
        ImGui::SetNextItemWidth(70);
        {
            UndoService::Ignore ignore;  // the cursor is not part of the clip
            if (frames_) {
                int frame = static_cast<int>(std::lround(time_ * clip_.sampleRate));
                if (ImGui::DragInt("##frame", &frame, 0.2f, 0, static_cast<int>(clip_.length * clip_.sampleRate))) time_ = static_cast<float>(frame) / clip_.sampleRate;
            } else {
                ImGui::DragFloat("##time", &time_, 0.01f, 0.0f, clip_.length, "%.3f s");
            }
            ui::toolbarNextItem();
            ImGui::SetNextItemWidth(70);
            const float speeds[] = {0.1f, 0.25f, 0.5f, 1.0f, 2.0f};
            char label[16];
            std::snprintf(label, sizeof(label), "x%.2g", speed_);
            if (ImGui::BeginCombo("##speed", label)) {
                for (float s : speeds) {
                    std::snprintf(label, sizeof(label), "x%.2g", s);
                    if (ImGui::Selectable(label, s == speed_)) speed_ = s;
                }
                ImGui::EndCombo();
            }
        }
        if (ui::toolbarToggle("##loop", ui::Icon::Refresh, nullptr, loopPreview_, tr("Loop the preview"))) loopPreview_ = !loopPreview_;
        ui::toolbarSeparator();
        ImGui::PushStyleColor(ImGuiCol_Text, recording_ ? ui::colorVec(ui::Role::Bad) : ImGui::GetStyleColorVec4(ImGuiCol_Text));
        if (ui::toolbarToggle("##record", ui::Icon::Error, tr("Record"), recording_,
                              tr("Record: changes of animated fields (Inspector, gizmo) and bones posed in the Scene view become keys at the cursor")))
            recording_ = !recording_;
        ImGui::PopStyleColor();
        if (ui::toolbarButton("##key", ui::Icon::Plus, tr("Key"), tr("Keys at the cursor on the selected tracks (K)"))) insertKeys(true);
        if (ui::toolbarToggle("##inScene", previewInScene_ ? ui::Icon::Eye : ui::Icon::EyeOff, nullptr, previewInScene_,
                              tr("Show the clip on the entity in the Scene view (the scene keeps its own values)")))
            previewInScene_ = !previewInScene_;
        if (ui::toolbarToggle("##bones", ui::Icon::Link, nullptr, showBones_, tr("Show the skeleton in the Scene view (click a bone to pose it)")))
            showBones_ = !showBones_;
        ui::toolbarSeparator();
        if (ui::toolbarToggle("##sheet", ui::Icon::List, tr("Dopesheet"), view_ == View::Dopesheet, tr("Keys as rows (Tab switches)"))) view_ = View::Dopesheet;
        if (ui::toolbarToggle("##curves", ui::Icon::Animation, tr("Curves"), view_ == View::Curves, tr("Curves of the selected tracks (Tab switches)")))
            view_ = View::Curves, fitCurves_ = true;
        if (ui::toolbarToggle("##snap", ui::Icon::Snap, nullptr, snap_, tr("Snap keys to frames"))) snap_ = !snap_;
        if (ui::toolbarToggle("##frames", ui::Icon::Grid, nullptr, frames_, tr("The ruler in frames (off: seconds)"))) frames_ = !frames_;
    }
    ui::endToolbar();
}

void AnimationWindow::createClipForTarget() {
    AssetDatabase& assets = context_.assets();
    World& world = context_.editWorld();
    const std::string base = root_ != kInvalidEntity ? entityName(world, root_) : std::string("New Clip");
    const fs::path folder = assets.assetsDir() / "Animations";
    std::error_code ec;
    fs::create_directories(folder, ec);
    const fs::path file = uniqueFile(folder, base.empty() || base[0] == '#' ? "New Clip" : base, ".clip");
    ClipSource c;
    c.name = pathToUtf8(file.stem());
    c.length = 1.0f;
    std::string error;
    if (!writeClipSource(file, c, &error)) {
        logError("{}", error);
        return;
    }
    context_.refreshAssets();
    const AssetInfo* info = assets.findByPath(file);
    if (info && root_ != kInvalidEntity) {
        // the entity plays it: an AnimationPlayer with this clip (one scene step)
        const ComponentId playerId = world.registry().idOf(kAnimationPlayerName);
        auto* p = static_cast<AnimationPlayer*>(world.get(playerId, root_));
        if (!p) {
            p = static_cast<AnimationPlayer*>(world.add(playerId, root_));
            p->clips = info->id;
            p->flags = kAnimationLoopFromClip;
            context_.markSceneChanged();
        } else if (!p->clips && !p->clip[0]) {
            p->clips = info->id;
            p->flags |= kAnimationLoopFromClip;
            context_.markSceneChanged();
        }
    }
    doc_.guard([this, file] { load(file); });
}

void AnimationWindow::saveCopy() {
    const fs::path file = uniqueFile(path_.parent_path(), clip_.name + " Copy", ".clip");
    ClipSource copy = clip_;
    copy.name = pathToUtf8(file.stem());
    std::string error;
    if (!writeClipSource(file, copy, &error)) {
        logError("{}", error);
        return;
    }
    context_.refreshAssets();
    context_.selectFile(file);
    logInfo("animation: {}", pathToUtf8(file.filename()));
}

// ============================================================================ keyboard

void AnimationWindow::handleKeyboard() {
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || ImGui::GetIO().WantTextInput) return;
    const ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) playing_ = !playing_;
    if (ImGui::IsKeyPressed(ImGuiKey_Home, false)) time_ = 0.0f;
    if (ImGui::IsKeyPressed(ImGuiKey_End, false)) time_ = clip_.length;
    if (ImGui::IsKeyPressed(ImGuiKey_Comma)) time_ = snapTime(std::max(0.0f, time_ - 1.0f / clip_.sampleRate));
    if (ImGui::IsKeyPressed(ImGuiKey_Period)) time_ = snapTime(std::min(clip_.length, time_ + 1.0f / clip_.sampleRate));
    if (ImGui::IsKeyPressed(ImGuiKey_K, false)) insertKeys(true);
    if (ImGui::IsKeyPressed(ImGuiKey_Tab, false)) view_ = view_ == View::Dopesheet ? View::Curves : View::Dopesheet, fitCurves_ = true;
    if (ImGui::IsKeyPressed(ImGuiKey_F, false)) fitCurves_ = true;
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) deleteSelection();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false)) copySelection();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) pasteAtTime();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) {
        copySelection();
        pasteAtTime();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) selection_.clear(), selectedEvent_ = selectedMarker_ = -1, selectedBone_ = -1;
}

float AnimationWindow::snapTime(float t) const {
    if (!snap_) return t;
    return std::round(t * clip_.sampleRate) / clip_.sampleRate;
}

bool AnimationWindow::selected(const KeyRef& k) const { return std::find(selection_.begin(), selection_.end(), k) != selection_.end(); }

void AnimationWindow::selectKeysAt(int track, float time, bool add) {
    if (!add) selection_.clear();
    const SourceTrack& t = clip_.tracks[static_cast<size_t>(track)];
    for (size_t c = 0; c < t.curves.size(); ++c)
        for (size_t k = 0; k < t.curves[c].keys.size(); ++k)
            if (std::fabs(t.curves[c].keys[k].time - time) < 1e-4f) {
                const KeyRef ref{track, static_cast<int>(c), static_cast<int>(k)};
                if (!selected(ref)) selection_.push_back(ref);
            }
}

void AnimationWindow::deleteSelection() {
    if (selectedEvent_ >= 0 && selectedEvent_ < static_cast<int>(clip_.events.size())) {
        clip_.events.erase(clip_.events.begin() + selectedEvent_);
        selectedEvent_ = -1;
        changed("Delete Event");
        return;
    }
    if (selectedMarker_ >= 0 && selectedMarker_ < static_cast<int>(clip_.markers.size())) {
        clip_.markers.erase(clip_.markers.begin() + selectedMarker_);
        selectedMarker_ = -1;
        changed("Delete Marker");
        return;
    }
    if (selection_.empty()) return;
    std::sort(selection_.begin(), selection_.end(), [](const KeyRef& a, const KeyRef& b) { return a.key > b.key; });  // from the back
    for (const KeyRef& k : selection_) {
        SourceTrack& t = clip_.tracks[static_cast<size_t>(k.track)];
        if (t.locked) continue;
        Curve& c = t.curves[static_cast<size_t>(k.curve)];
        if (k.key >= 0 && k.key < static_cast<int>(c.keys.size())) c.keys.erase(c.keys.begin() + k.key);
    }
    for (SourceTrack& t : clip_.tracks)
        for (Curve& c : t.curves) c.updateTangents();
    selection_.clear();
    changed("Delete Keys");
}

void AnimationWindow::copySelection() {
    clipboard_.clear();
    float earliest = 1e30f;
    for (const KeyRef& k : selection_) earliest = std::min(earliest, clip_.tracks[static_cast<size_t>(k.track)].curves[static_cast<size_t>(k.curve)].keys[static_cast<size_t>(k.key)].time);
    for (const KeyRef& k : selection_) {
        const SourceTrack& t = clip_.tracks[static_cast<size_t>(k.track)];
        Clip c;
        c.track = t.displayName();
        c.curve = k.curve;
        c.key = t.curves[static_cast<size_t>(k.curve)].keys[static_cast<size_t>(k.key)];
        c.key.time -= earliest;
        clipboard_.push_back(c);
    }
}

void AnimationWindow::pasteAtTime() {
    if (clipboard_.empty()) return;
    selection_.clear();
    for (const Clip& c : clipboard_) {
        for (size_t t = 0; t < clip_.tracks.size(); ++t) {
            SourceTrack& track = clip_.tracks[t];
            if (track.displayName() != c.track || track.locked || c.curve >= static_cast<int>(track.curves.size())) continue;
            Curve& curve = track.curves[static_cast<size_t>(c.curve)];
            CurveKey k = c.key;
            k.time = snapTime(time_ + c.key.time);
            const int at = curve.setKey(k.time, k.value, 1e-4f);
            CurveKey& placed = curve.keys[static_cast<size_t>(at)];
            const float tt = placed.time;
            placed = k;
            placed.time = tt;
            curve.updateTangents();
            if (k.time > clip_.length) clip_.length = k.time;
        }
    }
    changed("Paste Keys");
}

void AnimationWindow::insertKeys(bool selectedOnly) {
    std::vector<int> tracks = selectedTracks_;
    for (const KeyRef& k : selection_)
        if (std::find(tracks.begin(), tracks.end(), k.track) == tracks.end()) tracks.push_back(k.track);
    if (!selectedOnly || tracks.empty())
        for (size_t t = 0; t < clip_.tracks.size(); ++t) tracks.push_back(static_cast<int>(t));
    bool any = false;
    for (int t : tracks) {
        if (t < 0 || t >= static_cast<int>(clip_.tracks.size()) || clip_.tracks[static_cast<size_t>(t)].locked) continue;
        float v[4];
        trackValues(clip_.tracks[static_cast<size_t>(t)], time_, v);
        const SourceTrack& track = clip_.tracks[static_cast<size_t>(t)];
        uint64_t raw = 0;
        if (!track.isBone() && track.type == PropertyType::Asset)
            if (const int k = track.curves[0].keyAt(time_); k >= 0) raw = track.curves[0].keys[static_cast<size_t>(k)].asset;
        setKeyAtTime(t, v, static_cast<uint32_t>(track.curves.size()), raw);
        any = true;
    }
    if (any) changed("Insert Keys");
}

// ============================================================================ tracks

int AnimationWindow::addFieldTrack(EntityId part, const std::string& component, const std::string& field, int axis, PropertyType type) {
    World& world = context_.editWorld();
    const uint64_t target = ensureTarget(world, root_, part);
    if (part != root_) context_.markSceneChanged();  // the part got an AnimationTarget (a scene step of its own)
    if (const int existing = clip_.findField(target, component, field, axis); existing >= 0) return existing;
    SourceTrack t;
    t.target = target;
    t.label = part == root_ ? std::string() : entityName(world, part);
    t.component = component;
    t.field = field;
    t.axis = static_cast<int8_t>(axis);
    t.type = type;
    t.curves.resize(t.curveCount());
    // the first key: what the field holds now (its own value: the preview shows the clip's)
    const ComponentDesc* desc = world.registry().find(component);
    const void* data = desc ? world.get(desc->id, part) : nullptr;
    float v[4] = {0, 0, 0, 1};
    uint64_t raw = 0;
    if (data)
        for (const FieldDesc& f : desc->fields)
            if (f.name == field) {
                const uint8_t* p = static_cast<const uint8_t*>(data) + f.offset;
                if (type == PropertyType::Axis) std::memcpy(v, p + axis * 4, 4);
                else if (type == PropertyType::Float && f.size == 8) {
                    double d;
                    std::memcpy(&d, p, 8);
                    v[0] = static_cast<float>(d);
                } else if (!steppedType(type)) std::memcpy(v, p, size_t{floatsOf(type)} * 4);
                else std::memcpy(&raw, p, std::min<uint32_t>(f.size, 8));
            }
    clip_.tracks.push_back(std::move(t));
    const int index = static_cast<int>(clip_.tracks.size()) - 1;
    if (type == PropertyType::Quat) {
        const Vec3 e = quatToEuler(Quat{v[0], v[1], v[2], v[3]});
        const float ev[3] = {e.x, e.y, e.z};
        setKeyAtTime(index, ev, 3);
    } else if (steppedType(type)) {
        float f = type == PropertyType::Int ? static_cast<float>(static_cast<int64_t>(raw)) : static_cast<float>(raw);
        setKeyAtTime(index, &f, 1, raw);
    } else {
        setKeyAtTime(index, v, floatsOf(type));
    }
    expanded_.push_back(t.label.empty() ? "#self" : t.label);
    return index;
}

int AnimationWindow::addBoneTrack(const std::string& bone, BoneChannel channel) {
    if (const int existing = clip_.findBone(bone, channel); existing >= 0) return existing;
    SourceTrack t;
    t.bone = bone;
    t.channel = channel;
    t.curves.resize(t.curveCount());
    clip_.tracks.push_back(std::move(t));
    const int index = static_cast<int>(clip_.tracks.size()) - 1;
    if (clip_.base.valid()) {  // a correction layer: the first key changes nothing (additive)
        const float none[3] = {channel == BoneChannel::Scale ? 1.0f : 0.0f, channel == BoneChannel::Scale ? 1.0f : 0.0f, channel == BoneChannel::Scale ? 1.0f : 0.0f};
        clip_.tracks[static_cast<size_t>(index)].blend = 0.0f;
        setKeyAtTime(index, none, 3);
        return index;
    }
    // the first key: the bone as it is shown now (all curves of the channel: the clip leaves nothing to the rest pose)
    BoneTransform local;
    if (const Skeleton* s = preview_.skeleton()) {
        const int b = s->find(bone);
        if (b >= 0) local = static_cast<size_t>(b) < preview_.pose().size() ? preview_.pose()[static_cast<size_t>(b)] : s->bones[static_cast<size_t>(b)].rest;
    }
    float v[3];
    if (channel == BoneChannel::Rotation) {
        const Vec3 e = quatToEuler(local.rotation);
        v[0] = e.x, v[1] = e.y, v[2] = e.z;
    } else {
        const Vec3 p = channel == BoneChannel::Position ? local.translation : local.scale;
        v[0] = p.x, v[1] = p.y, v[2] = p.z;
    }
    setKeyAtTime(index, v, 3);
    return index;
}

void AnimationWindow::buildRows() {
    rows_.clear();
    const std::string filter = lower(search_);
    auto isOpen = [&](const std::string& g) { return std::find(expanded_.begin(), expanded_.end(), g) != expanded_.end(); };
    World& world = context_.editWorld();
    auto addTrack = [&](int index, int depth, const std::string& label) {
        const SourceTrack& t = clip_.tracks[static_cast<size_t>(index)];
        Row r;
        r.track = index;
        r.depth = depth;
        r.label = label;
        r.group = "track:" + t.displayName();
        rows_.push_back(r);
        if (isOpen(r.group) && t.curves.size() > 1)
            for (size_t c = 0; c < t.curves.size(); ++c) {
                Row cr;
                cr.track = index;
                cr.curve = static_cast<int>(c);
                cr.depth = depth + 1;
                const bool euler = t.isRotation() && t.rotation == RotationMode::Euler;
                cr.label = euler ? std::string(kAxisNames[c]) + " (deg)" : kAxisNames[c];
                rows_.push_back(cr);
            }
    };
    auto visible = [&](const SourceTrack& t) { return !t.hidden && (filter.empty() || lower(t.displayName()).find(filter) != std::string::npos); };
    // fields: entity -> component -> field
    std::vector<std::string> entities;
    for (const SourceTrack& t : clip_.tracks)
        if (!t.isBone() && visible(t)) {
            const std::string e = t.target == 0 ? "#self" : (t.label.empty() ? targetToString(t.target) : t.label);
            if (std::find(entities.begin(), entities.end(), e) == entities.end()) entities.push_back(e);
        }
    for (const std::string& e : entities) {
        Row header;
        header.header = true;
        header.group = e;
        header.label = e == "#self" ? (root_ != kInvalidEntity ? entityName(world, root_) : std::string(tr("(this entity)"))) : e;
        rows_.push_back(header);
        if (!isOpen(e)) continue;
        std::vector<std::string> components;
        for (const SourceTrack& t : clip_.tracks) {
            if (t.isBone() || !visible(t)) continue;
            const std::string te = t.target == 0 ? "#self" : (t.label.empty() ? targetToString(t.target) : t.label);
            if (te == e && std::find(components.begin(), components.end(), t.component) == components.end()) components.push_back(t.component);
        }
        for (const std::string& c : components) {
            Row ch;
            ch.header = true;
            ch.depth = 1;
            ch.group = e + "/" + c;
            ch.label = c.substr(c.find_last_of('.') == std::string::npos ? 0 : c.find_last_of('.') + 1);
            rows_.push_back(ch);
            if (!isOpen(ch.group)) continue;
            for (size_t i = 0; i < clip_.tracks.size(); ++i) {
                const SourceTrack& t = clip_.tracks[i];
                if (t.isBone() || !visible(t) || t.component != c) continue;
                const std::string te = t.target == 0 ? "#self" : (t.label.empty() ? targetToString(t.target) : t.label);
                if (te != e) continue;
                addTrack(static_cast<int>(i), 2, t.field + (t.axis >= 0 ? std::string(".") + kAxisNames[t.axis] : std::string()));
            }
        }
    }
    // bones, in the skeleton's order (parents first)
    std::vector<int> boneTracks;
    for (size_t i = 0; i < clip_.tracks.size(); ++i)
        if (clip_.tracks[i].isBone() && visible(clip_.tracks[i])) boneTracks.push_back(static_cast<int>(i));
    if (!boneTracks.empty()) {
        Row header;
        header.header = true;
        header.group = "#bones";
        header.label = tr("Bones");
        rows_.push_back(header);
        if (isOpen("#bones")) {
            const Skeleton* s = preview_.skeleton();
            auto boneOrder = [&](const std::string& name) { return s ? s->find(name) : 0; };
            std::stable_sort(boneTracks.begin(), boneTracks.end(), [&](int a, int b) {
                const int oa = boneOrder(clip_.tracks[static_cast<size_t>(a)].bone), ob = boneOrder(clip_.tracks[static_cast<size_t>(b)].bone);
                return oa != ob ? oa < ob : clip_.tracks[static_cast<size_t>(a)].channel < clip_.tracks[static_cast<size_t>(b)].channel;
            });
            for (int i : boneTracks) {
                const SourceTrack& t = clip_.tracks[static_cast<size_t>(i)];
                int depth = 1;
                if (s)
                    for (int b = s->find(t.bone); b >= 0 && depth < 8; b = s->bones[static_cast<size_t>(b)].parent) ++depth;
                addTrack(i, std::min(depth, 7), t.bone + "  " + tr(boneChannelName(t.channel)));
            }
        }
    }
    rowsDirty_ = false;
}

// ============================================================================ the time line

void AnimationWindow::drawTimeline(float height) {
    if (rowsDirty_) buildRows();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    timelineX_ = origin.x + nameWidth_;
    timelineWidth_ = std::max(50.0f, width - nameWidth_);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // the header: search and Add Property over the names, the ruler over the keys
    ImGui::SetNextItemWidth(nameWidth_ - 34);
    {
        UndoService::Ignore ignore;
        char buf[128];
        std::strncpy(buf, search_.c_str(), sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = 0;
        if (ImGui::InputTextWithHint("##search", tr("Search tracks"), buf, sizeof(buf))) search_ = buf, rowsDirty_ = true;
    }
    ImGui::SameLine(0, 4);
    if (ui::iconButton("##addProperty", ui::Icon::Plus, tr("Add a track: a field of the entity or its parts, or a bone"))) ImGui::OpenPopup("##add");
    drawAddProperty();
    drawRuler(dl, ImVec2(timelineX_, origin.y), timelineWidth_);
    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + kRulerHeight));
    drawLanes(dl, ImVec2(origin.x, origin.y + kRulerHeight), width);
    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + kRulerHeight + 2 * kLaneHeight));

    const float rowsHeight = height - kRulerHeight - 2 * kLaneHeight - 4;
    if (view_ == View::Dopesheet) {
        ImGui::BeginChild("##rows", ImVec2(width, rowsHeight), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollWithMouse);
        drawRows(width);
        ImGui::EndChild();
    } else {
        ImGui::BeginChild("##rows", ImVec2(nameWidth_, rowsHeight), ImGuiChildFlags_None);
        drawRows(nameWidth_);
        ImGui::EndChild();
        ImGui::SameLine(0, 0);
        drawCurves(ImVec2(timelineX_, ImGui::GetCursorScreenPos().y), ImVec2(timelineWidth_, rowsHeight));
    }

    // the time cursor over everything
    const float x = timeToX(time_);
    if (x >= timelineX_ && x <= timelineX_ + timelineWidth_) dl->AddLine(ImVec2(x, origin.y), ImVec2(x, origin.y + height), ui::color(ui::Role::Playhead, 0.9f), 1.5f);
    // zoom (Ctrl + wheel, or the wheel over the ruler) and pan (middle button) anywhere over the keys
    const ImGuiIO& io = ImGui::GetIO();
    const bool overKeys = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && io.MousePos.x >= timelineX_;
    const bool overRuler = overKeys && io.MousePos.y < origin.y + kRulerHeight;
    if (overKeys && io.MouseWheel != 0 && (io.KeyCtrl || overRuler)) {
        const float at = xToTime(io.MousePos.x);
        pxPerSecond_ = std::clamp(pxPerSecond_ * (io.MouseWheel > 0 ? 1.15f : 1.0f / 1.15f), 10.0f, 5000.0f);
        scroll_ = at - (io.MousePos.x - timelineX_) / pxPerSecond_;
    }
    if (overKeys && ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0)) scroll_ -= io.MouseDelta.x / pxPerSecond_;
}

void AnimationWindow::drawRuler(ImDrawList* dl, ImVec2 o, float width) {
    dl->AddRectFilled(o, ImVec2(o.x + width, o.y + kRulerHeight), ImGui::GetColorU32(ImGuiCol_TableHeaderBg));
    // loop range of the preview
    const float end = loopEnd_ > 0 ? std::min(loopEnd_, clip_.length) : clip_.length;
    dl->AddRectFilled(ImVec2(std::max(o.x, timeToX(loopStart_)), o.y + kRulerHeight - 4), ImVec2(std::min(o.x + width, timeToX(end)), o.y + kRulerHeight),
                      ui::color(ui::Role::Loop, 0.8f));
    // the clip's length
    dl->AddRectFilled(ImVec2(std::max(o.x, timeToX(clip_.length)), o.y), ImVec2(o.x + width, o.y + kRulerHeight), ui::color(ui::Role::Shade));
    // ticks: a step that leaves room for labels
    const float minStep = 60.0f / pxPerSecond_;
    float step = 1.0f / clip_.sampleRate;
    const float steps[] = {1.0f / 60, 1.0f / 30, 0.1f, 0.25f, 0.5f, 1, 2, 5, 10, 30, 60};
    for (float s : steps)
        if (s >= minStep) {
            step = s;
            break;
        }
    if (frames_) step = std::max(1.0f, std::round(step * clip_.sampleRate)) / clip_.sampleRate;
    const float first = std::floor(xToTime(o.x) / step) * step;
    for (float t = first; timeToX(t) < o.x + width; t += step) {
        const float x = timeToX(t);
        if (x < o.x) continue;
        dl->AddLine(ImVec2(x, o.y + 12), ImVec2(x, o.y + kRulerHeight), ui::color(ui::Role::TextDim));
        char label[24];
        if (frames_) std::snprintf(label, sizeof(label), "%d", static_cast<int>(std::lround(t * clip_.sampleRate)));
        else std::snprintf(label, sizeof(label), "%.2f", t);
        dl->AddText(ImVec2(x + 3, o.y + 1), ui::color(ui::Role::TextDim), label);
        const float half = timeToX(t + step * 0.5f);
        if (half < o.x + width) dl->AddLine(ImVec2(half, o.y + 18), ImVec2(half, o.y + kRulerHeight), ui::color(ui::Role::TextDim, 0.6f));
    }
    // scrubbing, and the loop range's ends (drag the blue bar's ends)
    ImGui::SetCursorScreenPos(o);
    ImGui::InvisibleButton("##ruler", ImVec2(width, kRulerHeight));
    const ImGuiIO& io = ImGui::GetIO();
    if (ImGui::IsItemActivated()) {
        const float t = xToTime(io.MousePos.x);
        if (io.MousePos.y > o.y + kRulerHeight - 6 && std::fabs(timeToX(loopStart_) - io.MousePos.x) < 6) drag_ = Drag::LoopStart;
        else if (io.MousePos.y > o.y + kRulerHeight - 6 && std::fabs(timeToX(end) - io.MousePos.x) < 6) drag_ = Drag::LoopEnd;
        else drag_ = Drag::Scrub;
        (void)t;
    }
    if (ImGui::IsItemActive()) {
        const float t = std::clamp(xToTime(io.MousePos.x), 0.0f, clip_.length);
        if (drag_ == Drag::Scrub) time_ = snapTime(t), playing_ = false;
        else if (drag_ == Drag::LoopStart) loopStart_ = std::min(snapTime(t), end - 1.0f / clip_.sampleRate);
        else if (drag_ == Drag::LoopEnd) loopEnd_ = std::max(snapTime(t), loopStart_ + 1.0f / clip_.sampleRate);
    }
    if (ImGui::IsItemDeactivated()) drag_ = Drag::None;
}

void AnimationWindow::drawLanes(ImDrawList* dl, ImVec2 o, float width) {
    const ImGuiIO& io = ImGui::GetIO();
    for (int lane = 0; lane < 2; ++lane) {
        const bool events = lane == 0;
        const float y = o.y + lane * kLaneHeight;
        dl->AddRectFilled(ImVec2(o.x, y), ImVec2(o.x + width, y + kLaneHeight), ui::color(events ? ui::Role::LaneAlt : ui::Role::Lane));
        dl->AddText(ImVec2(o.x + 6, y + 2), ui::color(ui::Role::TextDim), events ? tr("Events") : tr("Markers"));
        ImGui::SetCursorScreenPos(ImVec2(timelineX_, y));
        ImGui::InvisibleButton(events ? "##events" : "##markers", ImVec2(timelineWidth_, kLaneHeight));
        const bool hovered = ImGui::IsItemHovered();
        const size_t count = events ? clip_.events.size() : clip_.markers.size();
        int hit = -1;
        for (size_t i = 0; i < count; ++i) {
            const float t = events ? clip_.events[i].time : clip_.markers[i].time;
            const float x = timeToX(t);
            if (x < timelineX_ - 6 || x > timelineX_ + timelineWidth_ + 6) continue;
            const bool sel = events ? selectedEvent_ == static_cast<int>(i) : selectedMarker_ == static_cast<int>(i);
            ImU32 color = events ? (clip_.events[i].server ? ui::hueColor(ui::Hue::Orange) : ui::hueColor(ui::Hue::Blue)) : ui::hueColor(ui::Hue::Violet);
            if (sel) color = ui::color(ui::Role::Selection);
            if (events) {
                dl->AddLine(ImVec2(x, y + 2), ImVec2(x, y + kLaneHeight - 2), color, 2.0f);
                dl->AddTriangleFilled(ImVec2(x, y + 2), ImVec2(x + 8, y + 5), ImVec2(x, y + 8), color);
                dl->AddText(ImVec2(x + 10, y + 2), ui::color(ui::Role::Text), clip_.events[i].name.c_str());
            } else {
                dl->AddTriangleFilled(ImVec2(x - 5, y + 3), ImVec2(x + 5, y + 3), ImVec2(x, y + kLaneHeight - 3), color);
                dl->AddText(ImVec2(x + 7, y + 2), ui::color(ui::Role::Text), clip_.markers[i].name.c_str());
            }
            if (hovered && std::fabs(io.MousePos.x - x) < 6) hit = static_cast<int>(i);
        }
        if (ImGui::IsItemActivated()) {
            selection_.clear();
            if (events) selectedEvent_ = hit, selectedMarker_ = -1;
            else selectedMarker_ = hit, selectedEvent_ = -1;
            if (hit >= 0) drag_ = events ? Drag::Event : Drag::Marker, dragStart_ = io.MousePos;
        }
        if (ImGui::IsItemActive() && hit >= -1 && (drag_ == Drag::Event || drag_ == Drag::Marker) && (events == (drag_ == Drag::Event))) {
            const int i = events ? selectedEvent_ : selectedMarker_;
            if (i >= 0 && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2)) {
                const float t = std::clamp(snapTime(xToTime(io.MousePos.x)), 0.0f, clip_.length);
                if (events) clip_.events[static_cast<size_t>(i)].time = t;
                else clip_.markers[static_cast<size_t>(i)].time = t;
                doc_.changed(tr(events ? "Move Event" : "Move Marker"));
            }
        }
        if (ImGui::IsItemDeactivated() && (drag_ == Drag::Event || drag_ == Drag::Marker)) {
            drag_ = Drag::None;
            std::stable_sort(clip_.events.begin(), clip_.events.end(), [](const ClipEvent& a, const ClipEvent& b) { return a.time < b.time; });
            std::stable_sort(clip_.markers.begin(), clip_.markers.end(), [](const ClipMarker& a, const ClipMarker& b) { return a.time < b.time; });
            selectedEvent_ = selectedMarker_ = -1;
            preview_.setClip(clip_);
        }
        if (ImGui::BeginPopupContextItem(events ? "##eventMenu" : "##markerMenu")) {
            const float t = std::clamp(snapTime(xToTime(ImGui::GetMousePosOnOpeningCurrentPopup().x)), 0.0f, clip_.length);
            if (events && ImGui::MenuItem(tr("Add event here"))) {
                ClipEvent e;
                e.time = t;
                e.name = "Event";
                e.nameHash = nameHash(e.name);
                clip_.events.push_back(e);
                std::stable_sort(clip_.events.begin(), clip_.events.end(), [](const ClipEvent& a, const ClipEvent& b) { return a.time < b.time; });
                for (size_t i = 0; i < clip_.events.size(); ++i)
                    if (clip_.events[i].time == t && clip_.events[i].name == "Event") selectedEvent_ = static_cast<int>(i);
                changed("Add Event");
            }
            if (!events && ImGui::MenuItem(tr("Add marker here"))) {
                ClipMarker m;
                m.time = t;
                m.name = "Marker";
                m.nameHash = nameHash(m.name);
                clip_.markers.push_back(m);
                std::stable_sort(clip_.markers.begin(), clip_.markers.end(), [](const ClipMarker& a, const ClipMarker& b) { return a.time < b.time; });
                changed("Add Marker");
            }
            ImGui::EndPopup();
        }
        if (hovered && hit >= 0)
            ImGui::SetTooltip("%s", events ? (clip_.events[static_cast<size_t>(hit)].server ? tr("Gameplay event (server)") : tr("Cosmetic event (clients)"))
                                          : tr("Marker"));
    }
}

void AnimationWindow::drawRows(float width) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const bool keysShown = view_ == View::Dopesheet;
    World& world = context_.editWorld();
    const float frame = 1.0f / clip_.sampleRate;
    int clickedRow = -1;
    float boxStartY = 0;
    for (size_t r = 0; r < rows_.size(); ++r) {
        const Row& row = rows_[r];
        ImGui::PushID(static_cast<int>(r));
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const bool isTrack = row.track >= 0;
        const SourceTrack* t = isTrack ? &clip_.tracks[static_cast<size_t>(row.track)] : nullptr;
        const bool trackSelected = isTrack && std::find(selectedTracks_.begin(), selectedTracks_.end(), row.track) != selectedTracks_.end();
        // background
        dl->AddRectFilled(p, ImVec2(p.x + width, p.y + kRowHeight),
                          trackSelected ? ImGui::GetColorU32(ImGuiCol_Header) : ui::color(r % 2 ? ui::Role::Lane : ui::Role::LaneAlt));
        // the name
        const float indent = 8.0f + static_cast<float>(row.depth) * 12.0f;
        const bool canOpen = row.header || (isTrack && row.curve < 0 && t->curves.size() > 1);
        const std::string& group = row.header ? row.group : (isTrack ? "track:" + t->displayName() : std::string());
        const bool openNow = canOpen && std::find(expanded_.begin(), expanded_.end(), group) != expanded_.end();
        if (canOpen) ui::drawIcon(dl, openNow ? ui::Icon::ChevronDown : ui::Icon::ChevronRight, ImVec2(p.x + indent - 2, p.y + kRowHeight * 0.5f), 9.0f, ui::color(ui::Role::TextDim));
        ImU32 text = ui::color(ui::Role::Text, row.header ? 1.0f : 0.9f);
        bool missing = false;
        if (isTrack && !t->isBone() && root_ != kInvalidEntity && findTarget(world, root_, t->target) == kInvalidEntity) missing = true, text = ui::color(ui::Role::Warn);
        if (isTrack && t->muted) text = ui::color(ui::Role::TextDim);
        if (row.curve >= 0) text = curveColor(row.curve);
        dl->PushClipRect(p, ImVec2(p.x + nameWidth_ - 50, p.y + kRowHeight), true);
        dl->AddText(ImVec2(p.x + indent + 8, p.y + 3), text, row.label.c_str());
        dl->PopClipRect();
        // mute / lock of a track
        if (isTrack && row.curve < 0) {
            if (t->locked) ui::drawIcon(dl, ui::Icon::Lock, ImVec2(p.x + nameWidth_ - 36, p.y + kRowHeight * 0.5f), 11, ui::color(ui::Role::Text));
            if (t->muted) ui::drawIcon(dl, ui::Icon::EyeOff, ImVec2(p.x + nameWidth_ - 20, p.y + kRowHeight * 0.5f), 11, ui::color(ui::Role::Text));
        }
        ImGui::InvisibleButton("##name", ImVec2(nameWidth_, kRowHeight));
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
            if (canOpen && io.MousePos.x < p.x + indent + 8) {
                if (openNow) expanded_.erase(std::find(expanded_.begin(), expanded_.end(), group));
                else expanded_.push_back(group);
                rowsDirty_ = true;
            } else if (isTrack) {
                if (!io.KeyCtrl) selectedTracks_.clear();
                if (!trackSelected) selectedTracks_.push_back(row.track);
                fitCurves_ = true;
            } else if (canOpen) {
                if (openNow) expanded_.erase(std::find(expanded_.begin(), expanded_.end(), group));
                else expanded_.push_back(group);
                rowsDirty_ = true;
            }
        }
        if (missing && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("No part with this track's AnimationTarget in the selected entity's tree: right-click to assign one."));
        if (isTrack && row.curve < 0 && ImGui::BeginPopupContextItem("##trackMenu")) {
            SourceTrack& track = clip_.tracks[static_cast<size_t>(row.track)];
            if (ImGui::MenuItem(tr("Mute"), nullptr, track.muted)) track.muted = !track.muted, changed("Mute Track");
            if (ImGui::MenuItem(tr("Lock"), nullptr, track.locked)) track.locked = !track.locked, changed("Lock Track");
            if (ImGui::MenuItem(tr("Hide"))) track.hidden = true, changed("Hide Track");
            if (!track.isBone() && root_ != kInvalidEntity && ImGui::BeginMenu(tr("Assign target"))) {
                // the entity of the tree this track drives: it gets the track's id
                for (EntityId e : entityTree(world, root_)) {
                    if (e == root_) continue;
                    if (ImGui::MenuItem(entityName(world, e).c_str())) {
                        auto* at = static_cast<AnimationTarget*>(world.add(world.registry().idOf(kAnimationTargetName), e));
                        at->id = track.target;
                        track.label = entityName(world, e);
                        context_.markSceneChanged();
                        changed("Assign Target");
                    }
                }
                ImGui::EndMenu();
            }
            if (!track.isBone() && ImGui::BeginMenu(tr("Computed on"))) {
                // who computes the field: both sides with nothing sent while it plays (auto, for replicated fields), the
                // server only (sent like any change), the clients only (cosmetic)
                static const std::pair<TrackSide, const char*> kSides[] = {{TrackSide::Auto, "Auto (both, nothing sent while it plays)"},
                                                                           {TrackSide::Server, "Server (sent to clients)"},
                                                                           {TrackSide::Client, "Clients only (cosmetic)"},
                                                                           {TrackSide::Both, "Both"}};
                for (const auto& [side, label] : kSides)
                    if (ImGui::MenuItem(tr(label), nullptr, track.side == side)) track.side = side, changed("Track Side");
                ImGui::EndMenu();
            }
            ImGui::Separator();
            if (ImGui::MenuItem(tr("Delete track"))) {
                clip_.tracks.erase(clip_.tracks.begin() + row.track);
                selection_.clear();
                selectedTracks_.clear();
                changed("Delete Track");
                ImGui::EndPopup();
                ImGui::PopID();
                break;
            }
            ImGui::EndPopup();
        }
        // the keys
        if (keysShown) {
            ImGui::SameLine(0, 0);
            const ImVec2 k0 = ImGui::GetCursorScreenPos();
            ImGui::InvisibleButton("##keys", ImVec2(std::max(1.0f, width - nameWidth_), kRowHeight));
            const bool hovered = ImGui::IsItemHovered();
            dl->PushClipRect(k0, ImVec2(k0.x + width - nameWidth_, k0.y + kRowHeight), true);
            // frame grid when zoomed in
            if (pxPerSecond_ * frame > 8)
                for (float tt = std::floor(xToTime(k0.x) / frame) * frame; timeToX(tt) < k0.x + width; tt += frame)
                    dl->AddLine(ImVec2(timeToX(tt), k0.y), ImVec2(timeToX(tt), k0.y + kRowHeight), ui::color(ui::Role::Text, 0.04f));
            dl->AddRectFilled(ImVec2(timeToX(clip_.length), k0.y), ImVec2(k0.x + width, k0.y + kRowHeight), ui::color(ui::Role::Shade));
            float hitTime = -1.0f;
            if (isTrack) {
                std::vector<std::pair<float, bool>> times;  // time, any key there selected
                for (size_t c = 0; c < t->curves.size(); ++c) {
                    if (row.curve >= 0 && static_cast<int>(c) != row.curve) continue;
                    for (size_t k = 0; k < t->curves[c].keys.size(); ++k) {
                        const float kt = t->curves[c].keys[k].time;
                        const bool sel = selected({row.track, static_cast<int>(c), static_cast<int>(k)});
                        auto it = std::find_if(times.begin(), times.end(), [&](const auto& x) { return std::fabs(x.first - kt) < 1e-4f; });
                        if (it == times.end()) times.emplace_back(kt, sel);
                        else it->second = it->second || sel;
                    }
                }
                for (const auto& [kt, sel] : times) {
                    const float x = timeToX(kt);
                    diamond(dl, ImVec2(x, k0.y + kRowHeight * 0.5f), kKeyRadius, sel ? ui::color(ui::Role::Highlight) : ui::color(ui::Role::Handle, 0.8f),
                            ui::color(ui::Role::Outline));
                    if (hovered && std::fabs(io.MousePos.x - x) <= kKeyRadius + 1) hitTime = kt;
                }
            }
            dl->PopClipRect();
            if (ImGui::IsItemActivated()) {
                dragStart_ = io.MousePos;
                if (isTrack && hitTime >= 0.0f) {
                    // a key: select it (Ctrl / Shift add), then drag moves the selection (Alt: scales its time around the cursor)
                    bool already = false;
                    for (const KeyRef& k : selection_)
                        if (k.track == row.track && std::fabs(clip_.tracks[static_cast<size_t>(k.track)].curves[static_cast<size_t>(k.curve)].keys[static_cast<size_t>(k.key)].time - hitTime) < 1e-4f)
                            already = true;
                    if (!already) selectKeysAt(row.track, hitTime, io.KeyCtrl || io.KeyShift);
                    if (row.curve >= 0) {  // a curve's row: only that curve's key
                        if (!already && !(io.KeyCtrl || io.KeyShift)) selection_.clear();
                        if (!already) {
                            const Curve& c = t->curves[static_cast<size_t>(row.curve)];
                            for (size_t k = 0; k < c.keys.size(); ++k)
                                if (std::fabs(c.keys[k].time - hitTime) < 1e-4f && !selected({row.track, row.curve, static_cast<int>(k)}))
                                    selection_.push_back({row.track, row.curve, static_cast<int>(k)});
                        }
                    }
                    drag_ = io.KeyAlt ? Drag::ScaleKeys : Drag::MoveKeys;
                    dragOriginal_.clear();
                    for (const KeyRef& k : selection_)
                        dragOriginal_.push_back(clip_.tracks[static_cast<size_t>(k.track)].curves[static_cast<size_t>(k.curve)].keys[static_cast<size_t>(k.key)]);
                    dragTime_ = hitTime;
                    selectedEvent_ = selectedMarker_ = -1;
                } else {
                    drag_ = Drag::Box;
                    boxStartY = static_cast<float>(r);
                    clickedRow = static_cast<int>(r);
                    if (!io.KeyCtrl && !io.KeyShift) selection_.clear();
                    selectedEvent_ = selectedMarker_ = -1;
                }
            }
            if (ImGui::BeginPopupContextItem("##keyMenu")) {
                if (ImGui::MenuItem(tr("Insert key here"), "K", false, isTrack)) {
                    const float keep = time_;
                    time_ = snapTime(xToTime(ImGui::GetMousePosOnOpeningCurrentPopup().x));
                    selectedTracks_ = {row.track};
                    insertKeys(true);
                    time_ = keep;
                }
                if (ImGui::BeginMenu(tr("Interpolation"), !selection_.empty())) {
                    for (int i = 0; i < 3; ++i)
                        if (ImGui::MenuItem(tr(interpolationName(static_cast<Interpolation>(i))))) {
                            for (const KeyRef& k : selection_)
                                clip_.tracks[static_cast<size_t>(k.track)].curves[static_cast<size_t>(k.curve)].keys[static_cast<size_t>(k.key)].interpolation =
                                    static_cast<Interpolation>(i);
                            changed("Interpolation");
                        }
                    ImGui::EndMenu();
                }
                if (ImGui::MenuItem(tr("Copy"), "Ctrl+C", false, !selection_.empty())) copySelection();
                if (ImGui::MenuItem(tr("Paste at the cursor"), "Ctrl+V", false, !clipboard_.empty())) pasteAtTime();
                if (ImGui::MenuItem(tr("Delete keys"), "Del", false, !selection_.empty())) deleteSelection();
                ImGui::EndPopup();
            }
        }
        ImGui::PopID();
    }
    (void)clickedRow;
    (void)boxStartY;
    // a click on empty space below the rows clears the selection
    if (rows_.empty()) ui::hint(tr("No tracks yet: + adds a field of the entity or a bone; with Record on, changing a field adds it."));
    ImGui::Dummy(ImVec2(width, kRowHeight));

    // dragging keys
    if (drag_ == Drag::MoveKeys || drag_ == Drag::ScaleKeys) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2)) {
                const float mouseT = xToTime(io.MousePos.x);
                for (size_t i = 0; i < selection_.size() && i < dragOriginal_.size(); ++i) {
                    const KeyRef& k = selection_[i];
                    SourceTrack& tr_ = clip_.tracks[static_cast<size_t>(k.track)];
                    if (tr_.locked) continue;
                    float t = dragOriginal_[i].time;
                    if (drag_ == Drag::MoveKeys) {
                        t += snapTime(mouseT - dragTime_ + dragOriginal_[0].time) - dragOriginal_[0].time;
                    } else {
                        const float factor = std::max(0.01f, (mouseT - time_) / (dragTime_ - time_ == 0.0f ? 1e-3f : dragTime_ - time_));
                        t = snapTime(time_ + (dragOriginal_[i].time - time_) * factor);
                    }
                    tr_.curves[static_cast<size_t>(k.curve)].keys[static_cast<size_t>(k.key)].time = std::max(0.0f, t);
                }
                preview_.setClip(clip_);
                doc_.changed(tr(drag_ == Drag::MoveKeys ? "Move Keys" : "Scale Keys"));
            }
        } else {
            drag_ = Drag::None;
            sortKeys();
        }
    }
    if (drag_ == Drag::Box) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const ImVec2 a = dragStart_, b = io.MousePos;
            ImGui::GetForegroundDrawList()->AddRect(ImVec2(std::min(a.x, b.x), std::min(a.y, b.y)), ImVec2(std::max(a.x, b.x), std::max(a.y, b.y)),
                                                    ui::color(ui::Role::Accent, 0.9f));
        } else {
            // the keys inside the box: rows by their screen position, keys by time
            const ImVec2 a = dragStart_, b = io.MousePos;
            const float t0 = xToTime(std::min(a.x, b.x)), t1 = xToTime(std::max(a.x, b.x));
            const float y0 = std::min(a.y, b.y), y1 = std::max(a.y, b.y);
            const float top = ImGui::GetWindowPos().y - ImGui::GetScrollY();
            if (std::fabs(a.x - b.x) > 3 || std::fabs(a.y - b.y) > 3) {
                for (size_t r = 0; r < rows_.size(); ++r) {
                    const Row& row = rows_[r];
                    const float ry = top + static_cast<float>(r) * (kRowHeight + ImGui::GetStyle().ItemSpacing.y) + kRowHeight * 0.5f;
                    if (row.track < 0 || ry < y0 || ry > y1) continue;
                    const SourceTrack& t = clip_.tracks[static_cast<size_t>(row.track)];
                    for (size_t c = 0; c < t.curves.size(); ++c) {
                        if (row.curve >= 0 && static_cast<int>(c) != row.curve) continue;
                        for (size_t k = 0; k < t.curves[c].keys.size(); ++k)
                            if (t.curves[c].keys[k].time >= t0 && t.curves[c].keys[k].time <= t1) {
                                const KeyRef ref{row.track, static_cast<int>(c), static_cast<int>(k)};
                                if (!selected(ref)) selection_.push_back(ref);
                            }
                    }
                }
            } else {
                time_ = snapTime(std::clamp(xToTime(b.x), 0.0f, clip_.length));  // a click: the cursor goes there
                playing_ = false;
            }
            drag_ = Drag::None;
        }
    }
}

void AnimationWindow::sortKeys() {
    // keys may have crossed: sort every touched curve, the selection follows its keys (found by value and time)
    std::vector<std::pair<KeyRef, CurveKey>> sel;
    for (const KeyRef& k : selection_) sel.emplace_back(k, clip_.tracks[static_cast<size_t>(k.track)].curves[static_cast<size_t>(k.curve)].keys[static_cast<size_t>(k.key)]);
    for (SourceTrack& t : clip_.tracks)
        for (Curve& c : t.curves) {
            c.sort();
            // two keys at one time: the moved one wins
            for (size_t k = 1; k < c.keys.size();) {
                if (std::fabs(c.keys[k].time - c.keys[k - 1].time) < 1e-5f) c.keys.erase(c.keys.begin() + static_cast<long>(k - 1));
                else ++k;
            }
            c.updateTangents();
        }
    selection_.clear();
    for (const auto& [ref, key] : sel) {
        const Curve& c = clip_.tracks[static_cast<size_t>(ref.track)].curves[static_cast<size_t>(ref.curve)];
        for (size_t k = 0; k < c.keys.size(); ++k)
            if (std::fabs(c.keys[k].time - key.time) < 1e-5f && c.keys[k].value == key.value) {
                selection_.push_back({ref.track, ref.curve, static_cast<int>(k)});
                break;
            }
    }
    float last = 0.0f;
    for (const SourceTrack& t : clip_.tracks)
        for (const Curve& c : t.curves)
            if (!c.keys.empty()) last = std::max(last, c.keys.back().time);
    if (last > clip_.length) clip_.length = last;
    changed("Move Keys");
}

// ============================================================================ curves

float AnimationWindow::valueToY(float v) const {
    const float range = std::max(curveMax_ - curveMin_, 1e-5f);
    return curveOrigin_.y + curveSize_.y - 8 - (v - curveMin_) / range * (curveSize_.y - 16);
}

float AnimationWindow::yToValue(float y) const {
    const float range = std::max(curveMax_ - curveMin_, 1e-5f);
    return curveMin_ + (curveOrigin_.y + curveSize_.y - 8 - y) / (curveSize_.y - 16) * range;
}

void AnimationWindow::drawCurves(ImVec2 o, ImVec2 size) {
    curveOrigin_ = o;
    curveSize_ = size;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    dl->AddRectFilled(o, ImVec2(o.x + size.x, o.y + size.y), ui::color(ui::Role::Canvas));
    std::vector<int> tracks = selectedTracks_;
    if (tracks.empty())
        for (const Row& r : rows_)
            if (r.track >= 0 && r.curve < 0) tracks.push_back(r.track);
    // the value range: fitted to what is shown (F), or 0..1 per curve when normalized
    struct Shown {
        int track, curve;
        float lo, hi;
    };
    std::vector<Shown> shown;
    for (int t : tracks) {
        const SourceTrack& track = clip_.tracks[static_cast<size_t>(t)];
        if (track.hidden) continue;
        for (size_t c = 0; c < track.curves.size(); ++c) {
            const Curve& curve = track.curves[c];
            if (curve.empty()) continue;
            float lo = 1e30f, hi = -1e30f;
            for (int i = 0; i <= 64; ++i) {
                const float v = curve.evaluate(clip_.length * static_cast<float>(i) / 64.0f);
                lo = std::min(lo, v), hi = std::max(hi, v);
            }
            for (const CurveKey& k : curve.keys) lo = std::min(lo, k.value), hi = std::max(hi, k.value);
            shown.push_back({t, static_cast<int>(c), lo, hi});
        }
    }
    if (fitCurves_ && !shown.empty()) {
        float lo = 1e30f, hi = -1e30f;
        for (const Shown& s : shown) lo = std::min(lo, s.lo), hi = std::max(hi, s.hi);
        if (normalize_) lo = 0, hi = 1;
        const float pad = std::max((hi - lo) * 0.1f, 0.05f);
        curveMin_ = lo - pad;
        curveMax_ = hi + pad;
        fitCurves_ = false;
    }
    auto norm = [&](const Shown& s, float v) { return normalize_ ? (s.hi - s.lo > 1e-6f ? (v - s.lo) / (s.hi - s.lo) : 0.5f) : v; };
    auto denorm = [&](const Shown& s, float n) { return normalize_ ? s.lo + n * (s.hi - s.lo) : n; };
    dl->PushClipRect(o, ImVec2(o.x + size.x, o.y + size.y), true);
    // horizontal grid
    const float range = curveMax_ - curveMin_;
    const float raw = range / 6.0f;
    const float mag = std::pow(10.0f, std::floor(std::log10(std::max(raw, 1e-6f))));
    const float step = raw / mag < 2 ? 2 * mag : raw / mag < 5 ? 5 * mag : 10 * mag;
    for (float v = std::ceil(curveMin_ / step) * step; v <= curveMax_; v += step) {
        const float y = valueToY(v);
        dl->AddLine(ImVec2(o.x, y), ImVec2(o.x + size.x, y), std::fabs(v) < step * 0.01f ? ui::color(ui::Role::GridMajor) : ui::color(ui::Role::Grid));
        char label[24];
        std::snprintf(label, sizeof(label), "%g", v);
        dl->AddText(ImVec2(o.x + 3, y - 14), ui::color(ui::Role::TextDim), label);
    }
    dl->AddRectFilled(ImVec2(timeToX(clip_.length), o.y), ImVec2(o.x + size.x, o.y + size.y), ui::color(ui::Role::Shade));
    // curves and keys
    int hitShown = -1, hitKey = -1, hitHandle = 0;  // handle: -1 in, +1 out
    for (size_t si = 0; si < shown.size(); ++si) {
        const Shown& s = shown[si];
        const SourceTrack& track = clip_.tracks[static_cast<size_t>(s.track)];
        const Curve& curve = track.curves[static_cast<size_t>(s.curve)];
        const ImU32 color = curveColor(s.curve);
        ImVec2 prev;
        for (float x = o.x; x <= o.x + size.x; x += 2.0f) {
            const float t = std::clamp(xToTime(x), 0.0f, clip_.length);
            const ImVec2 pt(x, valueToY(norm(s, curve.evaluate(t))));
            if (x > o.x) dl->AddLine(prev, pt, color, 1.5f);
            prev = pt;
        }
        for (size_t k = 0; k < curve.keys.size(); ++k) {
            const CurveKey& key = curve.keys[k];
            const ImVec2 kp(timeToX(key.time), valueToY(norm(s, key.value)));
            const bool sel = selected({s.track, s.curve, static_cast<int>(k)});
            dl->AddCircleFilled(kp, sel ? 5.0f : 4.0f, sel ? ui::color(ui::Role::Highlight) : color);
            if (std::fabs(io.MousePos.x - kp.x) < 6 && std::fabs(io.MousePos.y - kp.y) < 6) hitShown = static_cast<int>(si), hitKey = static_cast<int>(k), hitHandle = 0;
            if (!sel || key.interpolation != Interpolation::Cubic || normalize_) continue;
            // tangent handles: 50 px along the slope
            for (int side : {-1, 1}) {
                const float slope = side < 0 ? key.inTangent : key.outTangent;
                const float dx = pxPerSecond_, dy = -slope * (curveSize_.y - 16) / std::max(range, 1e-5f);
                const float len = std::sqrt(dx * dx + dy * dy);
                const ImVec2 hp(kp.x + side * dx / len * 50.0f, kp.y + side * dy / len * 50.0f);
                dl->AddLine(kp, hp, ui::color(ui::Role::Handle, 0.6f));
                dl->AddCircle(hp, 4.0f, ui::color(ui::Role::Handle));
                if (std::fabs(io.MousePos.x - hp.x) < 6 && std::fabs(io.MousePos.y - hp.y) < 6) hitShown = static_cast<int>(si), hitKey = static_cast<int>(k), hitHandle = side;
            }
        }
    }
    dl->PopClipRect();
    if (shown.empty()) dl->AddText(ImVec2(o.x + 12, o.y + 12), ui::color(ui::Role::TextDim), tr("Select tracks on the left to see their curves (F: fit, Tab: dopesheet)."));

    ImGui::SetCursorScreenPos(o);
    ImGui::InvisibleButton("##curveCanvas", size);
    const bool hovered = ImGui::IsItemHovered();
    if (hovered && io.MouseWheel != 0 && !io.KeyCtrl) {  // the wheel zooms the values around the mouse
        const float at = yToValue(io.MousePos.y);
        const float k = io.MouseWheel > 0 ? 1.0f / 1.15f : 1.15f;
        curveMin_ = at - (at - curveMin_) * k;
        curveMax_ = at + (curveMax_ - at) * k;
    }
    if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0)) {
        const float dv = io.MouseDelta.y / (curveSize_.y - 16) * (curveMax_ - curveMin_);
        curveMin_ += dv, curveMax_ += dv;
    }
    if (ImGui::IsItemActivated()) {
        dragStart_ = io.MousePos;
        if (hitKey >= 0) {
            const Shown& s = shown[static_cast<size_t>(hitShown)];
            const KeyRef ref{s.track, s.curve, hitKey};
            if (hitHandle == 0 && !selected(ref)) {
                if (!io.KeyCtrl && !io.KeyShift) selection_.clear();
                selection_.push_back(ref);
            }
            dragKey_ = ref;
            drag_ = hitHandle < 0 ? Drag::TangentIn : hitHandle > 0 ? Drag::TangentOut : Drag::CurveKey;
            dragOriginal_.clear();
            for (const KeyRef& k : selection_)
                dragOriginal_.push_back(clip_.tracks[static_cast<size_t>(k.track)].curves[static_cast<size_t>(k.curve)].keys[static_cast<size_t>(k.key)]);
        } else {
            drag_ = Drag::Box;
            if (!io.KeyCtrl && !io.KeyShift) selection_.clear();
        }
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2)) {
        if (drag_ == Drag::CurveKey) {
            // the selected keys move by the mouse: time (kept between neighbours), value
            const float dt = (io.MousePos.x - dragStart_.x) / pxPerSecond_;
            const float dv = (dragStart_.y - io.MousePos.y) / (curveSize_.y - 16) * (curveMax_ - curveMin_);
            for (size_t i = 0; i < selection_.size() && i < dragOriginal_.size(); ++i) {
                const KeyRef& k = selection_[i];
                SourceTrack& t = clip_.tracks[static_cast<size_t>(k.track)];
                if (t.locked) continue;
                Curve& c = t.curves[static_cast<size_t>(k.curve)];
                CurveKey& key = c.keys[static_cast<size_t>(k.key)];
                const float lo = k.key > 0 ? c.keys[static_cast<size_t>(k.key - 1)].time + 1e-3f : 0.0f;
                const float hi = k.key + 1 < static_cast<int>(c.keys.size()) ? c.keys[static_cast<size_t>(k.key + 1)].time - 1e-3f : 1e9f;
                key.time = std::clamp(snapTime(dragOriginal_[i].time + dt), lo, std::max(lo, hi));
                float scale = 1.0f;
                if (normalize_)
                    for (const Shown& s : shown)
                        if (s.track == k.track && s.curve == k.curve) scale = s.hi - s.lo;
                key.value = dragOriginal_[i].value + dv * scale;
                c.updateTangents();
            }
            preview_.setClip(clip_);
            doc_.changed(tr("Move Keys"));
        } else if (drag_ == Drag::TangentIn || drag_ == Drag::TangentOut) {
            SourceTrack& t = clip_.tracks[static_cast<size_t>(dragKey_.track)];
            CurveKey& key = t.curves[static_cast<size_t>(dragKey_.curve)].keys[static_cast<size_t>(dragKey_.key)];
            const ImVec2 kp(timeToX(key.time), valueToY(key.value));
            float dx = io.MousePos.x - kp.x, dy = kp.y - io.MousePos.y;
            if (drag_ == Drag::TangentIn) dx = -dx, dy = -dy;
            if (dx < 1.0f) dx = 1.0f;
            const float slope = (dy / (curveSize_.y - 16) * (curveMax_ - curveMin_)) / (dx / pxPerSecond_);
            if (key.tangent != TangentMode::Broken) {
                key.tangent = TangentMode::Free;
                key.inTangent = key.outTangent = slope;
            } else if (drag_ == Drag::TangentIn) {
                key.inTangent = slope;
            } else {
                key.outTangent = slope;
            }
            preview_.setClip(clip_);
            doc_.changed(tr("Tangent"));
        }
    }
    if (ImGui::IsItemDeactivated()) {
        if (drag_ == Drag::Box && std::fabs(io.MousePos.x - dragStart_.x) < 3 && std::fabs(io.MousePos.y - dragStart_.y) < 3) {
            time_ = snapTime(std::clamp(xToTime(io.MousePos.x), 0.0f, clip_.length));  // a click: the cursor goes there
            playing_ = false;
        } else if (drag_ == Drag::Box) {
            const float t0 = xToTime(std::min(dragStart_.x, io.MousePos.x)), t1 = xToTime(std::max(dragStart_.x, io.MousePos.x));
            const float v0 = yToValue(std::max(dragStart_.y, io.MousePos.y)), v1 = yToValue(std::min(dragStart_.y, io.MousePos.y));
            for (const Shown& s : shown) {
                const Curve& c = clip_.tracks[static_cast<size_t>(s.track)].curves[static_cast<size_t>(s.curve)];
                for (size_t k = 0; k < c.keys.size(); ++k) {
                    const float v = norm(s, c.keys[k].value);
                    if (c.keys[k].time >= t0 && c.keys[k].time <= t1 && v >= v0 && v <= v1 && !selected({s.track, s.curve, static_cast<int>(k)}))
                        selection_.push_back({s.track, s.curve, static_cast<int>(k)});
                }
            }
        }
        if (drag_ != Drag::None) changed("Edit Curve");
        drag_ = Drag::None;
    }
    if (drag_ == Drag::Box && ImGui::IsItemActive())
        dl->AddRect(ImVec2(std::min(dragStart_.x, io.MousePos.x), std::min(dragStart_.y, io.MousePos.y)),
                    ImVec2(std::max(dragStart_.x, io.MousePos.x), std::max(dragStart_.y, io.MousePos.y)), ui::color(ui::Role::Accent, 0.9f));
    if (ImGui::BeginPopupContextItem("##curveMenu")) {
        if (ImGui::BeginMenu(tr("Interpolation"), !selection_.empty())) {
            for (int i = 0; i < 3; ++i)
                if (ImGui::MenuItem(tr(interpolationName(static_cast<Interpolation>(i))))) {
                    for (const KeyRef& k : selection_)
                        clip_.tracks[static_cast<size_t>(k.track)].curves[static_cast<size_t>(k.curve)].keys[static_cast<size_t>(k.key)].interpolation = static_cast<Interpolation>(i);
                    changed("Interpolation");
                }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(tr("Tangents"), !selection_.empty())) {
            for (int i = 0; i < 4; ++i)
                if (ImGui::MenuItem(tr(tangentModeName(static_cast<TangentMode>(i))))) {
                    for (const KeyRef& k : selection_) {
                        Curve& c = clip_.tracks[static_cast<size_t>(k.track)].curves[static_cast<size_t>(k.curve)];
                        c.keys[static_cast<size_t>(k.key)].tangent = static_cast<TangentMode>(i);
                        c.updateTangents();
                    }
                    changed("Tangents");
                }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem(tr("Fit the view"), "F")) fitCurves_ = true;
        if (ImGui::MenuItem(tr("Normalize"), nullptr, normalize_)) normalize_ = !normalize_, fitCurves_ = true;
        if (ImGui::MenuItem(tr("Delete keys"), "Del", false, !selection_.empty())) deleteSelection();
        ImGui::EndPopup();
    }
}

// ============================================================================ side panel

void AnimationWindow::drawSidePanel() {
    bool edited = false;
    if (selectedEvent_ >= 0 && selectedEvent_ < static_cast<int>(clip_.events.size())) {
        ClipEvent& e = clip_.events[static_cast<size_t>(selectedEvent_)];
        ImGui::SeparatorText(tr("Event"));
        char name[64];
        std::strncpy(name, e.name.c_str(), sizeof(name) - 1);
        name[sizeof(name) - 1] = 0;
        if (ImGui::InputText(tr("Name"), name, sizeof(name))) e.name = name, e.nameHash = nameHash(e.name), edited = true;
        edited |= ImGui::DragFloat(tr("Time (s)"), &e.time, 0.01f, 0.0f, clip_.length, "%.3f");
        edited |= ImGui::Checkbox(tr("Gameplay (server)"), &e.server);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("On: a gameplay event, emitted on the server (damage, ...). Off: cosmetic, emitted on clients (footsteps, sounds)."));
        edited |= ImGui::DragFloat(tr("Value"), &e.value, 0.05f);
        char text[64];
        std::strncpy(text, e.text.c_str(), sizeof(text) - 1);
        text[sizeof(text) - 1] = 0;
        if (ImGui::InputText(tr("Text"), text, sizeof(text))) e.text = text, edited = true;
        ui::hint(tr("Game code: [Handler] void OnAnimation(in AnimationEvent e) - e.Name, e.Value, e.Text, e.Clip."));
    } else if (selectedMarker_ >= 0 && selectedMarker_ < static_cast<int>(clip_.markers.size())) {
        ClipMarker& m = clip_.markers[static_cast<size_t>(selectedMarker_)];
        ImGui::SeparatorText(tr("Marker"));
        char name[64];
        std::strncpy(name, m.name.c_str(), sizeof(name) - 1);
        name[sizeof(name) - 1] = 0;
        if (ImGui::InputText(tr("Name"), name, sizeof(name))) m.name = name, m.nameHash = nameHash(m.name), edited = true;
        edited |= ImGui::DragFloat(tr("Time (s)"), &m.time, 0.01f, 0.0f, clip_.length, "%.3f");
    } else if (selection_.empty() && selectedTracks_.size() == 1 && clip_.base.valid() && selectedTracks_[0] < static_cast<int>(clip_.tracks.size())) {
        drawTrackSettings(selectedTracks_[0]);
    } else if (!selection_.empty()) {
        ImGui::SeparatorText(selection_.size() == 1 ? tr("Key") : tr("Keys"));
        if (selection_.size() > 1) ImGui::Text("%s: %zu", tr("Selected"), selection_.size());
        const KeyRef& first = selection_.front();
        SourceTrack& track = clip_.tracks[static_cast<size_t>(first.track)];
        CurveKey& key = track.curves[static_cast<size_t>(first.curve)].keys[static_cast<size_t>(first.key)];
        ImGui::TextDisabled("%s %s", track.displayName().c_str(), track.curves.size() > 1 ? kAxisNames[std::min(first.curve, 3)] : "");
        if (selection_.size() == 1) {
            float t = key.time, v = key.value;
            if (ImGui::DragFloat(tr("Time (s)"), &t, 0.005f, 0.0f, 1e6f, "%.3f")) key.time = std::max(0.0f, t), edited = true;
            if (ImGui::IsItemDeactivatedAfterEdit()) sortKeys();
            if (!track.isBone() && track.type == PropertyType::Asset) {
                ImGui::Text("%s: %s", tr("Asset"), context_.assets().displayName(key.asset).c_str());
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
                        std::memcpy(&key.asset, p->Data, sizeof(AssetId));
                        edited = true;
                    }
                    ImGui::EndDragDropTarget();
                }
            } else if (ImGui::DragFloat(tr("Value"), &v, 0.01f)) {
                key.value = v;
                track.curves[static_cast<size_t>(first.curve)].updateTangents();
                edited = true;
            }
        }
        int interp = static_cast<int>(key.interpolation);
        const char* interps[] = {tr("constant"), tr("linear"), tr("cubic")};
        if (ImGui::Combo(tr("Interpolation"), &interp, interps, 3)) {
            for (const KeyRef& k : selection_)
                clip_.tracks[static_cast<size_t>(k.track)].curves[static_cast<size_t>(k.curve)].keys[static_cast<size_t>(k.key)].interpolation = static_cast<Interpolation>(interp);
            edited = true;
        }
        int mode = static_cast<int>(key.tangent);
        const char* modes[] = {tr("clamped"), tr("auto"), tr("free"), tr("broken")};
        if (ImGui::Combo(tr("Tangents"), &mode, modes, 4)) {
            for (const KeyRef& k : selection_) {
                Curve& c = clip_.tracks[static_cast<size_t>(k.track)].curves[static_cast<size_t>(k.curve)];
                c.keys[static_cast<size_t>(k.key)].tangent = static_cast<TangentMode>(mode);
                c.updateTangents();
            }
            edited = true;
        }
        if (selection_.size() == 1 && (key.tangent == TangentMode::Free || key.tangent == TangentMode::Broken)) {
            edited |= ImGui::DragFloat(tr("In tangent"), &key.inTangent, 0.05f);
            if (key.tangent == TangentMode::Free) key.outTangent = key.inTangent;
            if (key.tangent == TangentMode::Broken) edited |= ImGui::DragFloat(tr("Out tangent"), &key.outTangent, 0.05f);
            edited |= ImGui::SliderFloat(tr("In weight"), &key.inWeight, 0.0f, 1.0f, "%.2f");
            edited |= ImGui::SliderFloat(tr("Out weight"), &key.outWeight, 0.0f, 1.0f, "%.2f");
        }
    } else {
        ImGui::SeparatorText(tr("Clip"));
        if (clip_.base.valid()) {
            ImGui::TextColored(ui::colorVec(ui::Role::Info), "%s", trf("Correction layer over {} ({})", clip_.base.clip, context_.assets().displayName(clip_.base.model)).c_str());
            ui::hint(tr("The tracks change the imported clip; a new import of the file keeps them. Tools > Save as new clip bakes both into a clip of its own."));
        }
        char name[64];
        std::strncpy(name, clip_.name.c_str(), sizeof(name) - 1);
        name[sizeof(name) - 1] = 0;
        if (ImGui::InputText(tr("Name"), name, sizeof(name))) clip_.name = name, edited = true;
        if (ImGui::DragFloat(tr("Length (s)"), &clip_.length, 0.01f, 0.05f, 3600.0f, "%.3f")) clip_.length = std::max(0.05f, clip_.length), edited = true;
        int rate = clip_.sampleRate >= 60.0f ? 1 : 0;
        const char* rates[] = {"30", "60"};
        if (ImGui::Combo(tr("Samples / s"), &rate, rates, 2)) clip_.sampleRate = rate ? 60.0f : 30.0f, edited = true;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How often the compiled clip is sampled: 30 is enough for most, 60 for fast motion."));
        edited |= ImGui::Checkbox(tr("Loop"), &clip_.loop);
        int after = clip_.restoreAfter ? 1 : 0;
        const char* afters[] = {tr("keep"), tr("restore")};
        if (ImGui::Combo(tr("After end"), &after, afters, 2)) clip_.restoreAfter = after == 1, edited = true;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("What fields the clip drove do when it stops: keep its last values, or go back to their own."));
        edited |= ImGui::SliderFloat(tr("Event weight"), &clip_.eventWeight, 0.0f, 1.0f, "%.2f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("When clips are mixed, this clip's events come only while it weighs at least this much."));
        ImGui::BeginDisabled(clip_.base.valid());  // a correction layer is a whole clip
        edited |= ImGui::Checkbox(tr("Additive"), &clip_.additive);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", tr("The clip's bones become their change from a reference pose: an additive layer of an Animator adds it to what plays under it (breathing, leaning, a flinch)."));
        if (clip_.additive) {
            // the reference: the clip's own first frame, or a clip of the entity's model at a time
            const uint64_t model = poseModel();
            std::string current = clip_.additiveReference.valid() ? clip_.additiveReference.clip : std::string(tr("(its first frame)"));
            ImGui::SetNextItemWidth(170);
            if (ImGui::BeginCombo(tr("Reference"), current.c_str())) {
                if (ImGui::Selectable(tr("(its first frame)"), !clip_.additiveReference.valid())) clip_.additiveReference = {}, edited = true;
                if (auto set = model ? AnimationAssets::instance().clips(model, ClipLoad::Metadata) : nullptr)
                    for (const AnimationClip& c : set->clips)
                        if (ImGui::Selectable(c.name.c_str(), clip_.additiveReference.model == model && clip_.additiveReference.clip == c.name))
                            clip_.additiveReference = {model, c.name}, edited = true;
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The pose the change is measured from: usually the idle the layer plays over."));
            if (clip_.additiveReference.valid()) {
                ImGui::SetNextItemWidth(170);
                ImGui::DragFloat(tr("Reference time (s)"), &clip_.additiveTime, 0.01f, 0.0f, 600.0f, "%.2f");
                edited |= ImGui::IsItemDeactivatedAfterEdit();
            }
        }
        ImGui::Spacing();
        ImGui::TextDisabled("%s: %zu   %s: %zu", tr("Tracks"), clip_.tracks.size(), tr("Events"), clip_.events.size());
        // tracks whose part this entity's tree does not have
        if (root_ != kInvalidEntity) {
            World& world = context_.editWorld();
            int missing = 0, byName = 0;
            for (const SourceTrack& t : clip_.tracks) {
                if (t.isBone() || findTarget(world, root_, t.target) != kInvalidEntity) continue;
                ++missing;
                for (EntityId e : entityTree(world, root_))
                    if (!t.label.empty() && entityName(world, e) == t.label) ++byName;
            }
            if (missing) {
                ui::helpBox(trf("{} tracks have no part in this entity's tree (yellow): right-click a track to assign one.", missing).c_str(), 1);
                if (byName && ui::button(tr("Assign by name"))) {
                    for (const SourceTrack& t : clip_.tracks) {
                        if (t.isBone() || findTarget(world, root_, t.target) != kInvalidEntity) continue;
                        for (EntityId e : entityTree(world, root_))
                            if (e != root_ && !t.label.empty() && entityName(world, e) == t.label) {
                                static_cast<AnimationTarget*>(world.add(world.registry().idOf(kAnimationTargetName), e))->id = t.target;
                                break;
                            }
                    }
                    context_.markSceneChanged();
                    rowsDirty_ = true;
                }
            }
        }
        for (const std::string& p : clip_.validate()) ui::helpBox(p.c_str(), 2);
        ImGui::Spacing();
        ui::hint(tr("Space: play  ,/.: frame  K: key  Del: delete  Ctrl+C/V/D  Tab: curves  F: fit  Ctrl+wheel: zoom  Alt+drag: scale keys"));
    }
    if (edited) {
        doc_.changed();
        preview_.setClip(clip_);
        rowsDirty_ = true;
    }
    ImGui::Spacing();
    drawPosePanel();
}

// ============================================================================ Add Property

void AnimationWindow::drawAddProperty() {
    if (!ImGui::BeginPopup("##add")) return;
    World& world = context_.editWorld();
    if (root_ == kInvalidEntity) {
        ImGui::TextDisabled("%s", tr("Select an entity in the scene first."));
        ImGui::EndPopup();
        return;
    }
    const ComponentRegistry& reg = world.registry();
    for (EntityId e : entityTree(world, root_)) {
        if (!ImGui::BeginMenu((entityName(world, e) + (e == root_ ? std::string(" ") + tr("(this entity)") : std::string())).c_str())) continue;
        if (const auto* list = world.componentsOf(e)) {
            std::vector<ComponentId> sorted(*list);
            std::sort(sorted.begin(), sorted.end(), [&](ComponentId a, ComponentId b) { return reg.get(a).name < reg.get(b).name; });
            for (ComponentId c : sorted) {
                const ComponentDesc& desc = reg.get(c);
                if (!animatableComponent(desc.name)) continue;
                std::vector<std::pair<const FieldDesc*, PropertyType>> fields;
                for (const FieldDesc& f : desc.fields) {
                    PropertyType type;
                    if (animatableField(desc.name, f, type)) fields.emplace_back(&f, type);
                }
                if (fields.empty()) continue;
                const std::string short_ = desc.name.substr(desc.name.find_last_of('.') == std::string::npos ? 0 : desc.name.find_last_of('.') + 1);
                if (!ImGui::BeginMenu(short_.c_str())) continue;
                for (const auto& [f, type] : fields) {
                    if (type == PropertyType::Vec3) {
                        if (ImGui::BeginMenu(f->name.c_str())) {
                            if (ImGui::MenuItem(tr("all axes"))) addFieldTrack(e, desc.name, f->name, -1, type), changed("Add Track");
                            for (int a = 0; a < 3; ++a)
                                if (ImGui::MenuItem(kAxisNames[a])) addFieldTrack(e, desc.name, f->name, a, PropertyType::Axis), changed("Add Track");
                            ImGui::EndMenu();
                        }
                    } else if (ImGui::MenuItem(f->name.c_str(), propertyTypeName(type))) {
                        addFieldTrack(e, desc.name, f->name, -1, type);
                        changed("Add Track");
                    }
                }
                ImGui::EndMenu();
            }
        }
        ImGui::EndMenu();
    }
    if (const Skeleton* s = preview_.skeleton()) {
        ImGui::Separator();
        if (ImGui::BeginMenu(tr("Bones"))) {
            static char filter[64] = {};
            {
                UndoService::Ignore ignore;
                ImGui::InputTextWithHint("##boneFilter", tr("Search bones"), filter, sizeof(filter));
            }
            const std::string f = lower(filter);
            ImGui::BeginChild("##bones", ImVec2(260, 300));
            for (const Bone& b : s->bones) {
                if (!f.empty() && lower(b.name).find(f) == std::string::npos) continue;
                if (ImGui::BeginMenu(b.name.c_str())) {
                    for (int ch = 0; ch < 3; ++ch)
                        if (ImGui::MenuItem(tr(boneChannelName(static_cast<BoneChannel>(ch))))) {
                            addBoneTrack(b.name, static_cast<BoneChannel>(ch));
                            expanded_.push_back("#bones");
                            changed("Add Track");
                        }
                    ImGui::EndMenu();
                }
            }
            ImGui::EndChild();
            ImGui::EndMenu();
        }
    }
    ImGui::EndPopup();
}

// ============================================================================ play mode

void AnimationWindow::drawPlayMode() {
    World* world = context_.viewedWorld();
    ClientHost* client = context_.viewedClient();
    const EntityId selected = context_.selectedEntity();
    {
        UndoService::Ignore ignore;
        ImGui::Checkbox(tr("Follow the selection"), &follow_);
    }
    if (follow_ || followed_ == kInvalidEntity) followed_ = selected;
    const EntityId e = followed_;
    if (!world || e == kInvalidEntity || !world->alive(e)) {
        ui::emptyState(tr("Play mode"), tr("Select an animated entity to see what plays on it (read-only)."), ui::Icon::Animation);
        return;
    }
    ImGui::Text("%s  #%u  (%s)", entityName(*world, e).c_str(), e, client ? tr("client") : tr("server"));
    if (const auto* p = static_cast<const AnimationPlayer*>(world->get(world->registry().idOf(kAnimationPlayerName), e)))
        ImGui::TextDisabled("AnimationPlayer: %s %s, %s %u, %s %.2f", p->clip[0] ? p->clip : "-", context_.assets().displayName(p->clips).c_str(), tr("start tick"),
                            p->startTick, tr("speed"), p->speed);
    if (const auto* a = static_cast<const Animator*>(world->get(world->registry().idOf(kAnimatorName), e)))
        ImGui::TextDisabled("Animator: %s, %s %u", context_.assets().displayName(a->controller).c_str(), tr("start tick"), a->startTick);
    if (client) {
        AnimationSystem* system = AnimationSystem::forWorld(*world);
        AnimationSystem::Playing info;
        if (!system || !system->playing(e, info)) {
            ImGui::TextDisabled("%s", tr("Nothing plays on it."));
            return;
        }
        ImGui::SeparatorText(tr("Now"));
        ImGui::Text("%s", info.current.c_str());
        char overlay[48];
        std::snprintf(overlay, sizeof(overlay), "%.2f / %.2f s", info.time, info.length);
        ImGui::ProgressBar(info.length > 0 ? info.time / info.length : 0.0f, ImVec2(-1, 0), overlay);
        if (!info.previous.empty()) {
            ImGui::Text("%s %s  (%s %.2f)", tr("fading from / to"), info.previous.c_str(), tr("weight"), info.weight);
            ImGui::ProgressBar(info.weight, ImVec2(-1, 0), "");
        }
        for (const auto& [name, w] : info.parts) {
            ImGui::ProgressBar(w, ImVec2(120, 0), "");
            ImGui::SameLine();
            ImGui::TextUnformatted(name.c_str());
        }
    } else {
        // the server's view: the clip's time as the server counts it, the animator's state
        const AnimationServerSystem* system = nullptr;
        if (PlaySession* session = context_.playSession())
            for (const auto& instance : session->server().instances())
                if (&instance->world() == world) system = instance->findSystem<AnimationServerSystem>();
        if (system) {
            ImGui::SeparatorText(tr("Now"));
            if (const double t = system->clipTime(e); t >= 0.0) ImGui::Text("%s %.3f s", tr("clip time (server)"), t);
            if (const MachineState* m = system->machine(e); m && system->controller(e) && m->state >= 0) {
                const AnimatorController& c = *system->controller(e);
                ImGui::Text("%s: %s  (%.2f)", tr("State"), c.states[static_cast<size_t>(m->state)].name.c_str(), m->time);
                if (m->next >= 0) ImGui::Text("%s %s  (%.0f%%)", tr("fading to"), c.states[static_cast<size_t>(m->next)].name.c_str(), m->fadeDuration > 0 ? m->fade / m->fadeDuration * 100.0f : 100.0f);
            }
        }
        ui::hint(tr("The server poses nothing: it knows the clip's time, the animator's state and the fields it computes. Pick a client in the Game view to see poses."));
    }
}

// ============================================================================ bones in the Scene view

void AnimationWindow::sceneOverlay(const SceneOverlay& view) {
    if (!visible_ || playMode_ || !showBones_ || !preview_.active() || view.world != &context_.editWorld()) return;
    const Skeleton* s = preview_.skeleton();
    if (!s) return;
    std::vector<Mat34> model;
    localToModel(*s, preview_.pose(), model);
    const Mat34 root = preview_.rootMatrix();
    for (size_t b = 0; b < s->bones.size(); ++b) {
        const Vec3 p = (root * model[b]).translation();
        const int parent = s->bones[b].parent;
        const bool sel = static_cast<int>(b) == selectedBone_;
        if (parent >= 0) {
            // a bone: a narrow diamond from the parent's joint to this one
            const Vec3 a = (root * model[static_cast<size_t>(parent)]).translation();
            ImVec2 sa, sb;
            const ImU32 color = sel ? ui::overlayColor(ui::Hue::Amber) : ui::overlayColor(ui::Hue::Sky, 0.78f);
            if (view.project(a, sa) && view.project(p, sb)) {
                const float dx = sb.x - sa.x, dy = sb.y - sa.y, len = std::sqrt(dx * dx + dy * dy);
                if (len > 1.0f) {
                    const float w = std::min(len * 0.12f, 6.0f);
                    const ImVec2 mid(sa.x + dx * 0.2f, sa.y + dy * 0.2f), n(-dy / len * w, dx / len * w);
                    const ImVec2 pts[4] = {sa, ImVec2(mid.x + n.x, mid.y + n.y), sb, ImVec2(mid.x - n.x, mid.y - n.y)};
                    view.draw->AddConvexPolyFilled(pts, 4, (color & 0x00FFFFFF) | 0x50000000);
                    view.draw->AddQuad(pts[0], pts[1], pts[2], pts[3], color, sel ? 2.0f : 1.0f);
                }
            } else {
                view.line(a, p, color, sel ? 3.0f : 1.5f);
            }
        }
        ImVec2 sp;
        if (view.project(p, sp)) view.draw->AddCircleFilled(sp, sel ? 5.0f : 3.0f, sel ? ui::overlayColor(ui::Hue::Amber) : ui::overlayColor(ui::Hue::Sky, 0.9f));
    }
    drawPoseOverlay(view);
}

void AnimationWindow::sceneTool(SceneToolInput& view) {
    if (!visible_ || playMode_ || !showBones_ || !preview_.active() || !loaded_ || view.world != &context_.editWorld()) return;
    const Skeleton* s = preview_.skeleton();
    if (!s) return;
    const ImGuiIO& io = ImGui::GetIO();
    std::vector<Mat34> model;
    localToModel(*s, preview_.pose(), model);
    const Mat34 root = preview_.rootMatrix();
    if (!ImGuizmo::IsOver() && pickOnTrajectory(view)) return;
    // a click near a joint picks the bone
    if (view.hovered && !view.flying && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGuizmo::IsOver()) {
        int best = -1;
        float bestD = 9.0f * 9.0f;
        for (size_t b = 0; b < s->bones.size(); ++b) {
            ImVec2 sp;
            if (!view.project((root * model[b]).translation(), sp)) continue;
            const float dx = sp.x - io.MousePos.x, dy = sp.y - io.MousePos.y;
            if (dx * dx + dy * dy < bestD) bestD = dx * dx + dy * dy, best = static_cast<int>(b);
        }
        if (best >= 0) {
            selectedBone_ = best;
            view.captureMouse = true;
        }
    }
    if (selectedBone_ < 0 || static_cast<size_t>(selectedBone_) >= s->bones.size()) return;
    view.hideGizmo = true;  // the bone's gizmo instead of the entity's
    const Bone& bone = s->bones[static_cast<size_t>(selectedBone_)];
    const SourceTrack* rotTrack = clip_.findBone(bone.name, BoneChannel::Rotation) >= 0 ? &clip_.tracks[static_cast<size_t>(clip_.findBone(bone.name, BoneChannel::Rotation))] : nullptr;
    if (rotTrack && rotTrack->locked) return;
    if (!gizmoActive_) gizmoMatrix_ = toMat4(root * model[static_cast<size_t>(selectedBone_)]);
    ImGuizmo::SetOrthographic(false);
    ImGuizmo::SetDrawlist(view.draw);
    ImGuizmo::SetRect(view.origin.x, view.origin.y, view.size.x, view.size.y);
    const ImGuizmo::OPERATION op = view.gizmoOperation == 0 ? ImGuizmo::TRANSLATE : view.gizmoOperation == 2 ? ImGuizmo::SCALE : ImGuizmo::ROTATE;
    const bool changedNow = ImGuizmo::Manipulate(&view.view.m[0][0], &view.projectionGL.m[0][0], op, ImGuizmo::LOCAL, &gizmoMatrix_.m[0][0]);
    const bool using_ = ImGuizmo::IsUsing();
    if (using_ || ImGuizmo::IsOver()) view.captureMouse = true;
    if (changedNow && using_ && op == ImGuizmo::TRANSLATE && ik_ && bone.parent >= 0) {
        // IK: the bone goes where the gizmo is, the bones above it turn
        std::vector<int> moved = ikChain(selectedBone_, ikLength_);
        if (poseByIk(selectedBone_, inverse(root).point(toMat34(gizmoMatrix_).translation()))) {
            preview_.setClip(clip_);
            preview_.show(time_);
            moved.push_back(selectedBone_);
            applyPins(moved);
            posed("IK");
        }
    } else if (changedNow && using_) {
        // the bone's new local transform: relative to its parent as shown now
        const int parent = bone.parent;
        const Mat34 parentWorld = parent >= 0 ? root * model[static_cast<size_t>(parent)] : root;
        BoneTransform local = decompose(inverse(parentWorld) * toMat34(gizmoMatrix_));
        BoneTransform base;
        const bool layered = baseBone(bone.name, time_, base);  // a correction layer: keys are offsets from the base
        if (layered) {
            local.rotation = normalize(conjugate(base.rotation) * local.rotation);
            local.translation = local.translation - base.translation;
            local.scale = {base.scale.x != 0 ? local.scale.x / base.scale.x : 1.0f, base.scale.y != 0 ? local.scale.y / base.scale.y : 1.0f,
                           base.scale.z != 0 ? local.scale.z / base.scale.z : 1.0f};
        }
        if (op == ImGuizmo::ROTATE) {
            const int t = addBoneTrack(bone.name, BoneChannel::Rotation);
            float near[3];
            trackValues(clip_.tracks[static_cast<size_t>(t)], time_, near);
            const Vec3 e = quatToEuler(local.rotation, {near[0], near[1], near[2]});
            const float v[3] = {e.x, e.y, e.z};
            setKeyAtTime(t, v, 3);
        } else if (op == ImGuizmo::TRANSLATE) {
            const int t = addBoneTrack(bone.name, BoneChannel::Position);
            const float v[3] = {local.translation.x, local.translation.y, local.translation.z};
            setKeyAtTime(t, v, 3);
        } else {
            const int t = addBoneTrack(bone.name, BoneChannel::Scale);
            const float v[3] = {local.scale.x, local.scale.y, local.scale.z};
            setKeyAtTime(t, v, 3);
        }
        preview_.setClip(clip_);
        preview_.show(time_);
        applyPins({selectedBone_});
        posed("Pose Bone");
    }
    gizmoActive_ = using_;
    // the bone's name next to it
    ImVec2 sp;
    if (view.project((root * model[static_cast<size_t>(selectedBone_)]).translation(), sp)) view.draw->AddText(ImVec2(sp.x + 8, sp.y - 18), ui::overlayColor(ui::Hue::Yellow), bone.name.c_str());
}

}  // namespace me::editor
