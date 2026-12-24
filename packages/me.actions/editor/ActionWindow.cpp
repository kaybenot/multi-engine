#include <algorithm>
#include <cmath>
#include <fstream>

#include "ActionEditorShared.h"
#include "me/actions/Actions.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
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
constexpr float kRulerHeight = 26.0f;
constexpr float kEdge = 6.0f;  // pixels at a range's ends that resize it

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

ActionWindow::ActionWindow(EditorContext& context) : context_(context) {
    document_.bind({.snapshot = [this] { return doc_; },
                    .restore =
                        [this](const json& j) {
                            doc_ = j;
                            reparse();
                        },
                    .save = [this](std::string* error) { return write(error); }});
    document_.recoverable("Action", [this] { return file_; });
}

ActionWindow::~ActionWindow() { stopPreview(); }

void ActionWindow::open(const fs::path& file) {
    document_.guard([this, file] {
        file_ = file;
        load();
    });
}

void ActionWindow::reloadIfShowing(const fs::path& file) {
    if (!file_.empty() && file == file_ && !document_.dirty()) load();  // unsaved edits win
}

void ActionWindow::load() {
    std::ifstream f(file_);
    doc_ = f ? json::parse(f, nullptr, false) : json();
    if (!doc_.is_object()) doc_ = json{{"version", 1}, {"length", 1.0}, {"tracks", json::array()}, {"events", json::array()}};
    document_.opened();
    playhead_ = 0.0f;
    fit_ = true;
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

bool ActionWindow::write(std::string* error) {
    if (file_.empty()) return false;
    {
        std::ofstream f(file_);
        if (!f) {
            message_ = "cannot write " + pathToUtf8(file_);
            if (error) *error = message_;
            return false;
        }
        f << doc_.dump(2) << "\n";
    }  // (closed before the importer reads it)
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
    copyBakedRootMotion(baked, doc_);  // keys and source only: the drive (and anything else of the author's) stays
    if (baked.contains("volumes")) doc_["volumes"] = baked["volumes"];
    document_.changed(tr("Bake"));
    reparse();
    message_ = tr("Baked from the clip.");
}

void ActionWindow::drawWindow(bool& open) {
    if (!ImGui::Begin(document_.title(tr("Action"), "Action").c_str(), &open, ImGuiWindowFlags_MenuBar)) {
        ImGui::End();
        document_.drawGuard();
        return;
    }
    if (file_.empty()) {
        undoService().bindNone();
        ImGui::TextDisabled("%s", tr("Open an .action file (double-click it in the Project window), or create one: Create > Action."));
        ImGui::End();
        return;
    }
    document_.handleShortcuts();  // the document's undo stack for this window, Ctrl+S
    const bool dirty = document_.dirty();
    if (ImGui::BeginMenuBar()) {
        ImGui::TextUnformatted(pathToUtf8(file_.filename()).c_str());
        if (dirty) ImGui::TextDisabled("*");
        if (ImGui::MenuItem(tr("Save"), "Ctrl+S")) document_.save();
        if (ImGui::MenuItem(tr("Bake from clip"))) bake();
        if (ImGui::MenuItem(playing_ ? tr("Pause") : tr("Play"))) playing_ = !playing_;
        ImGui::EndMenuBar();
    }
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
        // (Ctrl / Shift + wheel belong to the time axis: zoom and pan)
        ImGui::BeginChild("##timeline", ImVec2(0, 0), false, ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift ? ImGuiWindowFlags_NoScrollWithMouse : 0);
        drawTimeline();
        ImGui::EndChild();
        ImGui::EndTable();
    }
    ImGui::End();
    document_.drawGuard();  // the question before unsaved changes are lost (another action is opened)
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
#ifdef ME_ACTIONS_BAKE
    {
        // over an Animator: only these bones (a guard on the arms while the legs walk)
        const char* masks[] = {tr("Whole body"), tr("Upper body"), tr("Lower body"), tr("Head"), tr("Arms"), tr("Left arm"), tr("Right arm"), tr("Legs")};
        int m = static_cast<int>(me::animationMaskIndex(clip.value("mask", std::string()).c_str()));
        if (ImGui::Combo(tr("Body mask"), &m, masks, IM_ARRAYSIZE(masks))) {
            if (m == 0) clip.erase("mask");
            else clip["mask"] = me::kAnimationMaskPresets[m - 1];
            changed = true;
        }
    }
#endif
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
    changed |= drawDrive(root);
    changed |= drawAim();
    if (changed) {
        document_.changed();
        reparse();
    }
}

// rootMotion.drive: the root motion moves the CharacterController (predicted by the owner, the same on the server).
bool ActionWindow::drawDrive(json& root) {
    bool changed = false;
    const bool has = root.contains("drive") && root["drive"].is_object() && root["drive"].value("mode", std::string("controller")) == "controller";
    bool on = has;
    if (ImGui::Checkbox(tr("Moves the character controller"), &on)) {
        if (on) root["drive"] = json{{"mode", "controller"}, {"horizontal", "curve"}, {"vertical", "none"}, {"direction", "start"}};
        else root.erase("drive");
        changed = true;
    }
    ui::hint(tr("The root motion moves the entity's CharacterController (a dash, a launch, a knockback): the owner's client predicts it, "
                "the server moves the same. Start the action on both at the time of the same input."));
    if (!on) return changed;
    json& d = root["drive"];
    const float length = static_cast<float>(netTimeToSeconds(def_.length));
    float range[2] = {0.0f, length};
    if (auto r = d.find("range"); r != d.end() && r->is_array() && r->size() >= 2) range[0] = (*r)[0].get<float>(), range[1] = (*r)[1].get<float>();
    if (ImGui::DragFloat2(tr("Range"), range, 0.005f, 0.0f, length, "%.3f s")) {
        d["range"] = {std::clamp(range[0], 0.0f, length), std::clamp(range[1], 0.0f, length)};
        changed = true;
    }
    const char* curveLabels[] = {tr("None"), tr("The curve")};
    int horizontal = d.value("horizontal", std::string("curve")) == "curve" ? 1 : 0;
    if (ImGui::Combo(tr("Horizontal"), &horizontal, curveLabels, 2)) d["horizontal"] = horizontal ? "curve" : "none", changed = true;
    int vertical = d.value("vertical", std::string("none")) == "curve" ? 1 : 0;
    if (ImGui::Combo(tr("Vertical"), &vertical, curveLabels, 2)) d["vertical"] = vertical ? "curve" : "none", changed = true;
    float gravity = d.value("gravity", 1.0f);
    if (ui::dragFloat(tr("Gravity"), &gravity, 0.01f, 0.0f, 10.0f, "%.2f x")) d["gravity"] = std::max(0.0f, gravity), changed = true;
    float control = d.value("control", 0.0f);
    if (ImGui::SliderFloat(tr("Player control"), &control, 0.0f, 1.0f, "%.2f")) d["control"] = control, changed = true;
    bool jump = d.value("jump", false);
    if (ImGui::Checkbox(tr("Jumping allowed"), &jump)) d["jump"] = jump, changed = true;
    static const char* directions[] = {"param", "start", "facing", "world"};
    const char* directionLabels[] = {tr("Param (Actions.DirectionParam)"), tr("Yaw at the start"), tr("Facing at the first step"), tr("World axes")};
    const std::string dir = d.value("direction", std::string("start"));
    int di = 1;
    for (int i = 0; i < 4; ++i)
        if (dir == directions[i]) di = i;
    if (ImGui::Combo(tr("Direction"), &di, directionLabels, 4)) d["direction"] = directions[di], changed = true;
    json& impulses = d["impulses"];
    if (!impulses.is_array()) impulses = json::array();
    for (size_t i = 0; i < impulses.size(); ++i) {
        json& im = impulses[i];
        ImGui::PushID(static_cast<int>(i));
        float time = im.value("time", 0.0f);
        if (ui::dragFloat(tr("Impulse at"), &time, 0.005f, 0.0f, length, "%.3f s")) im["time"] = std::clamp(time, 0.0f, length), changed = true;
        float v[3] = {0, 0, 0};
        if (auto vel = im.find("velocity"); vel != im.end() && vel->is_array() && vel->size() == 3)
            for (int k = 0; k < 3; ++k) v[k] = (*vel)[k].get<float>();
        if (ImGui::DragFloat3(tr("Velocity (x right, y up, -z forward)"), v, 0.05f, -100.0f, 100.0f, "%.2f")) im["velocity"] = {v[0], v[1], v[2]}, changed = true;
        bool set = im.value("set", false);
        if (ImGui::Checkbox(tr("Replaces the velocity"), &set)) im["set"] = set, changed = true;
        ImGui::SameLine();
        if (ui::smallButton(tr("Remove"))) {
            impulses.erase(impulses.begin() + static_cast<long>(i));
            changed = true;
            ImGui::PopID();
            break;
        }
        ImGui::PopID();
    }
    if (ui::smallButton(tr("+ impulse"))) {
        impulses.push_back({{"time", 0.0}, {"velocity", {0.0, 5.0, 0.0}}, {"set", true}});
        changed = true;
    }
    if (impulses.empty()) d.erase("impulses");
    return changed;
}

// aim: the start's aim turns a chain of bones (the spine) and the volumes they carry, the same on the server and every client.
bool ActionWindow::drawAim() {
    bool changed = false;
    ImGui::SeparatorText(tr("Aim"));
    const bool has = doc_.contains("aim") && doc_["aim"].is_object();
    bool on = has;
    if (ImGui::Checkbox(tr("Aims (the start's aim turns bones)"), &on)) {
        if (on) doc_["aim"] = json{{"chain", json::array({"mixamorig:Spine", "mixamorig:Spine1", "mixamorig:Spine2"})}, {"pitch", {-0.6, 0.3}}, {"yaw", {0.0, 0.0}}};
        else doc_.erase("aim");
        changed = true;
    }
    ui::hint(tr("Actions.Start's aim (Actions.Aim(pitch, yaw)) turns these bones about their joints, each by its share, while the range runs: "
                "every client shows it and the volumes the bones carry turn the same way on the server, so hits follow what players see. "
                "Bake again after changing the chain."));
    if (!on) return changed;
    json& a = doc_["aim"];
    json& chain = a["chain"];
    if (!chain.is_array()) chain = json::array();
    json& weights = a["weights"];
    for (int i = 0; i < kMaxAimBones; ++i) {
        ImGui::PushID(i);
        char bone[64] = {};
        if (i < static_cast<int>(chain.size()) && chain[static_cast<size_t>(i)].is_string())
            std::snprintf(bone, sizeof(bone), "%s", chain[static_cast<size_t>(i)].get<std::string>().c_str());
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
        if (ImGui::InputText(trf("Bone {}", i + 1).c_str(), bone, sizeof(bone))) {
            while (static_cast<int>(chain.size()) <= i) chain.push_back("");
            chain[static_cast<size_t>(i)] = std::string(bone);
            while (!chain.empty() && chain.back().get<std::string>().empty()) chain.erase(chain.end() - 1);
            changed = true;
        }
        if (i < static_cast<int>(chain.size())) {
            ImGui::SameLine();
            float w = weights.is_array() && i < static_cast<int>(weights.size()) ? weights[static_cast<size_t>(i)].get<float>()
                                                                                    : 1.0f / static_cast<float>(chain.size());
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
            if (ImGui::SliderFloat("##w", &w, 0.0f, 1.0f, tr("share %.2f"))) {
                if (!weights.is_array()) weights = json::array();
                while (weights.size() < chain.size()) weights.push_back(1.0 / static_cast<double>(chain.size()));
                weights[static_cast<size_t>(i)] = w;
                changed = true;
            }
        }
        ImGui::PopID();
    }
    if (weights.is_null()) a.erase("weights");
    auto limits = [&](const char* key, const char* label) {
        float v[2] = {0.0f, 0.0f};
        if (auto r = a.find(key); r != a.end() && r->is_array() && r->size() >= 2) v[0] = (*r)[0].get<float>(), v[1] = (*r)[1].get<float>();
        float deg[2] = {v[0] * 57.2957795f, v[1] * 57.2957795f};
        if (ImGui::DragFloat2(label, deg, 0.5f, -180.0f, 180.0f, "%.1f deg")) {
            a[key] = {deg[0] / 57.2957795f, deg[1] / 57.2957795f};
            changed = true;
        }
    };
    limits("pitch", tr("Pitch min / max (up +)"));
    limits("yaw", tr("Yaw min / max (left +)"));
    const float length = static_cast<float>(netTimeToSeconds(def_.length));
    float range[2] = {0.0f, length};
    if (auto r = a.find("range"); r != a.end() && r->is_array() && r->size() >= 2) range[0] = (*r)[0].get<float>(), range[1] = (*r)[1].get<float>();
    if (ImGui::DragFloat2(tr("Range##aim"), range, 0.005f, 0.0f, length, "%.3f s")) {
        a["range"] = {std::clamp(range[0], 0.0f, length), std::clamp(range[1], 0.0f, length)};
        changed = true;
    }
    float blend = a.value("blend", 0.0f);
    if (ui::dragFloat(tr("Blend in / out"), &blend, 0.005f, 0.0f, length * 0.5f, "%.3f s")) a["blend"] = std::max(0.0f, blend), changed = true;
    return changed;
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
        document_.changed();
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

std::vector<double> ActionWindow::snapEdges(int exceptTrack, int exceptRange, int exceptEvent) const {
    std::vector<double> edges{0.0, static_cast<double>(std::max(0.01f, doc_.value("length", 1.0f))), static_cast<double>(playhead_)};
    if (auto tracks = doc_.find("tracks"); tracks != doc_.end() && tracks->is_array())
        for (size_t t = 0; t < tracks->size(); ++t) {
            const auto ranges = (*tracks)[t].find("ranges");
            if (ranges == (*tracks)[t].end() || !ranges->is_array()) continue;
            for (size_t r = 0; r < ranges->size(); ++r) {
                const json& range = (*ranges)[r];
                if ((static_cast<int>(t) == exceptTrack && static_cast<int>(r) == exceptRange) || !range.is_array() || range.size() < 2) continue;
                edges.push_back(range[0].get<double>());
                edges.push_back(range[1].get<double>());
            }
        }
    if (auto events = doc_.find("events"); events != doc_.end() && events->is_array())
        for (size_t i = 0; i < events->size(); ++i)
            if (static_cast<int>(i) != exceptEvent) edges.push_back((*events)[i].value("time", 0.0));
    return edges;
}

void ActionWindow::drawTimeline() {
    const std::vector<std::string> tags = projectTags(context_);
    const float length = std::max(0.01f, doc_.value("length", 1.0f));
    const ImGuiIO& io = ImGui::GetIO();
    const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    {
        UndoService::Ignore view;  // how the action is shown, not what it is
        ImGui::SetNextItemWidth(160.0f);
        ImGui::SliderFloat(tr("Time"), &playhead_, 0.0f, length, "%.3f s");
        ImGui::SameLine();
        ImGui::Checkbox(tr("Snap"), &view_.snapping);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Ranges and events move in steps of 0.05 s and stick to each other's edges and the playhead (hold Shift to move freely)."));
        ImGui::SameLine();
        if (ui::button(tr("Fit"), ui::Icon::None, tr("Shows the whole action (F). Ctrl + wheel zooms at the cursor, the middle button pans."))) fit_ = true;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float x0 = start.x + kLabelWidth;                                                   // the lanes: where time is drawn
    const float x1 = std::max(x0 + 40.0f, start.x + ImGui::GetContentRegionAvail().x);
    const float laneW = x1 - x0;
    bool changed = false;

    view_.begin(ImVec2(x0, ImGui::GetWindowPos().y), ImVec2(x1, ImGui::GetWindowPos().y + ImGui::GetWindowHeight()), length);
    if (fit_ || (focused && !io.WantTextInput && !io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false))) {
        view_.fit(0.0, length);
        fit_ = false;
    }
    const float endX = view_.x(length);  // where the action ends: what lies after it is not part of it
    // An invisible item over [xa, xb] of a row, cut to the lanes (what is scrolled out of them cannot be grabbed).
    auto hit = [&](const char* id, float xa, float xb, float y, float height) {
        xa = std::max(xa, x0);
        xb = std::min(xb, x1);
        if (xb - xa < 1.0f) return false;
        ImGui::SetCursorScreenPos(ImVec2(xa, y));
        ImGui::InvisibleButton(id, ImVec2(xb - xa, height));
        return true;
    };
    auto drawLane = [&](float y, float height, bool alt) {
        dl->AddRectFilled(ImVec2(x0, y), ImVec2(x1, y + height), ui::color(alt ? ui::Role::LaneAlt : ui::Role::Lane));
        view_.drawGrid(dl, y, y + height);
        if (endX < x1) dl->AddRectFilled(ImVec2(std::max(endX, x0), y), ImVec2(x1, y + height), ImGui::GetColorU32(ImGuiCol_WindowBg, 0.6f));
    };

    // ---- the ruler: click or drag moves the playhead
    const ImVec2 r0(x0, start.y), r1(x1, start.y + kRulerHeight);
    view_.drawRuler(dl, r0, r1);
    double rulerTime = 0.0;
    if (view_.rulerInput("##ruler", r0, r1, &rulerTime)) playhead_ = std::clamp(static_cast<float>(view_.snap(rulerTime)), 0.0f, length);
    ImGui::SetCursorScreenPos(ImVec2(start.x, r1.y + 2.0f));

    // ---- tracks of tagged ranges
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
        drawLane(row.y, kRowHeight - 2.0f, i % 2 == 1);
        json& ranges = arr(track, "ranges");
        for (size_t r = 0; r < ranges.size(); ++r) {
            json& range = ranges[r];
            if (!range.is_array() || range.size() < 2) continue;
            float b = range[0].get<float>(), e = range[1].get<float>();
            const float ax = view_.x(b), zx = view_.x(e);
            dl->PushClipRect(ImVec2(x0, row.y), ImVec2(x1, row.y + kRowHeight), true);
            dl->AddRectFilled(ImVec2(ax, row.y + 2), ImVec2(zx, row.y + kRowHeight - 4), known ? ui::seriesColor(static_cast<int>(i), 0.8f) : ui::color(ui::Role::Bad, 0.8f),
                              ImGui::GetStyle().FrameRounding);
            dl->PopClipRect();
            ImGui::PushID(static_cast<int>(r));
            // the body moves the range, the ends resize it
            for (int part = 0; part < 3; ++part) {
                const float half = kEdge * 0.5f;
                const float pa = part == 0 ? ax - half : part == 2 ? zx - half : ax + half;
                const float pb = part == 0 ? ax + half : part == 2 ? zx + half : std::max(ax + half + 1.0f, zx - half);
                if (!hit(part == 0 ? "##b" : part == 2 ? "##e" : "##m", pa, pb, row.y, kRowHeight - 2)) continue;
                if (part != 1 && ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                if (ImGui::IsItemActivated()) dragOffset_ = static_cast<float>(view_.time(io.MousePos.x)) - (part == 2 ? e : b);
                if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) {
                    const std::vector<double> edges = snapEdges(static_cast<int>(i), static_cast<int>(r), -1);
                    const float to = static_cast<float>(view_.snap(view_.time(io.MousePos.x) - static_cast<double>(dragOffset_), &edges));
                    float nb = b, ne = e;
                    if (part == 0) nb = std::clamp(to, 0.0f, e - 0.001f);
                    else if (part == 2) ne = std::clamp(to, b + 0.001f, length);
                    else {
                        const float w = e - b;
                        nb = std::clamp(to, 0.0f, std::max(0.0f, length - w));
                        ne = nb + w;
                    }
                    if (nb != b || ne != e) {
                        b = nb;
                        e = ne;
                        range = {b, e};
                        changed = true;
                    }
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
        if (hit("##row", x0, std::min(x1, endX), row.y, kRowHeight - 2) && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            const float t = std::clamp(static_cast<float>(view_.snap(view_.time(io.MousePos.x))), 0.0f, length);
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

    // ---- events
    ImGui::Spacing();
    json& events = arr(doc_, "events");
    const ImVec2 row = ImGui::GetCursorScreenPos();
    ImGui::TextUnformatted(tr("Events"));
    drawLane(row.y, kRowHeight, false);
    for (size_t i = 0; i < events.size(); ++i) {
        json& ev = events[i];
        const float t = ev.value("time", 0.0f);
        const bool server = ev.value("server", false);
        const ImVec2 c(view_.x(t), row.y + kRowHeight * 0.5f);
        dl->PushClipRect(ImVec2(x0 - 7.0f, row.y), ImVec2(x1 + 7.0f, row.y + kRowHeight), true);
        dl->AddTriangleFilled(ImVec2(c.x, c.y - 7), ImVec2(c.x - 6, c.y + 6), ImVec2(c.x + 6, c.y + 6),
                              static_cast<int>(i) == selectedEvent_ ? ui::color(ui::Role::Selection) : ui::hueColor(server ? ui::Hue::Red : ui::Hue::Blue));
        dl->PopClipRect();
        ImGui::PushID(1000 + static_cast<int>(i));
        if (hit("##ev", c.x - 6, c.x + 6, row.y, kRowHeight)) {
            if (ImGui::IsItemActivated()) dragOffset_ = static_cast<float>(view_.time(io.MousePos.x)) - t;
            if (ImGui::IsItemClicked()) selectedEvent_ = static_cast<int>(i);
            if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) {
                const std::vector<double> edges = snapEdges(-1, -1, static_cast<int>(i));
                const float to = std::clamp(static_cast<float>(view_.snap(view_.time(io.MousePos.x) - static_cast<double>(dragOffset_), &edges)), 0.0f, length);
                if (to != t) {
                    ev["time"] = to;
                    changed = true;
                }
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", trf("{} at {:.3f} s{}", ev.value("name", std::string()), t, server ? " (server)" : "").c_str());
        }
        ImGui::PopID();
    }
    if (hit("##events", x0, std::min(x1, endX), row.y, kRowHeight) && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        events.push_back({{"time", std::clamp(static_cast<float>(view_.snap(view_.time(io.MousePos.x))), 0.0f, length)}, {"name", "event"}, {"server", false}});
        selectedEvent_ = static_cast<int>(events.size()) - 1;
        changed = true;
    }
    // the playhead over the ruler and every lane, the end of the action, the place in time
    view_.drawPlayhead(dl, playhead_, r0.y, row.y + kRowHeight, true);
    ImGui::SetCursorScreenPos(ImVec2(x0, row.y + kRowHeight + 2.0f));
    const bool scrolls = view_.scrollbar("##time", laneW, length);
    ImGui::SetCursorScreenPos(ImVec2(row.x, row.y + kRowHeight + (scrolls ? ImGui::GetStyle().ScrollbarSize : 0.0f) + 4.0f));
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
        if (me::editor::ui::smallButton(tr("Remove event"), tr("Delete"))) {
            events.erase(events.begin() + selectedEvent_);
            selectedEvent_ = -1;
            changed = true;
        }
    } else {
        ImGui::TextDisabled("%s", tr("Double-click the events row: new event. Red: server (gameplay), blue: cosmetic (clients)."));
    }

    // ---- keys: the same as in every timeline of the editor
    if (focused && !io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) playing_ = !playing_;
        if (ImGui::IsKeyPressed(ImGuiKey_Home, false)) playhead_ = 0.0f;
        if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && selectedEvent_ >= 0 && selectedEvent_ < static_cast<int>(events.size())) {
            events.erase(events.begin() + selectedEvent_);
            selectedEvent_ = -1;
            changed = true;
        }
    }
    if (changed) {
        document_.changed();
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
    if (file_.empty() || view.playing || view.selected == kInvalidEntity || !view.world) return;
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
