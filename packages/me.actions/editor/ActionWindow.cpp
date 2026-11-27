#include <algorithm>
#include <cmath>
#include <fstream>

#include "ActionEditorShared.h"
#include "me/actions/Actions.h"
#include "me/core/Log.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/Colors.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"
#include "me/runtime/ProjectSettings.h"
#include "me/rendering/RenderComponents.h"
#include "me/world/Builtins.h"
#include "me/world/World.h"

#ifdef ME_ACTIONS_BAKE
#include "me/animation/AnimationClip.h"
#include "me/animation/AnimationSystem.h"
#endif

namespace me::actions {

namespace fs = std::filesystem;
using nlohmann::json;
using namespace me::editor;

namespace {
constexpr float kRowHeight = 22.0f;
constexpr float kLabelWidth = 150.0f;

ImU32 tagColor(size_t i) { return editor::ui::seriesColor(static_cast<int>(i), 0.8f); }

json& arr(json& j, const char* key) {
    if (!j.contains(key) || !j[key].is_array()) j[key] = json::array();
    return j[key];
}

std::vector<std::string> projectTags(EditorContext& context) { return context.projectSettings().get<ActionsSettings>().tags; }

// The scene preview: a capsule drawn as its two end circles' outline (projected).
void drawCapsule(const SceneOverlay& view, Vec3 a, Vec3 b, float radius, ImU32 color) {
    view.line(a, b, color, 2.0f);
    for (int k = 0; k < 12; ++k) {  // rings around both ends in the horizontal plane
        const float t0 = static_cast<float>(k) / 12.0f * 6.2831853f, t1 = static_cast<float>(k + 1) / 12.0f * 6.2831853f;
        for (Vec3 c : {a, b})
            view.line(c + Vec3{std::cos(t0) * radius, 0, std::sin(t0) * radius}, c + Vec3{std::cos(t1) * radius, 0, std::sin(t1) * radius}, color, 1.0f);
    }
}

Vec3 rotateYaw(Vec3 v, float yaw) {
    const float c = std::cos(yaw), s = std::sin(yaw);
    return {v.x * c + v.z * s, v.y, -v.x * s + v.z * c};
}

}  // namespace

ActionWindow::ActionWindow(EditorContext& context) : context_(context) {}

ActionWindow::~ActionWindow() { stopPreview(); }

void ActionWindow::open(const fs::path& file) {
    if (undo_ && undo_->revision() != savedRevision_ && !file_.empty()) save();
    file_ = file;
    load();
}

void ActionWindow::load() {
    std::ifstream f(file_);
    doc_ = f ? json::parse(f, nullptr, false) : json();
    if (!doc_.is_object()) doc_ = json{{"version", 1}, {"length", 1.0}, {"tracks", json::array()}, {"events", json::array()}};
    undo_ = std::make_unique<SnapshotUndo>(
        trf("Action: {}", pathToUtf8(file_.filename())), [this] { return doc_; },
        [this](const json& j) {
            doc_ = j;
            reparse();
        });
    undo_->reset();
    savedRevision_ = undo_->revision();
    playhead_ = 0.0f;
    selectedEvent_ = selectedTrack_ = -1;
    message_.clear();
    reparse();
}

void ActionWindow::reparse() {
    std::string error;
    ActionDef def;
    if (parseActionJson(doc_, def, &error)) {
        def.resolveTags(projectTags(context_));
        def_ = std::move(def);
        message_.clear();
    } else {
        message_ = error;
    }
}

bool ActionWindow::save() {
    if (file_.empty()) return false;
    std::ofstream f(file_);
    if (!f) {
        message_ = "cannot write " + pathToUtf8(file_);
        return false;
    }
    f << doc_.dump(2) << "\n";
    if (undo_) {
        undo_->commit();
        savedRevision_ = undo_->revision();
    }
    context_.refreshAssets();  // the importer compiles it (and bakes what it can)
    return true;
}

void ActionWindow::bake() {
    ActionDef def;
    std::string error;
    if (!parseActionJson(doc_, def, &error)) {
        message_ = error;
        return;
    }
    uint64_t skeletonModel = 0;
    if (auto m = doc_.find("bakeModel"); m != doc_.end() && m->is_string()) skeletonModel = std::strtoull(m->get<std::string>().c_str(), nullptr, 16);
    if (!bakeAction(def, skeletonModel, &error)) {
        message_ = error;
        return;
    }
    // the baked data goes into the source (readable; the compiled file is made from it)
    const json baked = actionToJson(def);
    if (baked.contains("rootMotion")) doc_["rootMotion"] = baked["rootMotion"];
    if (baked.contains("volumes")) doc_["volumes"] = baked["volumes"];
    undo_->changed(tr("Bake"));
    reparse();
    message_ = tr("Baked from the clip.");
}

void ActionWindow::drawWindow(bool& open) {
    if (!ImGui::Begin(windowTitle("Action", "Action").c_str(), &open, ImGuiWindowFlags_MenuBar)) {
        ImGui::End();
        return;
    }
    if (!undo_) {
        undoService().bindNone();
        ImGui::TextDisabled("%s", tr("Open an .action file (double-click it in the Project window), or create one: Create > Action."));
        ImGui::End();
        return;
    }
    undoService().bind(*undo_);
    const bool dirty = undo_->revision() != savedRevision_;
    if (ImGui::BeginMenuBar()) {
        ImGui::TextUnformatted(pathToUtf8(file_.filename()).c_str());
        if (dirty) ImGui::TextDisabled("*");
        if (ImGui::MenuItem(tr("Save"), "Ctrl+S")) save();
        if (ImGui::MenuItem(tr("Bake from clip"))) bake();
        if (ImGui::MenuItem(playing_ ? tr("Pause") : tr("Play"))) playing_ = !playing_;
        ImGui::EndMenuBar();
    }
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) save();
    if (playing_) {
        playhead_ += ImGui::GetIO().DeltaTime;
        const float length = static_cast<float>(netTimeToSeconds(def_.length));
        if (playhead_ > length) playhead_ = 0.0f;
    }
    if (!message_.empty()) ImGui::TextColored(editor::ui::colorVec(editor::ui::Role::Warn), "%s", message_.c_str());
    if (ImGui::BeginTable("##action", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
        ImGui::TableSetupColumn("props", ImGuiTableColumnFlags_WidthFixed, 280.0f);
        ImGui::TableSetupColumn("timeline", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::BeginChild("##props");
        drawProperties();
        drawVolumes();
        drawPreview2D();
        ImGui::EndChild();
        ImGui::TableSetColumnIndex(1);
        ImGui::BeginChild("##timeline", ImVec2(0, 0), false, ImGuiWindowFlags_HorizontalScrollbar);
        drawTimeline();
        ImGui::EndChild();
        ImGui::EndTable();
    }
    ImGui::End();
    updatePose();
}

void ActionWindow::drawProperties() {
    bool changed = false;
    float length = doc_.value("length", 1.0f);
    if (ui::dragFloat(tr("Length"), &length, 0.01f, 0.01f, 60.0f, "%.3f s")) {
        doc_["length"] = std::max(0.01f, length);
        changed = true;
    }
    int priority = doc_.value("priority", 0);
    if (ImGui::DragInt(tr("Priority"), &priority)) {
        doc_["priority"] = priority;
        changed = true;
    }
    ImGui::SeparatorText(tr("Clip"));
    json& clip = doc_["clip"];
    if (!clip.is_object()) clip = json::object();
    char asset[24] = {};
    std::snprintf(asset, sizeof(asset), "%s", clip.value("asset", std::string()).c_str());
    if (ImGui::InputText(tr("Clip file (id)"), asset, sizeof(asset))) {
        clip["asset"] = std::string(asset);
        changed = true;
    }
    if (ImGui::BeginDragDropTarget()) {  // a model or .clip dragged from the Project window
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
            AssetId id;
            std::memcpy(&id, p->Data, sizeof(id));
            clip["asset"] = AssetDatabase::idToString(id);
            changed = true;
        }
        ImGui::EndDragDropTarget();
    }
    char name[64] = {};
    std::snprintf(name, sizeof(name), "%s", clip.value("name", std::string()).c_str());
    if (ImGui::InputText(tr("Clip name"), name, sizeof(name))) {
        clip["name"] = std::string(name);
        changed = true;
    }
    float speed = clip.value("speed", 1.0f);
    if (ui::dragFloat(tr("Clip speed"), &speed, 0.01f, 0.05f, 10.0f, "%.2f")) {
        clip["speed"] = speed;
        changed = true;
    }
    ImGui::SeparatorText(tr("Root motion"));
    json& root = doc_["rootMotion"];
    if (!root.is_object()) root = json{{"source", "none"}};
    static const char* sources[] = {"none", "manual", "baked"};
    const std::string current = root.value("source", std::string("none"));
    int s = current == "baked" ? 2 : current == "manual" ? 1 : 0;
    const char* labels[] = {tr("None"), tr("Manual (keys)"), tr("Baked from the clip")};
    if (ImGui::Combo(tr("Source"), &s, labels, 3)) {
        root["source"] = sources[s];
        changed = true;
    }
    ImGui::TextDisabled("%s", trf("{} keys", root.contains("keys") && root["keys"].is_array() ? root["keys"].size() : 0).c_str());
    if (changed) {
        undo_->changed();
        reparse();
    }
}

void ActionWindow::drawVolumes() {
    ImGui::SeparatorText(tr("Volumes"));
    json& volumes = arr(doc_, "volumes");
    bool changed = false;
    for (size_t i = 0; i < volumes.size(); ++i) {
        json& v = volumes[i];
        ImGui::PushID(static_cast<int>(i));
        char name[48] = {}, bone[64] = {};
        std::snprintf(name, sizeof(name), "%s", v.value("name", std::string()).c_str());
        std::snprintf(bone, sizeof(bone), "%s", v.value("bone", std::string()).c_str());
        if (ImGui::InputText(tr("Name"), name, sizeof(name))) v["name"] = std::string(name), changed = true;
        if (ImGui::InputText(tr("Bone"), bone, sizeof(bone))) v["bone"] = std::string(bone), changed = true;
        float radius = v.value("radius", 0.05f);
        if (ui::dragFloat(tr("Radius"), &radius, 0.005f, 0.0f, 5.0f, "%.3f m")) v["radius"] = radius, changed = true;
        for (const char* key : {"from", "to"}) {
            float p[3] = {0, 0, 0};
            if (v.contains(key) && v[key].is_array() && v[key].size() == 3)
                for (int k = 0; k < 3; ++k) p[k] = v[key][k].get<float>();
            if (ImGui::DragFloat3(key[0] == 'f' ? tr("From (bone space)") : tr("To (bone space)"), p, 0.01f)) v[key] = {p[0], p[1], p[2]}, changed = true;
        }
        ImGui::TextDisabled("%s", trf("{} samples", v.contains("samples") && v["samples"].is_array() ? v["samples"].size() : 0).c_str());
        if (me::editor::ui::smallButton(tr("Remove"))) {
            volumes.erase(volumes.begin() + static_cast<long>(i));
            changed = true;
            ImGui::PopID();
            break;
        }
        ImGui::Separator();
        ImGui::PopID();
    }
    if (me::editor::ui::smallButton(tr("+ volume"))) {
        volumes.push_back({{"name", "volume"}, {"bone", ""}, {"radius", 0.05}, {"from", {0, 0, 0}}, {"to", {0, 0.5, 0}}});
        changed = true;
    }
    if (changed) {
        undo_->changed();
        reparse();
    }
}

void ActionWindow::drawPreview2D() {
    // side view (x right, y up) of the volumes at the playhead and of the root motion path
    ImGui::SeparatorText(tr("Preview (side view)"));
    const ImVec2 size(ImGui::GetContentRegionAvail().x, 140.0f);
    const ImVec2 o = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(o, ImVec2(o.x + size.x, o.y + size.y), editor::ui::color(editor::ui::Role::Canvas));
    const float scale = 40.0f;  // px per m
    auto toScreen = [&](Vec3 p) { return ImVec2(o.x + size.x * 0.5f + p.z * scale, o.y + size.y - 10.0f - p.y * scale); };
    const NetTime phase = secondsToNetTime(playhead_);
    for (const RootMotionKey& k : def_.rootMotion) dl->AddCircleFilled(toScreen(k.position), 1.5f, editor::ui::hueColor(editor::ui::Hue::Green, 0.63f));
    std::vector<Capsule> caps;
    for (const ActionVolume& v : def_.volumes) {
        caps.clear();
        def_.sweep(v.nameHash, std::max<NetTime>(0, phase - 50 * kNetMillisecond), phase, caps);
        for (size_t i = 0; i < caps.size(); ++i)
            dl->AddLine(toScreen(caps[i].a), toScreen(caps[i].b), editor::ui::hueColor(editor::ui::Hue::Coral, i + 1 == caps.size() ? 1.0f : 0.35f),
                        std::max(1.0f, caps[i].radius * scale * 2.0f));
    }
    ImGui::Dummy(size);
}

void ActionWindow::drawTimeline() {
    const std::vector<std::string> tags = projectTags(context_);
    const float length = std::max(0.01f, doc_.value("length", 1.0f));
    ImGui::SetNextItemWidth(120.0f);
    {
        UndoService::Ignore ignore;
        ImGui::SliderFloat(tr("Zoom"), &zoom_, 0.25f, 8.0f, "%.2fx");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160.0f);
        ImGui::SliderFloat(tr("Time"), &playhead_, 0.0f, length, "%.3f s");
    }
    const float width = std::max(200.0f, (ImGui::GetContentRegionAvail().x - kLabelWidth) * zoom_);
    const float pxPerSecond = width / length;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float x0 = start.x + kLabelWidth;
    auto xOf = [&](float t) { return x0 + t * pxPerSecond; };
    auto tOf = [&](float x) { return std::clamp((x - x0) / pxPerSecond, 0.0f, length); };
    bool changed = false;

    // ruler
    for (float t = 0.0f; t <= length + 1e-4f; t += length > 2.0f ? 0.5f : 0.1f) {
        dl->AddLine(ImVec2(xOf(t), start.y), ImVec2(xOf(t), start.y + 8), editor::ui::color(editor::ui::Role::TextDim));
        char text[16];
        std::snprintf(text, sizeof(text), "%.1f", t);
        dl->AddText(ImVec2(xOf(t) + 2, start.y), editor::ui::color(editor::ui::Role::TextDim), text);
    }
    ImGui::Dummy(ImVec2(kLabelWidth + width, 16.0f));
    if (ImGui::IsItemHovered() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) playhead_ = tOf(ImGui::GetIO().MousePos.x);

    // tracks of tagged ranges
    json& tracks = arr(doc_, "tracks");
    for (size_t i = 0; i < tracks.size(); ++i) {
        json& track = tracks[i];
        ImGui::PushID(static_cast<int>(i));
        const ImVec2 row = ImGui::GetCursorScreenPos();
        // the tag: one of the project's (Project Settings > Actions)
        const std::string tag = track.value("tag", std::string());
        ImGui::SetNextItemWidth(kLabelWidth - 30.0f);
        if (ImGui::BeginCombo("##tag", tag.empty() ? tr("(tag)") : tag.c_str())) {
            for (const std::string& t : tags)
                if (ImGui::Selectable(t.c_str(), t == tag)) track["tag"] = t, changed = true;
            if (tags.empty()) ImGui::TextDisabled("%s", tr("No tags: Project Settings > Actions"));
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (me::editor::ui::smallButton("x")) {
            tracks.erase(tracks.begin() + static_cast<long>(i));
            ImGui::PopID();
            changed = true;
            break;
        }
        const bool known = std::find(tags.begin(), tags.end(), tag) != tags.end();
        dl->AddRectFilled(ImVec2(x0, row.y), ImVec2(x0 + width, row.y + kRowHeight - 2), editor::ui::color(editor::ui::Role::Lane));
        json& ranges = arr(track, "ranges");
        for (size_t r = 0; r < ranges.size(); ++r) {
            json& range = ranges[r];
            if (!range.is_array() || range.size() < 2) continue;
            float b = range[0].get<float>(), e = range[1].get<float>();
            const ImVec2 a(xOf(b), row.y + 2), z(xOf(e), row.y + kRowHeight - 4);
            dl->AddRectFilled(a, z, known ? tagColor(i) : editor::ui::color(editor::ui::Role::Bad, 0.6f), ImGui::GetStyle().FrameRounding);
            ImGui::PushID(static_cast<int>(r));
            // the body moves the range, the edges resize it
            for (int part = 0; part < 3; ++part) {
                const float px = part == 0 ? a.x - 3 : part == 2 ? z.x - 3 : a.x + 3;
                const float pw = part == 1 ? std::max(1.0f, z.x - a.x - 6) : 6.0f;
                ImGui::SetCursorScreenPos(ImVec2(px, row.y));
                ImGui::InvisibleButton(part == 0 ? "##b" : part == 2 ? "##e" : "##m", ImVec2(pw, kRowHeight - 2));
                if (part != 1 && ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) {
                    const float dt = ImGui::GetIO().MouseDelta.x / pxPerSecond;
                    if (part == 0) b = std::clamp(b + dt, 0.0f, e - 0.001f);
                    else if (part == 2) e = std::clamp(e + dt, b + 0.001f, length);
                    else {
                        const float w = e - b;
                        b = std::clamp(b + dt, 0.0f, length - w);
                        e = b + w;
                    }
                    range = {b, e};
                    changed = true;
                }
                if (part == 1 && ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    ranges.erase(ranges.begin() + static_cast<long>(r));
                    changed = true;
                    ImGui::PopID();
                    goto nextTrack;
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", trf("{:.3f} - {:.3f} s (right click: remove)", b, e).c_str());
            }
            ImGui::PopID();
        }
        // double click on the empty row: a new range there
        ImGui::SetCursorScreenPos(ImVec2(x0, row.y));
        ImGui::InvisibleButton("##row", ImVec2(width, kRowHeight - 2));
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            const float t = tOf(ImGui::GetIO().MousePos.x);
            ranges.push_back({t, std::min(length, t + 0.1f)});
            changed = true;
        }
    nextTrack:
        ImGui::SetCursorScreenPos(ImVec2(row.x, row.y + kRowHeight));
        ImGui::PopID();
    }
    if (me::editor::ui::smallButton(tr("+ track"))) {
        tracks.push_back({{"tag", tags.empty() ? std::string() : tags.front()}, {"ranges", json::array()}});
        changed = true;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", tr("Double-click a track: new range. Drag: move, edges: resize. Right click: remove."));

    // events
    ImGui::Spacing();
    json& events = arr(doc_, "events");
    const ImVec2 row = ImGui::GetCursorScreenPos();
    ImGui::TextUnformatted(tr("Events"));
    dl->AddRectFilled(ImVec2(x0, row.y), ImVec2(x0 + width, row.y + kRowHeight), editor::ui::color(editor::ui::Role::Lane));
    for (size_t i = 0; i < events.size(); ++i) {
        json& ev = events[i];
        float t = ev.value("time", 0.0f);
        const bool server = ev.value("server", false);
        const ImVec2 c(xOf(t), row.y + kRowHeight * 0.5f);
        dl->AddTriangleFilled(ImVec2(c.x, c.y - 7), ImVec2(c.x - 6, c.y + 6), ImVec2(c.x + 6, c.y + 6),
                              static_cast<int>(i) == selectedEvent_ ? editor::ui::color(editor::ui::Role::Selection)
                              : server                             ? editor::ui::hueColor(editor::ui::Hue::Red)
                                                                   : editor::ui::hueColor(editor::ui::Hue::Blue));
        ImGui::PushID(1000 + static_cast<int>(i));
        ImGui::SetCursorScreenPos(ImVec2(c.x - 6, row.y));
        ImGui::InvisibleButton("##ev", ImVec2(12, kRowHeight));
        if (ImGui::IsItemClicked()) selectedEvent_ = static_cast<int>(i);
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) {
            ev["time"] = std::clamp(t + ImGui::GetIO().MouseDelta.x / pxPerSecond, 0.0f, length);
            changed = true;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", trf("{} at {:.3f} s{}", ev.value("name", std::string()), t, server ? " (server)" : "").c_str());
        ImGui::PopID();
    }
    ImGui::SetCursorScreenPos(ImVec2(x0, row.y));
    ImGui::InvisibleButton("##events", ImVec2(width, kRowHeight));
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        events.push_back({{"time", tOf(ImGui::GetIO().MousePos.x)}, {"name", "event"}, {"server", false}});
        selectedEvent_ = static_cast<int>(events.size()) - 1;
        changed = true;
    }
    ImGui::SetCursorScreenPos(ImVec2(row.x, row.y + kRowHeight + 4));
    if (selectedEvent_ >= 0 && selectedEvent_ < static_cast<int>(events.size())) {
        json& ev = events[static_cast<size_t>(selectedEvent_)];
        char name[64] = {};
        std::snprintf(name, sizeof(name), "%s", ev.value("name", std::string()).c_str());
        ImGui::SetNextItemWidth(200);
        if (ImGui::InputText(tr("Event name"), name, sizeof(name))) ev["name"] = std::string(name), changed = true;
        ImGui::SameLine();
        bool server = ev.value("server", false);
        if (ImGui::Checkbox(tr("Server (gameplay)"), &server)) ev["server"] = server, changed = true;
        ImGui::SameLine();
        if (me::editor::ui::smallButton(tr("Remove event"))) {
            events.erase(events.begin() + selectedEvent_);
            selectedEvent_ = -1;
            changed = true;
        }
    } else {
        ImGui::TextDisabled("%s", tr("Double-click the events row: new event. Red: server (gameplay), blue: cosmetic (clients)."));
    }
    // the playhead
    dl->AddLine(ImVec2(xOf(playhead_), start.y), ImVec2(xOf(playhead_), row.y + kRowHeight), editor::ui::color(editor::ui::Role::Playhead), 1.5f);
    if (changed) {
        undo_->changed();
        reparse();
    }
}

void ActionWindow::updatePose() {
#ifdef ME_ACTIONS_BAKE
    // the selected entity in the scene, posed by the action's clip at the playhead
    const EntityId e = context_.selectedEntity();
    if (e == kInvalidEntity || !def_.clip) return stopPreview();
    World& world = context_.editWorld();
    const ComponentId modelId = world.registry().idOf(kModelName);
    const auto* model = modelId != kInvalidComponent ? static_cast<const Model*>(world.get(modelId, e)) : nullptr;
    if (!model) return stopPreview();
    using namespace me::anim;
    auto skeleton = AnimationAssets::instance().skeleton(model->mesh);
    auto set = AnimationAssets::instance().clips(def_.clip, ClipLoad::All);
    const AnimationClip* clip = set ? (def_.clipName.empty() ? (set->clips.empty() ? nullptr : &set->clips.front()) : set->find(def_.clipName)) : nullptr;
    if (!skeleton || !clip) return stopPreview();
    std::vector<BoneTransform> pose;
    sampleClip(*clip, mapTracks(*clip, *skeleton), *skeleton, playhead_ * def_.clipSpeed, false, pose);
    PoseOverrides::instance().set(world, e, skeleton, pose);
    posed_ = true;
    posedEntity_ = e;
#endif
}

void ActionWindow::stopPreview() {
#ifdef ME_ACTIONS_BAKE
    if (posed_) me::anim::PoseOverrides::instance().remove(context_.editWorld(), posedEntity_);
#endif
    posed_ = false;
    posedEntity_ = kInvalidEntity;
}

void ActionWindow::sceneOverlay(const SceneOverlay& view) {
    if (!undo_ || view.playing || view.selected == kInvalidEntity || !view.world) return;
    const auto* t = view.world->get<Transform>(view.selected);
    if (!t) return;
    const float yaw = yawOf(t->rotation);
    auto world = [&](Vec3 local) { return t->position + rotateYaw(local, yaw); };
    // the root motion path
    for (size_t i = 1; i < def_.rootMotion.size(); ++i)
        view.line(world(def_.rootMotion[i - 1].position), world(def_.rootMotion[i].position), editor::ui::overlayColor(editor::ui::Hue::Green), 2.0f);
    // the volumes: swept over the last 80 ms (faint) and where they are at the playhead
    const NetTime phase = secondsToNetTime(playhead_);
    std::vector<Capsule> caps;
    for (const ActionVolume& v : def_.volumes) {
        caps.clear();
        def_.sweep(v.nameHash, std::max<NetTime>(0, phase - 80 * kNetMillisecond), phase, caps);
        for (size_t i = 0; i < caps.size(); ++i)
            drawCapsule(view, world(caps[i].a), world(caps[i].b), caps[i].radius, editor::ui::overlayColor(editor::ui::Hue::Coral, i + 1 == caps.size() ? 1.0f : 0.35f));
    }
}

}  // namespace me::actions
