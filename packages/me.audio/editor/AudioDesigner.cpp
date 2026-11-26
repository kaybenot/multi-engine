#include "AudioDesigner.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>

#include "AudioUi.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/CurveEditor.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/editor/Widgets.h"
#include "me/runtime/Project.h"

namespace me::editor {
namespace fs = std::filesystem;
using namespace me::audio;

namespace {

constexpr float kRulerHeight = 26.0f;
constexpr float kTrackHeight = 62.0f;
constexpr float kEdge = 6.0f;    // pixels of a clip's right edge that resize it
constexpr float kHandle = 5.0f;  // radius of a fade handle

// What was copied (Ctrl+C): clips with their start relative to the earliest one and their track relative to
// the topmost one. Shared by every event, so clips can be carried from one event to another.
struct Copied {
    int track = 0;
    AudioInstrument instrument;
};
std::vector<Copied> g_clipboard;

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

}  // namespace

void AudioDesigner::stopPreview() {
    AudioEngine::instance().stop(preview_, true);
    preview_ = 0;
}

AudioDesigner::AudioDesigner() {
    doc_.bind({
        .snapshot = [this] { return event_.toJson(); },
        .restore = [this](const nlohmann::json& j) {
            event_ = AudioEventDesc::fromJson(j);
            fixSelection();
        },
        .save = [this](std::string* error) {
            if (!loaded_ || !writeAudioEvent(path_, event_, error)) return false;
            AudioEngine::instance().reloadProject();  // what games and play mode hear
            return true;
        },
    });
}

void AudioDesigner::drawWindow(EditorContext& context, bool& open, bool focus) {
    ImGui::SetNextWindowSize(ImVec2(1180, 700), ImGuiCond_FirstUseEver);
    if (focus) ImGui::SetNextWindowFocus();
    if (ImGui::Begin(doc_.title(tr("Audio Designer"), "AudioDesigner").c_str(), &open)) {
        doc_.handleShortcuts();
        draw(context);
    }
    ImGui::End();
    if (!open && doc_.dirty()) {  // closing with unsaved changes: ask first
        open = true;
        doc_.guard([&open] { open = false; });
    }
    doc_.endFrame();
    doc_.drawGuard();
}

void AudioDesigner::open(EditorContext& context, const fs::path& file) {
    if (file == path_ && loaded_) return;
    doc_.guard([this, &context, file] { load(context, file); });
}

void AudioDesigner::load(EditorContext& context, const fs::path& file) {
    stopPreview();
    path_ = file;
    const AssetInfo* info = context.assets().findByPath(file);
    asset_ = info ? info->id : 0;
    std::string error;
    loaded_ = readAudioEvent(file, event_, &error);
    error_ = error;
    selection_.clear();
    track_ = event_.tracks.empty() ? -1 : 0;
    instrument_ = track_ >= 0 && !event_.tracks[0].instruments.empty() ? 0 : -1;
    if (instrument_ >= 0) selection_.insert({track_, instrument_});
    curve_.clear();
    automationOpen_.clear();
    solo_.clear();
    cursor_ = 0.0;
    fit_ = true;
    previewParams_.clear();
    for (const AudioParameterDesc& p : event_.parameters) previewParams_[p.name] = p.defaultValue;
    doc_.opened();
}

void AudioDesigner::reloadIfChanged(EditorContext& context, const fs::path& file) {
    if (file != path_ || path_.empty() || drag_ != Drag::None || doc_.dirty()) return;  // unsaved edits win
    AudioEventDesc disk;
    if (!readAudioEvent(file, disk)) return;
    if (loaded_ && disk.toJson() == event_.toJson()) return;  // our own save
    // changed by someone else (a tool, a text editor): take it, keep the selection where it still fits
    event_ = std::move(disk);
    loaded_ = true;
    error_.clear();
    fixSelection();
    for (const AudioParameterDesc& p : event_.parameters) previewParams_.try_emplace(p.name, p.defaultValue);
    doc_.opened();
    (void)context;
}

void AudioDesigner::filesChanged() {
    waves_.clear();
    problems_.clear();
}

void AudioDesigner::save(EditorContext& context) {
    if (loaded_) doc_.changed();
    (void)context;
}

// ------------------------------------------------------------------------------------ selection

void AudioDesigner::selectOnly(int track, int instrument) {
    selection_.clear();
    track_ = track;
    instrument_ = instrument;
    if (track >= 0 && instrument >= 0) selection_.insert({track, instrument});
}

AudioInstrument* AudioDesigner::primary() {
    if (track_ < 0 || track_ >= static_cast<int>(event_.tracks.size())) return nullptr;
    auto& list = event_.tracks[static_cast<size_t>(track_)].instruments;
    if (instrument_ < 0 || instrument_ >= static_cast<int>(list.size())) return nullptr;
    return &list[static_cast<size_t>(instrument_)];
}

// After the event changed under the selection (undo, a reload): what no longer exists is dropped.
void AudioDesigner::fixSelection() {
    std::erase_if(selection_, [&](const Clip& c) {
        return c.first < 0 || c.first >= static_cast<int>(event_.tracks.size()) ||
               c.second >= static_cast<int>(event_.tracks[static_cast<size_t>(c.first)].instruments.size());
    });
    if (track_ >= static_cast<int>(event_.tracks.size())) track_ = event_.tracks.empty() ? -1 : 0;
    if (track_ < 0 || instrument_ >= static_cast<int>(event_.tracks[static_cast<size_t>(track_)].instruments.size())) instrument_ = -1;
    std::erase_if(automationOpen_, [&](int t) { return t >= static_cast<int>(event_.tracks.size()); });
    std::erase_if(solo_, [&](int t) { return t >= static_cast<int>(event_.tracks.size()); });
}

void AudioDesigner::deleteSelection() {
    // from the back of every track: the indexes before it stay what they are
    for (auto it = selection_.rbegin(); it != selection_.rend(); ++it) {
        auto& list = event_.tracks[static_cast<size_t>(it->first)].instruments;
        if (it->second < static_cast<int>(list.size())) list.erase(list.begin() + it->second);
    }
    selection_.clear();
    instrument_ = -1;
}

void AudioDesigner::copySelection() {
    if (selection_.empty()) return;
    g_clipboard.clear();
    float first = FLT_MAX;
    int top = INT_MAX;
    for (const Clip& c : selection_) {
        first = std::min(first, event_.tracks[static_cast<size_t>(c.first)].instruments[static_cast<size_t>(c.second)].start);
        top = std::min(top, c.first);
    }
    for (const Clip& c : selection_) {
        Copied copy{c.first - top, event_.tracks[static_cast<size_t>(c.first)].instruments[static_cast<size_t>(c.second)]};
        copy.instrument.start -= first;
        g_clipboard.push_back(std::move(copy));
    }
}

void AudioDesigner::paste(double at, int track) {
    if (g_clipboard.empty()) return;
    if (event_.tracks.empty()) event_.tracks.push_back(AudioTrack{});
    track = std::clamp(track, 0, static_cast<int>(event_.tracks.size()) - 1);
    selection_.clear();
    for (const Copied& copy : g_clipboard) {
        const int t = std::min(track + copy.track, static_cast<int>(event_.tracks.size()) - 1);
        AudioInstrument in = copy.instrument;
        in.start = static_cast<float>(std::max(0.0, at + in.start));
        auto& list = event_.tracks[static_cast<size_t>(t)].instruments;
        list.push_back(std::move(in));
        selection_.insert({t, static_cast<int>(list.size()) - 1});
        track_ = t;
        instrument_ = static_cast<int>(list.size()) - 1;
    }
}

void AudioDesigner::duplicateSelection() {
    if (selection_.empty()) return;
    // right after the selection: its length further on
    float first = FLT_MAX, last = 0.0f;
    for (const Clip& c : selection_) {
        const AudioInstrument& in = event_.tracks[static_cast<size_t>(c.first)].instruments[static_cast<size_t>(c.second)];
        first = std::min(first, in.start);
        last = std::max(last, in.start + instrumentLength(in));
    }
    const std::set<Clip> source = selection_;
    selection_.clear();
    for (const Clip& c : source) {
        auto& list = event_.tracks[static_cast<size_t>(c.first)].instruments;
        AudioInstrument copy = list[static_cast<size_t>(c.second)];
        copy.start += last - first;
        list.push_back(std::move(copy));
        selection_.insert({c.first, static_cast<int>(list.size()) - 1});
        track_ = c.first;
        instrument_ = static_cast<int>(list.size()) - 1;
    }
}

// The selected clips go `delta` tracks down (up when negative), as far as there are tracks.
void AudioDesigner::moveSelectionToTracks(int delta) {
    if (delta == 0 || selection_.empty()) return;
    const int tracks = static_cast<int>(event_.tracks.size());
    int top = INT_MAX, bottom = INT_MIN;
    for (const Clip& c : selection_) {
        top = std::min(top, c.first);
        bottom = std::max(bottom, c.first);
    }
    delta = std::clamp(delta, -top, tracks - 1 - bottom);
    if (delta == 0) return;
    struct Moving {
        int track;
        AudioInstrument instrument;
        bool primary;
    };
    std::vector<Moving> moving;
    for (auto it = selection_.rbegin(); it != selection_.rend(); ++it) {
        auto& list = event_.tracks[static_cast<size_t>(it->first)].instruments;
        moving.push_back({it->first + delta, std::move(list[static_cast<size_t>(it->second)]), it->first == track_ && it->second == instrument_});
        list.erase(list.begin() + it->second);
    }
    selection_.clear();
    for (Moving& m : moving) {
        auto& list = event_.tracks[static_cast<size_t>(m.track)].instruments;
        list.push_back(std::move(m.instrument));
        selection_.insert({m.track, static_cast<int>(list.size()) - 1});
        if (m.primary) {
            track_ = m.track;
            instrument_ = static_cast<int>(list.size()) - 1;
        }
    }
}

// Where clips snap to besides the grid: the edges of the clips that are not being moved, the playhead, the
// loop region.
std::vector<double> AudioDesigner::snapEdges() const {
    std::vector<double> edges{0.0, cursor_};
    if (event_.loopRegion) {
        edges.push_back(event_.loopStart);
        edges.push_back(event_.loopEnd);
    }
    for (size_t t = 0; t < event_.tracks.size(); ++t)
        for (size_t i = 0; i < event_.tracks[t].instruments.size(); ++i) {
            if (selected(static_cast<int>(t), static_cast<int>(i))) continue;
            const AudioInstrument& in = event_.tracks[t].instruments[i];
            edges.push_back(in.start);
            edges.push_back(in.start + instrumentLength(in));
        }
    return edges;
}

float AudioDesigner::instrumentLength(const AudioInstrument& in) const {
    if (in.length > 0.0f) return in.length;
    float longest = 0.0f;
    for (const AudioEventSound& s : in.sounds) longest = std::max(longest, AudioEngine::instance().soundLength(s.source));
    return longest > 0.0f ? longest : 1.0f;
}

float AudioDesigner::timelineEnd() const {
    float end = event_.loopRegion ? event_.loopEnd : 0.0f;
    for (const AudioTrack& t : event_.tracks)
        for (const AudioInstrument& in : t.instruments) end = std::max(end, in.start + instrumentLength(in));
    return std::max(2.0f, end);
}

Vec3 AudioDesigner::previewPosition() const {
    const float a = previewAngle_ * 0.0174532925f;
    return {std::sin(a) * previewDistance_, 0.0f, -std::cos(a) * previewDistance_};
}

void AudioDesigner::play(EditorContext& context, double from) {
    stopPreview();
    PlayParams p;
    p.owner = this;
    p.positioned = preview3d_;
    p.position = previewPosition();
    p.startTime = static_cast<float>(std::max(0.0, from));
    for (const auto& [name, value] : previewParams_) p.parameters.emplace_back(name, value);
    auto desc = std::make_shared<AudioEventDesc>(event_);
    if (!solo_.empty())  // solo is for listening: the preview's copy mutes the other tracks
        for (size_t t = 0; t < desc->tracks.size(); ++t)
            if (!solo_.count(static_cast<int>(t))) desc->tracks[t].mute = true;
    preview_ = AudioEngine::instance().play(asset_, std::move(desc), p);
    if (!preview_ && !AudioEngine::instance().running()) logWarn("{}", tr("No sound: the audio engine could not start (see the console)."));
    (void)context;
}

void AudioDesigner::togglePlay(EditorContext& context) {
    AudioEngine& engine = AudioEngine::instance();
    if (preview_ && engine.playing(preview_)) {
        cursor_ = std::max(0.0f, engine.timelinePosition(preview_));  // stop where it is: Space again goes on from here
        engine.stop(preview_);
    } else {
        play(context, cursor_ >= timelineEnd() - 0.01 ? 0.0 : cursor_);
    }
}

// ------------------------------------------------------------------------------------ window

void AudioDesigner::draw(EditorContext& context) {
    const float fs = ImGui::GetFontSize();
    if (ImGui::BeginChild("browser", ImVec2(fs * 15, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX)) drawBrowser(context);
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild("event", ImVec2(0, 0))) {
        if (!loaded_) {
            if (!error_.empty()) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", error_.c_str());
            ui::emptyState(tr("Open an audio event"), tr("Pick one on the left, or create one with New event."), ui::Icon::Audio);
        } else {
            if (preview_ && !AudioEngine::instance().playing(preview_)) preview_ = 0;
            drawTransport(context);
            drawParameters(context);
            const float timelineH = std::max(fs * 9, ImGui::GetContentRegionAvail().y * 0.55f);
            if (ImGui::BeginChild("timeline", ImVec2(0, timelineH), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
                drawTimeline(context);
            ImGui::EndChild();
            if (ImGui::BeginChild("details", ImVec2(0, 0))) drawDetails(context);
            ImGui::EndChild();
        }
    }
    ImGui::EndChild();
}

const std::string& AudioDesigner::problemsOf(EditorContext& context, const AssetInfo& info) {
    const auto [it, added] = problems_.try_emplace(info.id);
    if (!added) return it->second;
    AudioEventDesc d;
    std::string error;
    if (!readAudioEvent(info.path, d, &error)) {
        it->second = error;
        return it->second;
    }
    std::string& out = it->second;
    const std::vector<AssetId> sounds = d.allSounds();
    if (sounds.empty()) out += tr("No sound in it.");
    for (AssetId sound : sounds) {
        const AssetInfo* s = context.assets().find(sound);
        if (s && s->type == AssetType::Audio) continue;
        if (!out.empty()) out += "\n";
        out += trf("A sound file is missing ({}).", AssetDatabase::idToString(sound));
    }
    if (!d.bus.empty() && d.bus != "Master") {
        const std::vector<std::string> buses = audioui::busNames(context);
        if (std::find(buses.begin(), buses.end(), d.bus) == buses.end()) {
            if (!out.empty()) out += "\n";
            out += trf("Its bus '{}' is not in the mixer: it plays on Master.", d.bus);
        }
    }
    return out;
}

// Scenes and prefabs that name the event (its asset id is in their text).
void AudioDesigner::findUses(EditorContext& context, const AssetInfo& info) {
    usesOf_ = info.id;
    uses_.clear();
    const std::string id = AssetDatabase::idToString(info.id);
    for (const AssetInfo* other : context.assets().all()) {
        if (other->type != AssetType::Scene && other->type != AssetType::Prefab) continue;
        std::ifstream in(other->path, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (text.find(id) != std::string::npos) uses_.push_back(other->relative);
    }
    usesOpen_ = true;
}

void AudioDesigner::drawBrowser(EditorContext& context) {
    AudioEngine& engine = AudioEngine::instance();
    const fs::path eventsDir = context.project().audioDir() / "Events";
    if (ui::button(tr("New event"), ui::Icon::Plus)) {
        AudioEventDesc d;
        d.tracks.push_back(AudioTrack{});
        const fs::path file = audioui::uniqueFile(eventsDir, "New Audio Event", ".audioevent");
        std::string error;
        if (writeAudioEvent(file, d, &error)) {
            context.refreshAssets();
            open(context, file);
        } else {
            logError("{}", error);
        }
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    {
        ::me::editor::UndoService::Ignore search;
        audioui::inputText("##filter", filter_);
    }
    if (filter_.empty() && !ImGui::IsItemActive()) {
        const ImVec2 r = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(ImVec2(r.x + ImGui::GetStyle().FramePadding.x, r.y + ImGui::GetStyle().FramePadding.y),
                                            ImGui::GetColorU32(ImGuiCol_TextDisabled), tr("Search"));
    }
    const std::string lowerFilter = lower(filter_);
    ImGui::Separator();
    std::string folder;
    for (const AssetInfo* info : context.assets().all()) {
        if (info->type != AssetType::AudioEvent) continue;
        const fs::path rel = info->path.lexically_relative(eventsDir);
        const bool inEvents = !rel.empty() && *rel.begin() != "..";
        const std::string name = pathToUtf8(inEvents ? fs::path(rel).replace_extension() : info->path.stem());
        if (!lowerFilter.empty() && lower(name).find(lowerFilter) == std::string::npos) continue;
        // folders as headers
        const std::string parent = pathToUtf8(fs::path(name).parent_path());
        if (parent != folder) {
            folder = parent;
            if (!folder.empty()) ImGui::TextDisabled("%s/", folder.c_str());
        }
        const std::string label = pathToUtf8(fs::path(name).filename());
        ImGui::PushID(info->relative.c_str());
        if (!folder.empty()) ImGui::Indent(ImGui::GetFontSize() * 0.8f);
        // one click: hear it
        if (ui::iconButton("audition", ui::Icon::Play, tr("Play it"))) {
            stopPreview();
            PlayParams p;
            p.owner = this;
            preview_ = info->path == path_ && loaded_ ? engine.play(asset_, std::make_shared<AudioEventDesc>(event_), p) : engine.play(info->id, p);
        }
        ImGui::SameLine();
        const std::string& problems = problemsOf(context, *info);
        if (!problems.empty()) {
            ui::icon(ui::Icon::Warning, ui::color(ui::Role::Warn));
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", problems.c_str());
            ImGui::SameLine();
        }
        if (ImGui::Selectable(label.c_str(), info->path == path_)) open(context, info->path);
        if (ImGui::BeginDragDropSource()) {  // onto an AudioEmitter's field
            ImGui::SetDragDropPayload("ME_ASSET", &info->id, sizeof(AssetId));
            ImGui::TextUnformatted(label.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginPopupContextItem("eventMenu")) {
            if (ImGui::MenuItem(tr("Show in Project"))) context.selectFile(info->path);
            if (ImGui::MenuItem(tr("Find uses"))) findUses(context, *info);
            ImGui::EndPopup();
        }
        if (!folder.empty()) ImGui::Unindent(ImGui::GetFontSize() * 0.8f);
        ImGui::PopID();
    }
    if (usesOpen_) {
        ImGui::OpenPopup("uses");
        usesOpen_ = false;
    }
    if (ImGui::BeginPopup("uses")) {
        const AssetInfo* info = context.assets().find(usesOf_);
        ImGui::TextUnformatted(trf("Scenes and prefabs that use {}", info ? pathToUtf8(info->path.stem()) : std::string("?")).c_str());
        ImGui::Separator();
        if (uses_.empty()) ImGui::TextDisabled("%s", tr("None. (Game code may still play it: search the scripts for its name.)"));
        for (const std::string& use : uses_)
            if (ImGui::Selectable(use.c_str())) context.selectFile(context.project().root / pathFromUtf8(use));
        ImGui::EndPopup();
    }
}

// The source dragged around the listener, seen from above: where the preview is heard from.
void AudioDesigner::drawPreviewPad() {
    AudioEngine& engine = AudioEngine::instance();
    const float size = ImGui::GetFontSize() * 13.0f;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("pad", ImVec2(size, size));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 centre(p0.x + size * 0.5f, p0.y + size * 0.5f);
    const float reach = std::max(event_.effectiveCullDistance(), event_.maxDistance) * 1.1f;
    const float scale = size * 0.5f / std::max(1.0f, reach);  // pixels per meter
    dl->AddRectFilled(p0, ImVec2(p0.x + size, p0.y + size), ImGui::GetColorU32(ImGuiCol_FrameBg), ui::rounding(ui::Shape::Frame));
    dl->PushClipRect(p0, ImVec2(p0.x + size, p0.y + size), true);
    dl->AddCircle(centre, event_.minDistance * scale, ui::color(ui::Role::Loop), 48);
    dl->AddCircle(centre, event_.maxDistance * scale, ui::color(ui::Role::Loop, 0.6f), 64);
    if (event_.effectiveCullDistance() > event_.maxDistance) dl->AddCircle(centre, event_.effectiveCullDistance() * scale, ui::color(ui::Role::TextDim, 0.6f), 64);
    // the listener looks up the pad
    dl->AddTriangleFilled(ImVec2(centre.x, centre.y - 8), ImVec2(centre.x - 6, centre.y + 6), ImVec2(centre.x + 6, centre.y + 6), ui::color(ui::Role::Text));
    if (ImGui::IsItemActive()) {
        const ImVec2 m = ImGui::GetIO().MousePos;
        const float dx = (m.x - centre.x) / scale, dz = (m.y - centre.y) / scale;
        previewDistance_ = std::min(reach, std::sqrt(dx * dx + dz * dz));
        previewAngle_ = std::atan2(dx, -dz) * 57.2957795f;
        engine.setPosition(preview_, previewPosition(), {0, 0, -1});
    }
    const Vec3 at = previewPosition();
    const ImVec2 source(centre.x + at.x * scale, centre.y + at.z * scale);
    dl->AddCircleFilled(source, 6.0f, ui::color(ui::Role::Accent));
    dl->AddCircle(source, 6.0f, ui::color(ui::Role::Handle));
    dl->PopClipRect();
    ImGui::TextDisabled("%s", trf("{:.1f} m, {:.0f} deg - heard at {:+.1f} dB", previewDistance_, previewAngle_,
                                  ui::toDb(std::max(1e-6f, event_.gainAt(previewDistance_)))).c_str());
    ui::hint(tr("Drag the sound around you (you look up the pad). The circles: full volume up to the inner one, the event's reach at the outer."));
}

void AudioDesigner::drawTransport(EditorContext& context) {
    AudioEngine& engine = AudioEngine::instance();
    const bool playing = preview_ && engine.playing(preview_);
    ImGui::TextUnformatted(pathToUtf8(path_.stem()).c_str());
    ImGui::SameLine();
    if (ui::button(playing ? tr("Stop") : tr("Play"), playing ? ui::Icon::Stop : ui::Icon::Play)) togglePlay(context);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Plays what is on screen from the playhead (Space). Click the ruler to move the playhead."));
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyPressed(ImGuiKey_Space) && !ImGui::GetIO().WantTextInput) togglePlay(context);
    ImGui::SameLine();
    if (ui::iconButton("toStart", ui::Icon::Step, tr("Playhead to the start (Home)"))) {
        cursor_ = 0.0;
        if (playing) engine.seek(preview_, 0.0f);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!playing);
    if (ui::button(tr("Release loop"))) engine.release(preview_);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", tr("Lets it end: the playhead leaves the loop region (game code: AudioInstance.Release)."));
    ImGui::EndDisabled();
    ImGui::SameLine();
    const double t = playing ? engine.timelinePosition(preview_) : cursor_;
    ImGui::TextDisabled("%7.2f s", t);
    ImGui::SameLine();
    if (ui::button(tr("3D"), ui::Icon::None, tr("Where the preview is heard from"), preview3d_)) ImGui::OpenPopup("pad");
    if (ImGui::BeginPopup("pad")) {
        ::me::editor::UndoService::Ignore previewOnly;
        if (ImGui::Checkbox(tr("Preview in 3D"), &preview3d_) && playing) play(context, t);  // another kind of voice: started again
        ImGui::BeginDisabled(!preview3d_ || !event_.spatial);
        drawPreviewPad();
        ImGui::EndDisabled();
        if (!event_.spatial) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("The event is 2D (Event > 3D sound)."));
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ::me::editor::UndoService::Ignore view;  // how the event is shown and heard, not what it is (the loop region below marks its own edit)
    ImGui::Checkbox(tr("Snap"), &view_.snapping);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Clips move in steps of 0.05 s and stick to each other's edges and the playhead (hold Shift to move freely)."));
    ImGui::SameLine();
    if (ui::button(tr("Fit"), ui::Icon::None, tr("Shows the whole event (F). Ctrl + wheel zooms at the cursor, the middle button pans."))) fit_ = true;
    ImGui::SameLine();
    bool loop = event_.loopRegion;
    if (ImGui::Checkbox(tr("Loop region"), &loop)) {
        event_.loopRegion = loop;
        if (loop && event_.loopEnd <= event_.loopStart + 0.01f) {
            event_.loopStart = 0.0f;
            event_.loopEnd = std::max(1.0f, timelineEnd());
        }
        save(context);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The playhead jumps back from its end to its start until the event is released or stopped. Drag its ends on the ruler."));
    if (event_.loopRegion) {
        ImGui::SameLine();
        if (ui::iconButton("playLoop", ui::Icon::Refresh, tr("Play the loop region"))) play(context, event_.loopStart);
    }
    if (doc_.dirty()) {
        ImGui::SameLine();
        if (ui::button(tr("Save"), ui::Icon::Check, tr("Writes the event (Ctrl+S)"))) doc_.save();
    }
}

void AudioDesigner::drawParameters(EditorContext& context) {
    AudioEngine& engine = AudioEngine::instance();
    bool changed = false;
    int remove = -1;
    for (size_t i = 0; i < event_.parameters.size(); ++i) {
        AudioParameterDesc& p = event_.parameters[i];
        ImGui::PushID(static_cast<int>(i));
        float& value = previewParams_.try_emplace(p.name, p.defaultValue).first->second;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
        {
            ::me::editor::UndoService::Ignore previewOnly;  // a preview value, not part of the event
            if (ImGui::SliderFloat(p.name.c_str(), &value, p.min, p.max, "%.2f")) engine.setParameter(preview_, p.name, value);
        }
        if (preview_ && engine.playing(preview_) && p.seekSpeed > 0.0f && ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", trf("Now: {:.2f}", engine.parameter(preview_, p.name)).c_str());
        ImGui::SameLine();
        if (ui::iconButton("edit", ui::Icon::Gear, tr("Edit the parameter"))) ImGui::OpenPopup("param");
        if (ImGui::BeginPopup("param")) {
            std::string name = p.name;
            if (audioui::inputText(tr("Name"), name) && !name.empty() && !event_.findParameter(name)) {
                // automation and conditions follow the rename
                for (AudioTrack& t : event_.tracks) {
                    for (AutomationCurve& c : t.automation)
                        if (c.parameter == p.name) c.parameter = name;
                    for (AudioInstrument& in : t.instruments)
                        if (in.conditionParameter == p.name) in.conditionParameter = name;
                }
                previewParams_[name] = value;
                p.name = name;
                changed = true;
            }
            changed |= ImGui::DragFloat(tr("Min"), &p.min, 0.05f);
            changed |= ImGui::DragFloat(tr("Max"), &p.max, 0.05f);
            if (p.max < p.min) p.max = p.min;
            changed |= ImGui::SliderFloat(tr("Default"), &p.defaultValue, p.min, p.max, "%.2f");
            changed |= ImGui::DragFloat(tr("Seek speed (per s)"), &p.seekSpeed, 0.05f, 0.0f, 1000.0f, p.seekSpeed > 0.0f ? "%.2f" : "instant");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("How fast the value follows what game code sets (smooth RPM, intensity). 0 = at once."));
            if (ui::button(tr("Delete parameter"), ui::Icon::Close)) {
                remove = static_cast<int>(i);
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine(0, ImGui::GetFontSize());
        ImGui::PopID();
    }
    if (remove >= 0) {
        event_.parameters.erase(event_.parameters.begin() + remove);
        changed = true;
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
    {
        ::me::editor::UndoService::Ignore typing;  // the name of a parameter to add
        audioui::inputText("##newparam", newParameter_);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(newParameter_.empty() || event_.findParameter(newParameter_));
    if (ui::button(tr("+ Parameter"))) {
        AudioParameterDesc p;
        p.name = newParameter_;
        event_.parameters.push_back(p);
        previewParams_[p.name] = 0.0f;
        newParameter_.clear();
        changed = true;
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", tr("A value game code sets on the playing event (AudioInstance.SetParameter, Audio.SetParameter): it drives automation and conditions."));
    // global parameters (audio.project.json): sliders only
    for (const AudioParameterDesc& g : audioui::parametersOf(context, AudioEventDesc{})) {
        ImGui::SameLine(0, ImGui::GetFontSize());
        float v = engine.globalParameter(g.name);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
        ::me::editor::UndoService::Ignore previewOnly;
        if (ImGui::SliderFloat((g.name + " (global)").c_str(), &v, g.min, g.max, "%.2f")) engine.setGlobalParameter(g.name, v, true);
    }
    if (changed) save(context);
}

// ------------------------------------------------------------------------------------ the timeline

void AudioDesigner::drawTimeline(EditorContext& context) {
    AudioEngine& engine = AudioEngine::instance();
    const float fs = ImGui::GetFontSize();
    const float headerW = fs * 13.0f;
    const double length = timelineEnd();
    const bool playing = preview_ && engine.playing(preview_);
    const double playhead = playing ? engine.timelinePosition(preview_) : cursor_;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float scrollbar = ImGui::GetStyle().ScrollbarSize;
    const ImVec2 lanesMin(origin.x + headerW, origin.y);
    const ImVec2 lanesMax(origin.x + avail.x - scrollbar, origin.y + avail.y - scrollbar);
    const float laneW = std::max(40.0f, lanesMax.x - lanesMin.x);
    bool changed = false;
    const ImGuiIO& io = ImGui::GetIO();
    const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

    view_.begin(lanesMin, lanesMax, length);
    if (fit_ || (focused && !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F) && !io.KeyCtrl)) {
        view_.fit(0.0, length);
        fit_ = false;
    }

    // ---- the ruler: the loop region's handles, the playhead (click or drag)
    if (ui::button(tr("Add track"), ui::Icon::Plus)) {
        AudioTrack t;
        t.name = "Audio " + std::to_string(event_.tracks.size() + 1);
        event_.tracks.push_back(t);
        selectOnly(static_cast<int>(event_.tracks.size()) - 1, -1);
        changed = true;
    }
    const ImVec2 r0(lanesMin.x, origin.y), r1(lanesMax.x, origin.y + kRulerHeight);
    view_.drawRuler(dl, r0, r1);
    dl->PushClipRect(r0, r1, true);
    const float lx0 = view_.x(event_.loopStart), lx1 = view_.x(event_.loopEnd);
    if (event_.loopRegion) {
        const ImU32 loopColor = ui::color(ui::Role::Loop);
        dl->AddRectFilled(ImVec2(lx0, r1.y - 7), ImVec2(lx1, r1.y), ui::color(ui::Role::Loop, 0.8f));
        dl->AddRectFilled(ImVec2(lx0 - 2, r0.y + 4), ImVec2(lx0 + 2, r1.y), loopColor);
        dl->AddRectFilled(ImVec2(lx1 - 2, r0.y + 4), ImVec2(lx1 + 2, r1.y), loopColor);
    }
    dl->PopClipRect();
    double rulerTime = 0.0;
    const bool rulerActive = view_.rulerInput("ruler", r0, r1, &rulerTime);
    const bool rulerHovered = ImGui::IsItemHovered();
    if (event_.loopRegion && rulerHovered && (std::fabs(io.MousePos.x - lx0) < kEdge || std::fabs(io.MousePos.x - lx1) < kEdge))
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    if (ImGui::IsItemActivated()) {
        drag_ = Drag::Scrub;
        if (event_.loopRegion) {
            if (std::fabs(io.MousePos.x - lx0) < kEdge) drag_ = Drag::LoopStart;
            else if (std::fabs(io.MousePos.x - lx1) < kEdge) drag_ = Drag::LoopEnd;
            else if (io.MousePos.x > lx0 && io.MousePos.x < lx1 && io.MousePos.y > r1.y - 9) drag_ = Drag::LoopMove, dragOffset_ = rulerTime - event_.loopStart;
        }
    }
    if (rulerActive) {
        const std::vector<double> edges = snapEdges();
        const float t = static_cast<float>(view_.snap(rulerTime, &edges));
        switch (drag_) {
            case Drag::LoopStart: event_.loopStart = std::clamp(t, 0.0f, event_.loopEnd - 0.05f); break;
            case Drag::LoopEnd: event_.loopEnd = std::max(t, event_.loopStart + 0.05f); break;
            case Drag::LoopMove: {
                const float len = event_.loopEnd - event_.loopStart;
                event_.loopStart = std::max(0.0f, static_cast<float>(view_.snap(rulerTime - dragOffset_, &edges)));
                event_.loopEnd = event_.loopStart + len;
                break;
            }
            case Drag::Scrub:
                cursor_ = std::max(0.0, io.KeyShift ? rulerTime : view_.snap(rulerTime));
                if (playing) engine.seek(preview_, static_cast<float>(cursor_));  // the sound follows the playhead
                break;
            default: break;
        }
    }
    if (ImGui::IsItemDeactivated()) {
        if (drag_ == Drag::LoopStart || drag_ == Drag::LoopEnd || drag_ == Drag::LoopMove) changed = true;
        drag_ = Drag::None;
    }

    // ---- the tracks (they scroll up and down; time scrolls with the view)
    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + kRulerHeight));
    clipRects_.clear();
    rowsLast_.swap(rows_);
    rows_.clear();
    if (ImGui::BeginChild("tracks", ImVec2(avail.x, std::max(1.0f, avail.y - kRulerHeight - scrollbar)), ImGuiChildFlags_None,
                          ImGuiWindowFlags_AlwaysVerticalScrollbar | (io.KeyCtrl || io.KeyShift ? ImGuiWindowFlags_NoScrollWithMouse : 0))) {
        ImDrawList* lanes = ImGui::GetWindowDrawList();
        const ImVec2 childOrigin = ImGui::GetCursorScreenPos();
        view_.drawGrid(lanes, ImGui::GetWindowPos().y, ImGui::GetWindowPos().y + ImGui::GetWindowHeight());
        for (int t = 0; t < static_cast<int>(event_.tracks.size()); ++t) drawTrackRow(context, t, ImVec2(childOrigin.x, ImGui::GetCursorScreenPos().y), headerW, laneW, changed);
        if (event_.tracks.empty()) ImGui::TextDisabled("%s", tr("No tracks: Add track adds one."));
        // a box dragged over empty space selects what it touches
        ImVec2 a, b;
        if (box_.update(lanes, &a, &b)) {
            selection_ = boxBase_;
            for (const ClipRect& c : clipRects_)
                if (c.min.x < b.x && c.max.x > a.x && c.min.y < b.y && c.max.y > a.y) selection_.insert(c.clip);
            if (!selection_.empty() && !selected(track_, instrument_)) {
                track_ = selection_.begin()->first;
                instrument_ = selection_.begin()->second;
            }
        }
        view_.drawPlayhead(lanes, playhead, ImGui::GetWindowPos().y, ImGui::GetWindowPos().y + ImGui::GetWindowHeight(), false);
    }
    ImGui::EndChild();
    view_.drawPlayhead(dl, playhead, r0.y, r1.y, true);
    ImGui::SetCursorScreenPos(ImVec2(lanesMin.x, lanesMax.y));
    view_.scrollbar("time", laneW, length);

    // ---- keys
    if (focused && !io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_Delete) && !selection_.empty()) deleteSelection(), changed = true;
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false)) copySelection();
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false) && !g_clipboard.empty()) paste(cursor_, std::max(0, track_)), changed = true;
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false) && !selection_.empty()) duplicateSelection(), changed = true;
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false)) {
            selection_.clear();
            for (size_t t = 0; t < event_.tracks.size(); ++t)
                for (size_t i = 0; i < event_.tracks[t].instruments.size(); ++i) selection_.insert({static_cast<int>(t), static_cast<int>(i)});
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Home)) {
            cursor_ = 0.0;
            if (playing) engine.seek(preview_, 0.0f);
        }
    }
    if (changed) save(context);
}

void AudioDesigner::drawTrackRow(EditorContext& context, int ti, ImVec2 origin, float headerW, float laneW, bool& changed) {
    AudioTrack& track = event_.tracks[static_cast<size_t>(ti)];
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float fs = ImGui::GetFontSize();
    const float rowH = kTrackHeight;
    ImGui::PushID(ti);

    // ---- the header: name; mute, solo, automation, volume, delete
    const bool current = track_ == ti;
    dl->AddRectFilled(origin, ImVec2(origin.x + 4, origin.y + rowH - 4), ui::seriesColor(ti, current ? 1.0f : 0.6f));
    ImGui::SetCursorScreenPos(ImVec2(origin.x + 8, origin.y));
    ImGui::SetNextItemWidth(headerW - 14);
    if (audioui::inputText("##name", track.name)) changed = true;
    if (ImGui::IsItemActivated()) track_ = ti;
    ImGui::SetCursorScreenPos(ImVec2(origin.x + 8, origin.y + ImGui::GetFrameHeightWithSpacing()));
    const bool muted = track.mute;
    if (muted) ImGui::PushStyleColor(ImGuiCol_Button, ui::colorVec(ui::Role::Bad, 0.75f));
    if (ImGui::SmallButton("M")) track.mute = !track.mute, changed = true;
    if (muted) ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Mute the track (saved with the event)."));
    ImGui::SameLine(0, 3);
    const bool solo = solo_.count(ti) != 0;
    if (solo) ImGui::PushStyleColor(ImGuiCol_Button, ui::colorVec(ui::Role::Warn, 0.75f));
    if (ImGui::SmallButton("S")) {
        if (solo) solo_.erase(ti);
        else solo_.insert(ti);
        if (preview_ && AudioEngine::instance().playing(preview_)) play(context, AudioEngine::instance().timelinePosition(preview_));
    }
    if (solo) ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Solo: the preview plays only soloed tracks. For listening; not saved."));
    ImGui::SameLine(0, 3);
    const bool automation = automationOpen_.count(ti) != 0;
    if (automation) ImGui::PushStyleColor(ImGuiCol_Button, ui::colorVec(ui::Role::Accent, 0.75f));
    if (ImGui::SmallButton(track.automation.empty() ? "A" : "A*")) {
        if (automation) automationOpen_.erase(ti);
        else automationOpen_.insert(ti);
        track_ = ti;
    }
    if (automation) ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Automation: curves of the track's volume or pitch against a parameter, in a lane under the track."));
    ImGui::SameLine(0, 3);
    ImGui::SetNextItemWidth(std::max(30.0f, origin.x + headerW - 6 - ImGui::GetCursorScreenPos().x - fs * 1.6f));
    if (ImGui::DragFloat("##volume", &track.volumeDb, 0.1f, -80.0f, 24.0f, "%+.1f dB")) changed = true;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The track's volume (drag; double-click to type)."));
    ImGui::SameLine(0, 3);
    bool removeTrack = false;
    if (ui::iconButton("delete", ui::Icon::Close, tr("Delete the track"), false, fs * 1.2f)) removeTrack = true;

    // ---- the lane
    const ImVec2 l0(origin.x + headerW, origin.y);
    const ImVec2 l1(l0.x + laneW, origin.y + rowH - 4);
    rows_.emplace_back(l0.y, l1.y);
    ImGui::SetCursorScreenPos(l0);
    ImGui::InvisibleButton("lane", ImVec2(laneW, rowH - 4), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const bool laneHovered = ImGui::IsItemHovered();
    const bool laneActive = ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    dl->PushClipRect(ImVec2(l0.x, std::max(l0.y, dl->GetClipRectMin().y)), ImVec2(l1.x, std::min(l1.y, dl->GetClipRectMax().y)), true);
    dl->AddRectFilled(l0, l1, ui::color(ti % 2 ? ui::Role::LaneAlt : ui::Role::Lane, 0.6f));
    if (event_.loopRegion) dl->AddRectFilled(ImVec2(view_.x(event_.loopStart), l0.y), ImVec2(view_.x(event_.loopEnd), l1.y), ui::color(ui::Role::Loop, 0.10f));

    // the clips
    int hovered = -1;
    enum class Zone { Body, Edge, FadeIn, FadeOut } zone = Zone::Body;
    for (size_t i = 0; i < track.instruments.size(); ++i) {
        const AudioInstrument& in = track.instruments[i];
        const float len = instrumentLength(in);
        const float x0 = view_.x(in.start);
        const float x1 = std::max(x0 + 8.0f, view_.x(in.start + len));
        const ImVec2 c0(x0, l0.y + 2), c1(x1, l1.y - 2);
        clipRects_.push_back({{ti, static_cast<int>(i)}, c0, c1});
        if (x1 < l0.x || x0 > l1.x) continue;
        const bool isSelected = selected(ti, static_cast<int>(i));
        const float round = ui::rounding(ui::Shape::Frame);
        dl->AddRectFilled(c0, c1, ui::seriesColor(ti, track.mute ? 0.18f : 0.38f), round);
        // the sound's shape: the first sound of the clip (a looping one repeats)
        if (!in.sounds.empty()) {
            if (const Waveform* wave = waves_.get(context, in.sounds.front().source); wave && wave->seconds > 0.0f) {
                const ImU32 waveColor = ui::color(ui::Role::Waveform, track.mute ? 0.35f : 0.8f);
                const float gain = dbToGain(std::min(in.volumeDb, 12.0f));
                dl->PushClipRect(ImVec2(std::max(c0.x, l0.x), c0.y), ImVec2(std::min(c1.x, l1.x), c1.y), true);
                if (in.loop) {
                    for (float at = 0.0f; at < len; at += wave->seconds)
                        WaveformCache::draw(dl, *wave, ImVec2(view_.x(in.start + at), c0.y), ImVec2(view_.x(in.start + at + wave->seconds), c1.y), 0.0f, wave->seconds,
                                            waveColor, gain);
                } else {
                    const float shown = std::min(len, wave->seconds);
                    WaveformCache::draw(dl, *wave, c0, ImVec2(view_.x(in.start + shown), c1.y), 0.0f, shown, waveColor, gain);
                }
                dl->PopClipRect();
            }
        }
        // fades: the corners they take off
        const float fadeIn = std::min(in.fadeIn, len) * view_.pxPerSecond;
        const float fadeOut = in.length > 0.0f ? std::min(in.fadeOut, len) * view_.pxPerSecond : 0.0f;
        const ImU32 shade = ImGui::GetColorU32(ImGuiCol_WindowBg, 0.7f);
        if (fadeIn > 1.0f) dl->AddTriangleFilled(c0, ImVec2(c0.x + fadeIn, c0.y), ImVec2(c0.x, c1.y), shade);
        if (fadeOut > 1.0f) dl->AddTriangleFilled(ImVec2(c1.x - fadeOut, c0.y), ImVec2(c1.x, c0.y), c1, shade);
        dl->AddRect(c0, c1, isSelected ? ui::color(ui::Role::Selection) : ui::seriesColor(ti), round, isSelected ? 2.0f : 1.0f);
        // label: name or the first sound, the condition below
        std::string label = in.name;
        if (label.empty() && !in.sounds.empty())
            if (const AssetInfo* s = context.assets().find(in.sounds.front().source)) label = pathToUtf8(s->path.stem());
        if (in.sounds.size() > 1) label += " (" + std::to_string(in.sounds.size()) + ")";
        if (in.loop) label += "  ~";
        dl->PushClipRect(ImVec2(std::max(c0.x, l0.x), c0.y), ImVec2(std::min(c1.x - 2, l1.x), c1.y), true);
        dl->AddText(ImVec2(c0.x + 5, c0.y + 3), ui::color(ui::Role::Text), label.empty() ? tr("(no sound)") : label.c_str());
        if (!in.conditionParameter.empty())
            dl->AddText(ImVec2(c0.x + 5, c1.y - fs - 2), ui::color(ui::Role::Warn),
                        trf("{} {:.2f}..{:.2f}", in.conditionParameter, in.conditionMin, in.conditionMax).c_str());
        else if (in.probability < 1.0f)
            dl->AddText(ImVec2(c0.x + 5, c1.y - fs - 2), ui::color(ui::Role::Warn), trf("{:.0f}%", in.probability * 100).c_str());
        dl->PopClipRect();
        // handles of the selected clip's fades
        const ImVec2 inHandle(c0.x + fadeIn, c0.y + kHandle + 1), outHandle(c1.x - fadeOut, c0.y + kHandle + 1);
        const bool inside = mouse.x >= c0.x && mouse.x <= c1.x && mouse.y >= c0.y && mouse.y <= c1.y;
        if (isSelected || (inside && laneHovered)) {
            dl->AddCircleFilled(inHandle, kHandle - 1, ui::color(ui::Role::Handle, 0.9f));
            if (in.length > 0.0f) dl->AddCircleFilled(outHandle, kHandle - 1, ui::color(ui::Role::Handle, 0.9f));
        }
        if (inside && laneHovered) {
            hovered = static_cast<int>(i);
            const auto near = [&](ImVec2 h) { return std::fabs(mouse.x - h.x) <= kHandle + 2 && std::fabs(mouse.y - h.y) <= kHandle + 2; };
            if (in.length > 0.0f && near(outHandle)) zone = Zone::FadeOut;
            else if (near(inHandle)) zone = Zone::FadeIn;
            else if (mouse.x >= c1.x - kEdge) zone = Zone::Edge;
            else zone = Zone::Body;
        }
    }
    dl->PopClipRect();
    if (laneHovered && hovered >= 0) {
        if (zone == Zone::Edge) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        else if (zone != Zone::Body) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    const double mouseTime = std::max(0.0, view_.time(mouse.x));

    // ---- press: select, start a drag
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
        if (hovered >= 0) {
            const Clip clip{ti, hovered};
            if (io.KeyCtrl) {  // add or take away
                if (selection_.count(clip)) selection_.erase(clip);
                else selection_.insert(clip);
            } else if (io.KeyShift) {
                selection_.insert(clip);
            } else if (!selection_.count(clip)) {
                selection_ = {clip};
            }
            track_ = ti;
            instrument_ = hovered;
            if (selection_.count(clip)) {
                drag_ = zone == Zone::Edge ? Drag::Resize : zone == Zone::FadeIn ? Drag::FadeIn : zone == Zone::FadeOut ? Drag::FadeOut : Drag::Move;
                grabTime_ = mouseTime;
                grabTrack_ = ti;
                moved_ = false;
                origins_.clear();
                for (const Clip& c : selection_) origins_.push_back({c, event_.tracks[static_cast<size_t>(c.first)].instruments[static_cast<size_t>(c.second)].start});
            }
        } else {
            boxBase_ = io.KeyCtrl || io.KeyShift ? selection_ : std::set<Clip>{};
            if (boxBase_.empty()) selectOnly(ti, -1);
            track_ = ti;
            box_.begin(mouse);
        }
    }
    // ---- drag
    if (laneActive && drag_ != Drag::None && drag_ != Drag::Scrub) {
        AudioInstrument* in = primary();
        const std::vector<double> edges = snapEdges();
        if (drag_ == Drag::Move && !origins_.empty()) {
            // the clip that was grabbed snaps; the others keep their distance to it
            float grabbed = origins_.front().start;
            float earliest = FLT_MAX;
            for (const Origin& o : origins_) {
                if (o.clip == Clip{track_, instrument_}) grabbed = o.start;
                earliest = std::min(earliest, o.start);
            }
            double delta = view_.snap(grabbed + (mouseTime - grabTime_), &edges) - grabbed;
            delta = std::max(delta, -static_cast<double>(earliest));
            if (std::fabs(mouseTime - grabTime_) * view_.pxPerSecond > 2.0 || moved_) {
                moved_ = true;
                for (const Origin& o : origins_)
                    event_.tracks[static_cast<size_t>(o.clip.first)].instruments[static_cast<size_t>(o.clip.second)].start = static_cast<float>(o.start + delta);
            }
        } else if (in && drag_ == Drag::Resize) {
            in->length = std::max(0.02f, static_cast<float>(view_.snap(mouseTime, &edges)) - in->start);
            moved_ = true;
        } else if (in && drag_ == Drag::FadeIn) {
            in->fadeIn = std::clamp(static_cast<float>(mouseTime) - in->start, 0.0f, instrumentLength(*in));
            moved_ = true;
        } else if (in && drag_ == Drag::FadeOut) {
            in->fadeOut = std::clamp(in->start + instrumentLength(*in) - static_cast<float>(mouseTime), 0.0f, instrumentLength(*in));
            moved_ = true;
        }
    }
    if (ImGui::IsItemDeactivated() && drag_ != Drag::None && drag_ != Drag::Scrub) {
        if (drag_ == Drag::Move && moved_) {  // let go over another track: the clips go there
            int target = grabTrack_;
            for (size_t r = 0; r < rowsLast_.size(); ++r)
                if (mouse.y >= rowsLast_[r].first && mouse.y <= rowsLast_[r].second) target = static_cast<int>(r);
            moveSelectionToTracks(target - grabTrack_);
        }
        if (moved_) changed = true;
        drag_ = Drag::None;
        origins_.clear();
    }
    // double-click on empty space: a new clip
    if (laneHovered && hovered < 0 && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        AudioInstrument in;
        in.start = static_cast<float>(view_.snap(mouseTime));
        track.instruments.push_back(in);
        selectOnly(ti, static_cast<int>(track.instruments.size()) - 1);
        changed = true;
    }
    // a sound file dropped: a new clip with it
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
            AssetId id;
            std::memcpy(&id, p->Data, sizeof(id));
            if (const AssetInfo* info = context.assets().find(id); info && info->type == AssetType::Audio) {
                AudioInstrument in;
                in.start = static_cast<float>(view_.snap(mouseTime));
                in.sounds.push_back({id, 1.0f});
                track.instruments.push_back(in);
                selectOnly(ti, static_cast<int>(track.instruments.size()) - 1);
                changed = true;
            }
        }
        ImGui::EndDragDropTarget();
    }
    // right-click
    if (laneHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (hovered >= 0 && !selected(ti, hovered)) selectOnly(ti, hovered);
        if (hovered >= 0) track_ = ti, instrument_ = hovered;
        else track_ = ti;
        menuTime_ = mouseTime;
        ImGui::OpenPopup("laneMenu");
    }
    if (ImGui::BeginPopup("laneMenu")) {
        if (!selection_.empty()) {
            if (ImGui::MenuItem(tr("Copy"), "Ctrl+C")) copySelection();
            if (ImGui::MenuItem(tr("Duplicate"), "Ctrl+D")) duplicateSelection(), changed = true;
            if (AudioInstrument* in = primary(); in && ImGui::MenuItem(tr("Length of the sound"), nullptr, false, in->length > 0.0f)) {
                for (const Clip& c : selection_) event_.tracks[static_cast<size_t>(c.first)].instruments[static_cast<size_t>(c.second)].length = 0.0f;
                changed = true;
            }
            if (ImGui::MenuItem(tr("Delete"), "Del")) deleteSelection(), changed = true;
            ImGui::Separator();
        }
        if (ImGui::MenuItem(tr("Paste here"), "Ctrl+V", false, !g_clipboard.empty())) paste(view_.snap(menuTime_), ti), changed = true;
        if (ImGui::MenuItem(tr("New clip here"))) {
            AudioInstrument in;
            in.start = static_cast<float>(view_.snap(menuTime_));
            track.instruments.push_back(in);
            selectOnly(ti, static_cast<int>(track.instruments.size()) - 1);
            changed = true;
        }
        ImGui::EndPopup();
    }

    float bottom = origin.y + rowH;
    if (automationOpen_.count(ti)) {
        const float laneH = fs * 9.5f;
        drawAutomationLane(context, ti, ImVec2(origin.x, bottom), headerW, laneW, changed);
        bottom += laneH;
    }
    ImGui::SetCursorScreenPos(ImVec2(origin.x, bottom));
    ImGui::Dummy(ImVec2(headerW + laneW, 0.0f));
    ImGui::PopID();
    if (removeTrack) {
        event_.tracks.erase(event_.tracks.begin() + ti);
        selection_.clear();
        automationOpen_.clear();
        solo_.clear();
        track_ = event_.tracks.empty() ? -1 : std::min(ti, static_cast<int>(event_.tracks.size()) - 1);
        instrument_ = -1;
        changed = true;
    }
}

// A track's automation, under the track: which curve (the header's side), and the curve itself. A curve is a
// property of the track (volume or pitch) against a parameter, so across the lane runs the parameter, not time.
void AudioDesigner::drawAutomationLane(EditorContext& context, int ti, ImVec2 origin, float headerW, float laneW, bool& changed) {
    AudioTrack& track = event_.tracks[static_cast<size_t>(ti)];
    const float fs = ImGui::GetFontSize();
    const float laneH = fs * 9.5f;
    const auto params = audioui::parametersOf(context, event_);
    int& shown = curve_[ti];
    shown = std::clamp(shown, 0, std::max(0, static_cast<int>(track.automation.size()) - 1));
    ImGui::PushID("automation");
    ImGui::SetCursorScreenPos(ImVec2(origin.x + 8, origin.y + 2));
    ImGui::BeginGroup();
    ImGui::PushItemWidth(headerW - 16);
    if (params.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + headerW - 16);
        ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("Add a parameter first (+ Parameter above the timeline)."));
        ImGui::PopTextWrapPos();
    } else {
        const std::string current = track.automation.empty()
                                        ? std::string(tr("(no curve)"))
                                        : std::string(track.automation[static_cast<size_t>(shown)].target == AutomationTarget::Pitch ? tr("Pitch") : tr("Volume")) + " / " +
                                              track.automation[static_cast<size_t>(shown)].parameter;
        if (ImGui::BeginCombo("##curve", current.c_str())) {
            for (size_t i = 0; i < track.automation.size(); ++i) {
                const AutomationCurve& c = track.automation[i];
                const std::string label = std::string(c.target == AutomationTarget::Pitch ? tr("Pitch") : tr("Volume")) + " / " + c.parameter + "##" + std::to_string(i);
                if (ImGui::Selectable(label.c_str(), static_cast<int>(i) == shown)) shown = static_cast<int>(i);
            }
            ImGui::EndCombo();
        }
        if (ui::button(tr("New curve"), ui::Icon::Plus)) {
            AutomationCurve c;
            c.parameter = params.front().name;
            c.points = {{params.front().min, 0.0f}, {params.front().max, 0.0f}};
            track.automation.push_back(c);
            shown = static_cast<int>(track.automation.size()) - 1;
            changed = true;
        }
        if (shown < static_cast<int>(track.automation.size())) {
            AutomationCurve& c = track.automation[static_cast<size_t>(shown)];
            int target = c.target == AutomationTarget::Pitch ? 1 : 0;
            const char* targets[] = {TR_NOOP("Volume"), TR_NOOP("Pitch")};
            if (audioui::combo("##target", target, targets, 2)) c.target = target ? AutomationTarget::Pitch : AutomationTarget::Volume, changed = true;
            if (ImGui::BeginCombo("##parameter", c.parameter.c_str())) {
                for (const AudioParameterDesc& p : params)
                    if (ImGui::Selectable(p.name.c_str(), p.name == c.parameter)) c.parameter = p.name, changed = true;
                ImGui::EndCombo();
            }
            if (ui::button(tr("Delete curve"), ui::Icon::Close)) {
                track.automation.erase(track.automation.begin() + shown);
                shown = 0;
                changed = true;
            }
        }
    }
    ImGui::PopItemWidth();
    ImGui::EndGroup();
    if (shown < static_cast<int>(track.automation.size()) && !params.empty()) {
        AutomationCurve& c = track.automation[static_cast<size_t>(shown)];
        const AudioParameterDesc* p = audioui::findParameter(params, c.parameter);
        const bool pitch = c.target == AutomationTarget::Pitch;
        ui::CurveRange range;
        range.xMin = p ? p->min : 0.0f;
        range.xMax = p ? p->max : 1.0f;
        range.yMin = pitch ? -24.0f : -40.0f;
        range.yMax = pitch ? 24.0f : 12.0f;
        float marker = NAN;
        if (preview_ && AudioEngine::instance().playing(preview_)) marker = AudioEngine::instance().parameter(preview_, c.parameter);
        else if (auto it = previewParams_.find(c.parameter); it != previewParams_.end()) marker = it->second;
        ImGui::SetCursorScreenPos(ImVec2(origin.x + headerW, origin.y + 2));
        if (ui::curveEditor("curve", c.points, range, marker, ImVec2(laneW, laneH - fs - 8))) changed = true;
        ImGui::SetCursorScreenPos(ImVec2(origin.x + headerW, origin.y + laneH - fs - 4));
        ImGui::TextDisabled("%s", trf("across: {} {:g} .. {:g}   up: {}", c.parameter, range.xMin, range.xMax, pitch ? tr("pitch -24 .. +24 semitones") : tr("volume -40 .. +12 dB")).c_str());
    }
    ImGui::PopID();
}

void AudioDesigner::drawDetails(EditorContext& context) {
    if (!ImGui::BeginTabBar("details")) return;
    const bool hasTrack = track_ >= 0 && track_ < static_cast<int>(event_.tracks.size());
    AudioInstrument* in = primary();
    if (in && ImGui::BeginTabItem(selection_.size() > 1 ? trf("Clip ({} selected)", selection_.size()).c_str() : tr("Clip"))) {
        bool changed = false;
        ImGui::SeparatorText(tr("Sounds"));
        changed |= audioui::soundsList(context, *in, [](void* self, AssetId id) {
            auto* d = static_cast<AudioDesigner*>(self);
            d->stopPreview();
            PlayParams p;
            p.owner = d;
            d->preview_ = AudioEngine::instance().playSound(id, p);
        }, this);
        ImGui::SeparatorText(tr("Clip"));
        changed |= audioui::instrumentSettings(context, event_, *in);
        if (changed) save(context);
        ImGui::EndTabItem();
    }
    if (hasTrack && ImGui::BeginTabItem(tr("Track"))) {
        AudioTrack& track = event_.tracks[static_cast<size_t>(track_)];
        bool changed = false;
        changed |= audioui::inputText(tr("Name"), track.name);
        changed |= ui::sliderFloat(tr("Volume (dB)"), &track.volumeDb, -40.0f, 12.0f, "%.1f", -80.0f, 24.0f);
        changed |= ImGui::Checkbox(tr("Mute"), &track.mute);
        ui::hint(tr("Automation (the A button of the track): curves of its volume or pitch against a parameter. Game code sets the parameter, the sound follows."));
        if (changed) save(context);
        ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(tr("Event"))) {
        bool changed = audioui::eventMacros(context, event_);
        if (event_.loopRegion) {
            ImGui::SeparatorText(tr("Loop region"));
            float range[2] = {event_.loopStart, event_.loopEnd};
            if (ImGui::DragFloat2(tr("Start / end (s)"), range, 0.01f, 0.0f, 3600.0f, "%.2f")) {
                event_.loopStart = std::max(0.0f, std::min(range[0], range[1] - 0.05f));
                event_.loopEnd = std::max(range[1], event_.loopStart + 0.05f);
                changed = true;
            }
        }
        ui::hint(tr("Game code: Audio.PlayOneShot(AudioEvents.Name, position), Audio.Start(AudioEvents.Name, entity), or the AudioEmitter component."));
        if (changed) save(context);
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
}

// ------------------------------------------------------------------------------------ the Inspector

bool AudioDesigner::drawInspector(EditorContext& context, const AssetInfo& info, const std::function<void()>& openWindow) {
    AudioEngine& engine = AudioEngine::instance();
    if (info.path != path_ || !loaded_) {
        if (doc_.dirty()) {  // another event is being edited: this one is shown as it is on disk
            ImGui::SeparatorText(tr("Audio event"));
            ui::helpBox(trf("The Audio Designer has unsaved changes of {}. Save or discard them there to edit this event.", pathToUtf8(path_.stem())).c_str(), 1);
            if (ui::button(tr("Open the Audio Designer")) && openWindow) openWindow();
            return true;
        }
        load(context, info.path);
    }
    if (!loaded_) {
        ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", error_.c_str());
        return true;
    }
    doc_.handleShortcuts();  // Ctrl+S, Ctrl+Z and Ctrl+Y here too: the same document as the Audio Designer's
    if (preview_ && !engine.playing(preview_)) preview_ = 0;
    bool changed = false;

    ImGui::SeparatorText(tr("Preview"));
    const bool playing = preview_ && engine.playing(preview_);
    if (ui::button(playing ? tr("Stop") : tr("Play"), playing ? ui::Icon::Stop : ui::Icon::Play)) {
        if (playing) engine.stop(preview_);
        else play(context, 0.0);
    }
    ImGui::SameLine();
    if (ui::button(tr("Open in Audio Designer")) && openWindow) openWindow();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The timeline: tracks, clips in time, parameters, automation, a loop region, the 3D preview."));
    if (doc_.dirty()) {
        ImGui::SameLine();
        if (ui::button(tr("Save"), ui::Icon::Check, tr("Writes the event (Ctrl+S)"))) doc_.save();
    }

    // ---- sounds: a simple event here, a timeline in the Audio Designer
    ImGui::SeparatorText(tr("Sounds"));
    if (event_.isSimple()) {
        AudioInstrument& in = event_.simpleInstrument();
        changed |= audioui::soundsList(context, in, [](void* self, AssetId id) {
            auto* d = static_cast<AudioDesigner*>(self);
            d->stopPreview();
            PlayParams p;
            p.owner = d;
            d->preview_ = AudioEngine::instance().playSound(id, p);
        }, this);
        changed |= ImGui::Checkbox(tr("Loop"), &in.loop);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Plays again and again until stopped (Audio.Stop, the entity goes away)."));
    } else {
        size_t clips = 0;
        for (const AudioTrack& t : event_.tracks) clips += t.instruments.size();
        ImGui::TextDisabled("%s", trf("Timeline: {} tracks, {} clips, {} parameters{}", event_.tracks.size(), clips, event_.parameters.size(),
                                      event_.loopRegion ? tr(", loop region") : "").c_str());
        ui::hint(tr("This event is a timeline: edit its sounds in the Audio Designer."));
    }
    for (const AudioParameterDesc& p : event_.parameters) ImGui::BulletText("%s  (%g .. %g)", p.name.c_str(), p.min, p.max);
    const std::string& problems = problemsOf(context, info);
    if (!problems.empty() && !doc_.dirty()) ui::helpBox(problems.c_str(), 1);

    changed |= audioui::eventMacros(context, event_);
    ui::hint(tr("Game code: Audio.PlayOneShot(event, position), Audio.Start(event, entity), or the AudioEmitter component."));
    if (changed) {
        save(context);
        problems_.erase(info.id);
    }
    return true;
}

}  // namespace me::editor
