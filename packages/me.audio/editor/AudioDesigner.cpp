#include "AudioDesigner.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "AudioUi.h"
#include "me/core/Log.h"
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
constexpr float kTrackHeight = 54.0f;
constexpr float kEdge = 6.0f;  // pixels of an instrument's right edge that resize it

ImU32 trackColor(int track, float alpha = 1.0f) {
    static const ImU32 colors[] = {IM_COL32(90, 150, 230, 255), IM_COL32(110, 200, 120, 255), IM_COL32(230, 150, 70, 255),
                                   IM_COL32(200, 110, 200, 255), IM_COL32(90, 200, 200, 255), IM_COL32(220, 200, 90, 255)};
    const ImU32 c = colors[static_cast<size_t>(track) % (sizeof(colors) / sizeof(colors[0]))];
    return (c & 0x00FFFFFF) | (static_cast<ImU32>(alpha * 255.0f) << 24);
}

float snapTime(float t, bool snap) { return snap && !ImGui::GetIO().KeyShift ? std::round(t * 20.0f) / 20.0f : t; }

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
            if (track_ >= static_cast<int>(event_.tracks.size())) track_ = event_.tracks.empty() ? -1 : 0;
            if (track_ < 0 || instrument_ >= static_cast<int>(event_.tracks[static_cast<size_t>(track_)].instruments.size())) instrument_ = -1;
        },
        .save = [this](std::string* error) {
            if (!loaded_ || !writeAudioEvent(path_, event_, error)) return false;
            AudioEngine::instance().reloadProject();  // what games and play mode hear
            return true;
        },
    });
}

void AudioDesigner::drawWindow(EditorContext& context, bool& open, bool focus) {
    ImGui::SetNextWindowSize(ImVec2(1100, 640), ImGuiCond_FirstUseEver);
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
    track_ = event_.tracks.empty() ? -1 : 0;
    instrument_ = track_ >= 0 && !event_.tracks[0].instruments.empty() ? 0 : -1;
    curve_ = 0;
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
    const int track = track_, instrument = instrument_;
    event_ = std::move(disk);
    loaded_ = true;
    error_.clear();
    track_ = track < static_cast<int>(event_.tracks.size()) ? track : (event_.tracks.empty() ? -1 : 0);
    instrument_ = track_ >= 0 && instrument < static_cast<int>(event_.tracks[static_cast<size_t>(track_)].instruments.size()) ? instrument : -1;
    for (const AudioParameterDesc& p : event_.parameters) previewParams_.try_emplace(p.name, p.defaultValue);
    doc_.opened();
    (void)context;
}

void AudioDesigner::save(EditorContext& context) {
    if (loaded_) doc_.changed();
    (void)context;
}

void AudioDesigner::selectInstrument(int track, int instrument) {
    track_ = track;
    instrument_ = instrument;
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
    return std::max(5.0f, end + 2.0f);
}

void AudioDesigner::play(EditorContext& context) {
    stopPreview();
    PlayParams p;
    p.owner = this;
    p.positioned = preview3d_;
    const float a = previewAngle_ * 0.0174532925f;
    p.position = {std::sin(a) * previewDistance_, 0.0f, -std::cos(a) * previewDistance_};
    for (const auto& [name, value] : previewParams_) p.parameters.emplace_back(name, value);
    preview_ = AudioEngine::instance().play(asset_, std::make_shared<AudioEventDesc>(event_), p);
    if (!preview_ && !AudioEngine::instance().running()) logWarn("{}", tr("No sound: the audio device could not be opened (see the console)."));
    (void)context;
}

// ------------------------------------------------------------------------------------ window

void AudioDesigner::draw(EditorContext& context) {
    const float fs = ImGui::GetFontSize();
    if (ImGui::BeginChild("browser", ImVec2(fs * 14, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX)) drawBrowser(context);
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild("event", ImVec2(0, 0))) {
        if (!loaded_) {
            if (!error_.empty()) ImGui::TextColored(ImVec4(1, 0.5f, 0.4f, 1), "%s", error_.c_str());
            ui::emptyState(tr("Open an audio event"), tr("Pick one on the left, or create one with New event."), ui::Icon::Audio);
        } else {
            // keep the playhead of the preview
            if (preview_ && !AudioEngine::instance().playing(preview_)) preview_ = 0;
            drawTransport(context);
            drawParameters(context);
            const float timelineH = std::max(fs * 8, ImGui::GetContentRegionAvail().y * 0.5f);
            if (ImGui::BeginChild("timeline", ImVec2(0, timelineH), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY)) drawTimeline(context);
            ImGui::EndChild();
            if (ImGui::BeginChild("details", ImVec2(0, 0))) drawDetails(context);
            ImGui::EndChild();
        }
    }
    ImGui::EndChild();
}

void AudioDesigner::drawBrowser(EditorContext& context) {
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
    std::string lowerFilter = filter_;
    std::transform(lowerFilter.begin(), lowerFilter.end(), lowerFilter.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    ImGui::Separator();
    std::string folder;
    for (const AssetInfo* info : context.assets().all()) {
        if (info->type != AssetType::AudioEvent) continue;
        const fs::path rel = info->path.lexically_relative(eventsDir);
        const bool inEvents = !rel.empty() && *rel.begin() != "..";
        std::string name = pathToUtf8(inEvents ? fs::path(rel).replace_extension() : info->path.stem());
        std::string lower = name;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (!lowerFilter.empty() && lower.find(lowerFilter) == std::string::npos) continue;
        // folders as headers
        const std::string parent = pathToUtf8(fs::path(name).parent_path());
        if (parent != folder) {
            folder = parent;
            if (!folder.empty()) ImGui::TextDisabled("%s/", folder.c_str());
        }
        const std::string label = pathToUtf8(fs::path(name).filename());
        ImGui::PushID(info->relative.c_str());
        if (!folder.empty()) ImGui::Indent(ImGui::GetFontSize() * 0.8f);
        if (ImGui::Selectable(label.c_str(), info->path == path_)) open(context, info->path);
        if (ImGui::BeginDragDropSource()) {  // onto an AudioEmitter's field
            ImGui::SetDragDropPayload("ME_ASSET", &info->id, sizeof(AssetId));
            ImGui::TextUnformatted(label.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginPopupContextItem("eventMenu")) {
            if (ImGui::MenuItem(tr("Show in Project"))) context.selectFile(info->path);
            ImGui::EndPopup();
        }
        if (!folder.empty()) ImGui::Unindent(ImGui::GetFontSize() * 0.8f);
        ImGui::PopID();
    }
}

void AudioDesigner::drawTransport(EditorContext& context) {
    AudioEngine& engine = AudioEngine::instance();
    const bool playing = preview_ && engine.playing(preview_);
    ImGui::TextUnformatted(pathToUtf8(path_.stem()).c_str());
    ImGui::SameLine();
    if (ui::button(playing ? tr("Stop") : tr("Play"), playing ? ui::Icon::Stop : ui::Icon::Play)) {
        if (playing) engine.stop(preview_);
        else play(context);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Plays what is on screen (Space)."));
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyPressed(ImGuiKey_Space) && !ImGui::GetIO().WantTextInput) {
        if (playing) engine.stop(preview_);
        else play(context);
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!playing);
    if (ui::button(tr("Release loop"))) engine.release(preview_);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", tr("Lets it end: the playhead leaves the loop region (game code: AudioInstance.Release)."));
    ImGui::EndDisabled();
    ImGui::SameLine();
    const float t = playing ? engine.timelinePosition(preview_) : 0.0f;
    ImGui::TextDisabled("%6.2f s", t);
    ImGui::SameLine();
    ImGui::Checkbox(tr("3D"), &preview3d_);
    if (preview3d_) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
        if (ImGui::SliderFloat("##angle", &previewAngle_, -180.0f, 180.0f, tr("%.0f deg"))) {
            const float a = previewAngle_ * 0.0174532925f;
            engine.setPosition(preview_, {std::sin(a) * previewDistance_, 0.0f, -std::cos(a) * previewDistance_}, {0, 0, -1});
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Where the sound is around you: 0 = ahead, 90 = right, -90 = left, 180 = behind."));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
        if (ImGui::SliderFloat("##distance", &previewDistance_, 0.0f, std::max(10.0f, event_.maxDistance * 1.2f), tr("%.1f m"))) {
            const float a = previewAngle_ * 0.0174532925f;
            engine.setPosition(preview_, {std::sin(a) * previewDistance_, 0.0f, -std::cos(a) * previewDistance_}, {0, 0, -1});
        }
    }
    ImGui::SameLine();
    ImGui::Checkbox(tr("Snap"), &snap_);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Instruments move in steps of 0.05 s (hold Shift to move freely)."));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
    ImGui::SliderFloat("##zoom", &pxPerSecond_, 20.0f, 600.0f, tr("zoom %.0f"), ImGuiSliderFlags_Logarithmic);
    ImGui::SameLine();
    bool loop = event_.loopRegion;
    if (ImGui::Checkbox(tr("Loop region"), &loop)) {
        event_.loopRegion = loop;
        if (loop && event_.loopEnd <= event_.loopStart + 0.01f) {
            event_.loopStart = 0.0f;
            event_.loopEnd = std::max(1.0f, timelineEnd() - 2.0f);
        }
        save(context);
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The playhead jumps back from its end to its start until the event is released or stopped. Drag its ends on the ruler."));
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
        if (ImGui::SliderFloat(p.name.c_str(), &value, p.min, p.max, "%.2f")) engine.setParameter(preview_, p.name, value);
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
    audioui::inputText("##newparam", newParameter_);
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
        if (ImGui::SliderFloat((g.name + " (global)").c_str(), &v, g.min, g.max, "%.2f")) engine.setGlobalParameter(g.name, v, true);
    }
    if (changed) save(context);
}

void AudioDesigner::drawTimeline(EditorContext& context) {
    AudioEngine& engine = AudioEngine::instance();
    const float end = timelineEnd();
    const float width = end * pxPerSecond_;
    const bool playing = preview_ && engine.playing(preview_);
    const float playhead = playing ? engine.timelinePosition(preview_) : -1.0f;
    bool changed = false, released = false;
    const ImGuiTableFlags flags = ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersInnerH;
    if (!ImGui::BeginTable("timeline", 2, flags)) return;
    ImGui::TableSetupScrollFreeze(1, 1);
    ImGui::TableSetupColumn("tracks", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 11);
    ImGui::TableSetupColumn("lanes", ImGuiTableColumnFlags_WidthFixed, width);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 mouse = ImGui::GetIO().MousePos;

    // ---- ruler (frozen row)
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers, kRulerHeight);
    ImGui::TableSetColumnIndex(0);
    if (ui::button(tr("Add track"), ui::Icon::Plus)) {
        AudioTrack t;
        t.name = "Audio " + std::to_string(event_.tracks.size() + 1);
        event_.tracks.push_back(t);
        selectInstrument(static_cast<int>(event_.tracks.size()) - 1, -1);
        changed = true;
    }
    ImGui::TableSetColumnIndex(1);
    {
        const ImVec2 r0 = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("ruler", ImVec2(width, kRulerHeight));
        const ImVec2 r1(r0.x + width, r0.y + kRulerHeight);
        dl->AddRectFilled(r0, r1, ImGui::GetColorU32(ImGuiCol_TableHeaderBg));
        const float labelStep = pxPerSecond_ < 40 ? 5.0f : pxPerSecond_ < 100 ? 2.0f : 1.0f;
        const float minor = pxPerSecond_ >= 200 ? 0.25f : pxPerSecond_ >= 80 ? 0.5f : labelStep;
        for (float s = 0; s <= end + 0.001f; s += minor) {
            const float x = r0.x + s * pxPerSecond_;
            const bool major = std::fmod(s + 0.0001f, labelStep) < 0.001f;
            dl->AddLine(ImVec2(x, r1.y - (major ? 10 : 5)), ImVec2(x, r1.y), ImGui::GetColorU32(ImGuiCol_TextDisabled));
            if (major) dl->AddText(ImVec2(x + 3, r0.y + 2), ImGui::GetColorU32(ImGuiCol_TextDisabled), trf("{:g} s", s).c_str());
        }
        // loop region: drag its ends or its middle
        if (event_.loopRegion) {
            const float lx0 = r0.x + event_.loopStart * pxPerSecond_, lx1 = r0.x + event_.loopEnd * pxPerSecond_;
            dl->AddRectFilled(ImVec2(lx0, r1.y - 7), ImVec2(lx1, r1.y), IM_COL32(240, 160, 60, 200));
            dl->AddRectFilled(ImVec2(lx0 - 2, r0.y + 4), ImVec2(lx0 + 2, r1.y), IM_COL32(240, 160, 60, 255));
            dl->AddRectFilled(ImVec2(lx1 - 2, r0.y + 4), ImVec2(lx1 + 2, r1.y), IM_COL32(240, 160, 60, 255));
            if (ImGui::IsItemClicked()) {
                if (std::fabs(mouse.x - lx0) < kEdge) drag_ = Drag::LoopStart;
                else if (std::fabs(mouse.x - lx1) < kEdge) drag_ = Drag::LoopEnd;
                else if (mouse.x > lx0 && mouse.x < lx1) drag_ = Drag::LoopMove, dragOffset_ = (mouse.x - r0.x) / pxPerSecond_ - event_.loopStart;
            }
            if (ImGui::IsItemHovered() && (std::fabs(mouse.x - lx0) < kEdge || std::fabs(mouse.x - lx1) < kEdge)) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            if (ImGui::IsItemActive() && drag_ != Drag::None) {
                const float t = snapTime(std::max(0.0f, (mouse.x - r0.x) / pxPerSecond_), snap_);
                if (drag_ == Drag::LoopStart) event_.loopStart = std::min(t, event_.loopEnd - 0.05f);
                else if (drag_ == Drag::LoopEnd) event_.loopEnd = std::max(t, event_.loopStart + 0.05f);
                else if (drag_ == Drag::LoopMove) {
                    const float len = event_.loopEnd - event_.loopStart;
                    event_.loopStart = snapTime(std::max(0.0f, (mouse.x - r0.x) / pxPerSecond_ - dragOffset_), snap_);
                    event_.loopEnd = event_.loopStart + len;
                }
            }
            if (ImGui::IsItemDeactivated() && drag_ != Drag::None) released = true;
        }
        if (playhead >= 0) {
            const float x = r0.x + playhead * pxPerSecond_;
            dl->AddTriangleFilled(ImVec2(x - 5, r0.y), ImVec2(x + 5, r0.y), ImVec2(x, r0.y + 8), IM_COL32(255, 90, 80, 255));
        }
    }

    // ---- tracks
    int removeTrack = -1;
    for (size_t t = 0; t < event_.tracks.size(); ++t) {
        AudioTrack& track = event_.tracks[t];
        const int ti = static_cast<int>(t);
        ImGui::PushID(ti);
        ImGui::TableNextRow(0, kTrackHeight);
        ImGui::TableSetColumnIndex(0);
        {
            const bool selected = track_ == ti;
            const ImVec2 h0 = ImGui::GetCursorScreenPos();
            dl->AddRectFilled(h0, ImVec2(h0.x + 4, h0.y + kTrackHeight - 4), trackColor(ti));
            ImGui::SetCursorScreenPos(ImVec2(h0.x + 8, h0.y));
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
            if (audioui::inputText("##name", track.name)) changed = true;
            if (ImGui::IsItemActivated()) selectInstrument(ti, -1);
            ImGui::SetCursorScreenPos(ImVec2(h0.x + 8, ImGui::GetCursorScreenPos().y));
            if (ui::iconButton("mute", track.mute ? ui::Icon::EyeOff : ui::Icon::Eye, track.mute ? tr("Unmute") : tr("Mute"), track.mute)) track.mute = !track.mute, changed = true;
            ImGui::SameLine();
            if (ui::iconButton("select", ui::Icon::List, tr("Track settings and automation"), selected)) selectInstrument(ti, -1);
            ImGui::SameLine();
            if (ui::iconButton("delete", ui::Icon::Close, tr("Delete the track"))) removeTrack = ti;
        }
        ImGui::TableSetColumnIndex(1);
        const ImVec2 l0 = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("lane", ImVec2(width, kTrackHeight - 4));
        const ImVec2 l1(l0.x + width, l0.y + kTrackHeight - 4);
        const bool laneHovered = ImGui::IsItemHovered();
        if (event_.loopRegion)
            dl->AddRectFilled(ImVec2(l0.x + event_.loopStart * pxPerSecond_, l0.y), ImVec2(l0.x + event_.loopEnd * pxPerSecond_, l1.y), IM_COL32(240, 160, 60, 28));
        // the instruments
        int hovered = -1;
        bool onEdge = false;
        for (size_t i = 0; i < track.instruments.size(); ++i) {
            const AudioInstrument& in = track.instruments[i];
            const float x0 = l0.x + in.start * pxPerSecond_;
            const float x1 = std::max(x0 + 8.0f, l0.x + (in.start + instrumentLength(in)) * pxPerSecond_);
            const bool selected = track_ == ti && instrument_ == static_cast<int>(i);
            const bool inside = mouse.x >= x0 && mouse.x <= x1 && mouse.y >= l0.y && mouse.y <= l1.y;
            if (inside && laneHovered) {
                hovered = static_cast<int>(i);
                onEdge = mouse.x >= x1 - kEdge;
            }
            dl->AddRectFilled(ImVec2(x0, l0.y + 2), ImVec2(x1, l1.y - 2), trackColor(ti, track.mute ? 0.25f : 0.55f), ::me::editor::ui::rounding(::me::editor::ui::Shape::Frame));
            if (in.loop && in.length <= 0.0f)  // plays until the event stops
                dl->AddRectFilledMultiColor(ImVec2(x1 - 24, l0.y + 2), ImVec2(x1, l1.y - 2), trackColor(ti, 0.55f), 0, 0, trackColor(ti, 0.55f));
            dl->AddRect(ImVec2(x0, l0.y + 2), ImVec2(x1, l1.y - 2), selected ? IM_COL32(255, 255, 255, 255) : trackColor(ti), ::me::editor::ui::rounding(::me::editor::ui::Shape::Frame), selected ? 2.0f : 1.0f);
            // label: name or the first sound, the condition below
            std::string label = in.name;
            if (label.empty() && !in.sounds.empty())
                if (const AssetInfo* s = context.assets().find(in.sounds.front().source)) label = pathToUtf8(s->path.stem());
            if (in.sounds.size() > 1) label += " (" + std::to_string(in.sounds.size()) + ")";
            if (in.loop) label += "  ~";
            dl->PushClipRect(ImVec2(x0, l0.y), ImVec2(x1 - 2, l1.y), true);
            dl->AddText(ImVec2(x0 + 5, l0.y + 5), ImGui::GetColorU32(ImGuiCol_Text), label.empty() ? tr("(no sound)") : label.c_str());
            if (!in.conditionParameter.empty())
                dl->AddText(ImVec2(x0 + 5, l0.y + 5 + ImGui::GetFontSize()), IM_COL32(255, 220, 140, 255),
                            trf("{} {:.2f}..{:.2f}", in.conditionParameter, in.conditionMin, in.conditionMax).c_str());
            else if (in.probability < 1.0f)
                dl->AddText(ImVec2(x0 + 5, l0.y + 5 + ImGui::GetFontSize()), IM_COL32(255, 220, 140, 255), trf("{:.0f}%", in.probability * 100).c_str());
            dl->PopClipRect();
        }
        if (laneHovered && onEdge) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        const float mouseTime = std::max(0.0f, (mouse.x - l0.x) / pxPerSecond_);
        // select, start a drag
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
            if (hovered >= 0) {
                selectInstrument(ti, hovered);
                drag_ = onEdge ? Drag::Resize : Drag::Move;
                dragOffset_ = mouseTime - track.instruments[static_cast<size_t>(hovered)].start;
            } else {
                selectInstrument(ti, -1);
            }
        }
        if (ImGui::IsItemActive() && track_ == ti && instrument_ >= 0 && instrument_ < static_cast<int>(track.instruments.size())) {
            AudioInstrument& in = track.instruments[static_cast<size_t>(instrument_)];
            if (drag_ == Drag::Move) in.start = snapTime(std::max(0.0f, mouseTime - dragOffset_), snap_);
            else if (drag_ == Drag::Resize) in.length = std::max(0.05f, snapTime(mouseTime, snap_) - in.start);
        }
        if (ImGui::IsItemDeactivated() && (drag_ == Drag::Move || drag_ == Drag::Resize)) released = true;
        // double-click: a new instrument
        if (laneHovered && hovered < 0 && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            AudioInstrument in;
            in.start = snapTime(mouseTime, snap_);
            track.instruments.push_back(in);
            selectInstrument(ti, static_cast<int>(track.instruments.size()) - 1);
            changed = true;
        }
        // a sound file dropped: a new instrument with it
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
                AssetId id;
                std::memcpy(&id, p->Data, sizeof(id));
                if (const AssetInfo* info = context.assets().find(id); info && info->type == AssetType::Audio) {
                    AudioInstrument in;
                    in.start = snapTime(mouseTime, snap_);
                    in.sounds.push_back({id, 1.0f});
                    track.instruments.push_back(in);
                    selectInstrument(ti, static_cast<int>(track.instruments.size()) - 1);
                    changed = true;
                }
            }
            ImGui::EndDragDropTarget();
        }
        // right-click
        if (laneHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            if (hovered >= 0) selectInstrument(ti, hovered);
            dragOffset_ = mouseTime;
            ImGui::OpenPopup("laneMenu");
        }
        if (ImGui::BeginPopup("laneMenu")) {
            const bool onInstrument = track_ == ti && instrument_ >= 0 && instrument_ < static_cast<int>(track.instruments.size());
            if (onInstrument) {
                if (ImGui::MenuItem(tr("Duplicate"))) {
                    AudioInstrument copy = track.instruments[static_cast<size_t>(instrument_)];
                    copy.start += instrumentLength(copy);
                    track.instruments.push_back(copy);
                    instrument_ = static_cast<int>(track.instruments.size()) - 1;
                    changed = true;
                }
                if (ImGui::MenuItem(tr("Length of the sound"), nullptr, false, track.instruments[static_cast<size_t>(instrument_)].length > 0.0f)) {
                    track.instruments[static_cast<size_t>(instrument_)].length = 0.0f;
                    changed = true;
                }
                if (ImGui::MenuItem(tr("Delete"), "Del")) {
                    track.instruments.erase(track.instruments.begin() + instrument_);
                    instrument_ = -1;
                    changed = true;
                }
            } else if (ImGui::MenuItem(tr("New instrument here"))) {
                AudioInstrument in;
                in.start = snapTime(dragOffset_, snap_);
                track.instruments.push_back(in);
                selectInstrument(ti, static_cast<int>(track.instruments.size()) - 1);
                changed = true;
            }
            ImGui::EndPopup();
        }
        if (playhead >= 0) dl->AddLine(ImVec2(l0.x + playhead * pxPerSecond_, l0.y), ImVec2(l0.x + playhead * pxPerSecond_, l1.y), IM_COL32(255, 90, 80, 230), 1.5f);
        ImGui::PopID();
    }
    ImGui::EndTable();
    if (removeTrack >= 0) {
        event_.tracks.erase(event_.tracks.begin() + removeTrack);
        selectInstrument(event_.tracks.empty() ? -1 : 0, -1);
        changed = true;
    }
    // Delete key: the selected instrument
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyPressed(ImGuiKey_Delete) && !ImGui::GetIO().WantTextInput &&
        track_ >= 0 && track_ < static_cast<int>(event_.tracks.size()) && instrument_ >= 0 &&
        instrument_ < static_cast<int>(event_.tracks[static_cast<size_t>(track_)].instruments.size())) {
        auto& list = event_.tracks[static_cast<size_t>(track_)].instruments;
        list.erase(list.begin() + instrument_);
        instrument_ = -1;
        changed = true;
    }
    if (event_.tracks.empty()) ImGui::TextDisabled("%s", tr("No tracks: Add track adds one."));
    if (released) {
        drag_ = Drag::None;
        changed = true;
    }
    if (changed) save(context);
}

void AudioDesigner::drawTrackDetails(EditorContext& context, AudioTrack& track) {
    bool changed = false;
    changed |= audioui::inputText(tr("Name"), track.name);
    changed |= ui::sliderFloat(tr("Volume (dB)"), &track.volumeDb, -40.0f, 12.0f, "%.1f", -80.0f, 24.0f);
    changed |= ImGui::Checkbox(tr("Mute"), &track.mute);
    ImGui::SeparatorText(tr("Automation"));
    ui::hint(tr("Curves of the track's volume or pitch against a parameter: game code sets the parameter, the sound follows."));
    const auto params = audioui::parametersOf(context, event_);
    if (params.empty()) {
        ImGui::TextColored(ImVec4(1, 0.8f, 0.35f, 1), "%s", tr("Add a parameter first (+ Parameter above the timeline)."));
    } else {
        if (ImGui::BeginTabBar("curves")) {
            for (size_t i = 0; i < track.automation.size(); ++i) {
                const AutomationCurve& c = track.automation[i];
                const std::string label = std::string(c.target == AutomationTarget::Pitch ? tr("Pitch") : tr("Volume")) + ": " + c.parameter + "###c" + std::to_string(i);
                if (ImGui::BeginTabItem(label.c_str())) {
                    curve_ = static_cast<int>(i);
                    ImGui::EndTabItem();
                }
            }
            if (ImGui::TabItemButton("+", ImGuiTabItemFlags_Trailing)) {
                AutomationCurve c;
                c.parameter = params.front().name;
                c.points = {{params.front().min, 0.0f}, {params.front().max, 0.0f}};
                track.automation.push_back(c);
                curve_ = static_cast<int>(track.automation.size()) - 1;
                changed = true;
            }
            ImGui::EndTabBar();
        }
        if (curve_ >= 0 && curve_ < static_cast<int>(track.automation.size())) {
            AutomationCurve& c = track.automation[static_cast<size_t>(curve_)];
            int target = c.target == AutomationTarget::Pitch ? 1 : 0;
            const char* targets[] = {TR_NOOP("Volume"), TR_NOOP("Pitch")};
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
            if (audioui::combo(tr("Property"), target, targets, 2)) c.target = target ? AutomationTarget::Pitch : AutomationTarget::Volume, changed = true;
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
            if (ImGui::BeginCombo(tr("Parameter"), c.parameter.c_str())) {
                for (const AudioParameterDesc& p : params)
                    if (ImGui::Selectable(p.name.c_str(), p.name == c.parameter)) c.parameter = p.name, changed = true;
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            if (ui::button(tr("Delete curve"), ui::Icon::Close)) {
                track.automation.erase(track.automation.begin() + curve_);
                curve_ = 0;
                changed = true;
            } else {
                const AudioParameterDesc* p = audioui::findParameter(params, c.parameter);
                const float xMin = p ? p->min : 0.0f, xMax = p ? p->max : 1.0f;
                const bool pitch = c.target == AutomationTarget::Pitch;
                float marker = NAN;
                if (preview_ && AudioEngine::instance().playing(preview_)) marker = AudioEngine::instance().parameter(preview_, c.parameter);
                else if (auto it = previewParams_.find(c.parameter); it != previewParams_.end()) marker = it->second;
                changed |= audioui::curveEditor("curve", c, xMin, xMax, pitch ? -24.0f : -40.0f, pitch ? 24.0f : 12.0f, marker,
                                                ImVec2(0, ImGui::GetFontSize() * 9));
                ImGui::TextDisabled("%s", trf("{}: {:g} .. {:g}   {}: {}", c.parameter, xMin, xMax, pitch ? tr("Pitch") : tr("Volume"),
                                              pitch ? tr("-24 .. +24 semitones") : tr("-40 .. +12 dB")).c_str());
            }
        }
    }
    if (changed) save(context);
}

void AudioDesigner::drawDetails(EditorContext& context) {
    if (!ImGui::BeginTabBar("details")) return;
    const bool hasTrack = track_ >= 0 && track_ < static_cast<int>(event_.tracks.size());
    const bool hasInstrument = hasTrack && instrument_ >= 0 && instrument_ < static_cast<int>(event_.tracks[static_cast<size_t>(track_)].instruments.size());
    if (hasInstrument && ImGui::BeginTabItem(tr("Instrument"))) {
        AudioInstrument& in = event_.tracks[static_cast<size_t>(track_)].instruments[static_cast<size_t>(instrument_)];
        bool changed = false;
        ImGui::SeparatorText(tr("Sounds"));
        changed |= audioui::soundsList(context, in, [](void* self, AssetId id) {
            auto* d = static_cast<AudioDesigner*>(self);
            d->stopPreview();
            PlayParams p;
            p.owner = d;
            d->preview_ = AudioEngine::instance().playSound(id, p);
        }, this);
        ImGui::SeparatorText(tr("Instrument"));
        changed |= audioui::instrumentSettings(context, event_, in);
        if (changed) save(context);
        ImGui::EndTabItem();
    }
    if (hasTrack && ImGui::BeginTabItem(tr("Track"))) {
        drawTrackDetails(context, event_.tracks[static_cast<size_t>(track_)]);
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

}  // namespace me::editor
