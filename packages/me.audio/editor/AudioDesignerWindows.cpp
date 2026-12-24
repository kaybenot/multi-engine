// The Audio Designer's windows of clips, tracks and the event (AudioDesigner.h): the piano roll with its keyboard, the
// graphs of effects, the instruments, and the list of what a double-click on empty space can add.
#include <algorithm>
#include <cmath>
#include <functional>

#include "AudioDesigner.h"
#include "AudioUi.h"
#include "EffectsUi.h"
#include "ModulationUi.h"
#include "me/audio/ChainGraph.h"
#include "me/audio/Midi.h"
#include "me/audio/SoundGraph.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/Controls.h"
#include "me/editor/EditorContext.h"
#include "me/editor/EditorUi.h"
#include "me/editor/I18n.h"
#include "me/editor/Platform.h"
#include "me/runtime/Project.h"

namespace me::editor {
namespace fs = std::filesystem;
using namespace me::audio;

namespace {

constexpr const char* kDefaultInstrument = "me.synth";
constexpr const char* kGraphInstrument = "me.soundgraph";

std::string lowered(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool isSoundGraph(const AssetInfo& a) { return lowered(pathToUtf8(a.path.extension())) == ".soundgraph"; }

EffectElement instrumentOf(const std::string& plugin) {
    EffectElement e;
    if (const PluginFactory* f = findPlugin(plugin)) e = audioui::newElement({}, *f->info);
    else e.plugin = plugin;  // the package is off: kept, shown as missing
    e.id = "inst";
    if (plugin == kGraphInstrument)  // something that can be heard until a graph of the project is chosen
        for (const SoundGraphPreset& p : soundGraphPresets())
            if (std::string_view(p.name) == "Electric piano") e.state = {{"desc", nlohmann::json::parse(p.json)}, {"voices", 8}};
    return e;
}

}  // namespace

void AudioDesigner::silence() {
    stopPreview();
    for (auto& w : panels_) w->keys.stop(), w->recording = false;
    recordTo_ = 0.0f;
}

void AudioDesigner::playSoundAlone(void* self, AssetId sound) {
    auto* d = static_cast<AudioDesigner*>(self);
    d->stopPreview();
    PlayParams p;
    p.owner = d;
    d->preview_ = AudioEngine::instance().playSound(sound, p);
}

// ------------------------------------------------------------------------------------ opening

void AudioDesigner::openPanel(Panel kind, int track, int clip) {
    event_.assignIds();
    std::string trackId, clipId;
    if (track >= 0 && track < static_cast<int>(event_.tracks.size())) {
        const AudioTrack& t = event_.tracks[static_cast<size_t>(track)];
        trackId = t.id;
        if (clip >= 0 && clip < static_cast<int>(t.clips.size())) clipId = t.clips[static_cast<size_t>(clip)].id;
    }
    for (auto& w : panels_)
        if (w->kind == kind && w->clip == clipId && (!clipId.empty() || w->track == trackId)) {
            w->focus = true;
            return;
        }
    auto w = std::make_unique<PanelWindow>();
    w->kind = kind;
    w->track = trackId;
    w->clip = clipId;
    panels_.push_back(std::move(w));
}

// What a double-click on a clip opens.
void AudioDesigner::openClip(EditorContext& context, int track, int clip) {
    const AudioClip& c = event_.tracks[static_cast<size_t>(track)].clips[static_cast<size_t>(clip)];
    if (!c.pattern.empty()) openPanel(Panel::Notes, track, clip);
    else if (!c.event) openPanel(Panel::Clip, track, clip);
    else if (const AssetInfo* nested = context.assets().find(c.event)) openNested_ = nested->path;
}

void AudioDesigner::drawPanels(EditorContext& context) {
    const float fs = ImGui::GetFontSize();
    for (size_t i = 0; i < panels_.size(); ++i) {
        PanelWindow& w = *panels_[i];
        // what it shows, by its id: a clip may have moved to another track, or be gone
        int track = -1, clip = -1;
        for (int t = 0; t < static_cast<int>(event_.tracks.size()); ++t) {
            const AudioTrack& x = event_.tracks[static_cast<size_t>(t)];
            if (w.clip.empty() && x.id == w.track) track = t;
            for (int c = 0; !w.clip.empty() && c < static_cast<int>(x.clips.size()); ++c)
                if (x.clips[static_cast<size_t>(c)].id == w.clip) track = t, clip = c;
        }
        if ((!w.clip.empty() && clip < 0) || (!w.track.empty() && track < 0)) {
            w.open = false;
            continue;
        }
        const AudioTrack* t = track >= 0 ? &event_.tracks[static_cast<size_t>(track)] : nullptr;
        std::string name, id;
        ImVec2 size(fs * 62, fs * 40);
        if (clip >= 0) {
            const AudioClip& c = t->clips[static_cast<size_t>(clip)];
            name = c.name;
            const AudioPattern* p = c.pattern.empty() ? nullptr : event_.findPattern(c.pattern);
            if (name.empty() && p) name = p->name;
            if (name.empty() && !c.sounds.empty())
                if (const AssetInfo* s = context.assets().find(c.sounds.front().source)) name = pathToUtf8(s->path.stem());
            if (name.empty()) name = t->name;
        } else if (t) {
            name = t->name;
        }
        switch (w.kind) {
            case Panel::Notes: name = trf("Notes: {}", name), id = "AudioNotes", size = ImVec2(fs * 72, fs * 46); break;
            case Panel::Clip: name = trf("Sound: {}", name), id = "AudioClip", size = ImVec2(fs * 68, fs * 46); break;
            case Panel::Track: name = trf("Track effects: {}", name), id = "AudioTrack"; break;
            case Panel::Event: name = trf("Event effects: {}", pathToUtf8(path_.stem())), id = "AudioEventGraph"; break;
            case Panel::Instrument: name = trf("Instrument: {}", name), id = "AudioInstrument", size = ImVec2(fs * 52, fs * 36); break;
            case Panel::Modulation: name = tr("Modulation"), id = "AudioModulation"; break;
            case Panel::Transitions: name = tr("Transitions"), id = "AudioTransitions", size = ImVec2(fs * 60, fs * 24); break;
        }
        // in the middle of the editor, each a little further down than the one before
        const ImGuiViewport* v = ImGui::GetMainViewport();
        const float step = fs * 1.6f * static_cast<float>(i % 8);
        size.x = std::min(size.x, v->WorkSize.x * 0.9f), size.y = std::min(size.y, v->WorkSize.y * 0.85f);
        ImGui::SetNextWindowPos(ImVec2(v->WorkPos.x + (v->WorkSize.x - size.x) * 0.5f + step, v->WorkPos.y + (v->WorkSize.y - size.y) * 0.4f + step), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(size, ImGuiCond_FirstUseEver);
        if (w.focus) ImGui::SetNextWindowFocus(), w.focus = false;
        const std::string title = name + "###" + id + ":" + (clip >= 0 ? w.clip : w.track);
        if (ImGui::Begin(title.c_str(), &w.open, ImGuiWindowFlags_NoCollapse)) {
            doc_.handleShortcuts();
            switch (w.kind) {
                case Panel::Notes: drawNotesWindow(context, w, track, clip); break;
                case Panel::Clip: drawClipWindow(context, w, track, clip); break;
                case Panel::Track: drawTrackWindow(context, w, track); break;
                case Panel::Event: drawEventWindow(context, w); break;
                case Panel::Instrument: drawInstrumentWindow(context, w, track); break;
                case Panel::Modulation: drawModulationPanel(context); break;
                case Panel::Transitions: drawTransitionsPanel(context); break;
            }
            // Space plays the event, except over a canvas, where it adds a node
            const bool canvas = w.kind == Panel::Clip || w.kind == Panel::Track || w.kind == Panel::Event;
            if (!canvas && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Space, false)) togglePlay(context);
        } else {
            w.keys.stop();
        }
        ImGui::End();
        if (!w.open && w.recording) recordTo_ = 0.0f;
    }
    std::erase_if(panels_, [](const auto& w) { return !w->open; });
}

// ------------------------------------------------------------------------------------ what the panels share

audioui::ChainContext AudioDesigner::chainContext(EditorContext& context, int strip) {
    audioui::ChainContext ctx;
    ctx.allowSpatial = strip < 0;
    ctx.sounds = audioui::soundChoices(context);
    ctx.audioDir = context.project().audioDir();
    ctx.soundOf = [&context](const fs::path& file) -> uint64_t {
        context.refreshAssets();
        const AssetInfo* info = context.assets().findByPath(file);
        return info ? info->id : 0;
    };
    ctx.openSound = [this, &context](const std::string& id) {
        const AssetInfo* info = context.assets().find(AssetDatabase::idFromString(id));
        if (info && isSoundGraph(*info) && openSoundGraph) openSoundGraph(info->path);
    };
    AudioEngine& engine = AudioEngine::instance();
    if (const uint32_t rate = engine.stats().sampleRate) ctx.sampleRate = static_cast<float>(rate);
    // the effects' live numbers (gain reduction, spectrum, loudness) while the preview plays
    if (preview_ && engine.playing(preview_)) {
        const audio::InstanceId id = preview_;
        ctx.readout = [id, strip](const std::string& element, int index) { return AudioEngine::instance().readout(id, strip, element, index); };
    }
    for (const std::string& bus : audioui::busNames(context)) {
        ctx.sidechainValues.push_back(bus);
        ctx.sidechainLabels.push_back(bus);
    }
    return ctx;
}

audioui::ModulationContext AudioDesigner::modulationContext(EditorContext& context) const {
    AudioEngine& engine = AudioEngine::instance();
    audioui::ModulationContext ctx;
    ctx.parameters = audioui::parametersOf(context, event_);
    for (const std::string& b : audioui::busNames(context)) ctx.buses.push_back(b);
    const bool playing = preview_ && engine.playing(preview_);
    ctx.timeline = playing ? engine.timelinePosition(preview_) : NAN;
    const audio::InstanceId id = preview_;
    ctx.parameterValue = [this, playing, id](const std::string& name) {
        if (playing) return AudioEngine::instance().parameter(id, name);
        auto it = previewParams_.find(name);
        return it != previewParams_.end() ? it->second : NAN;
    };
    ctx.timelineLength = std::max(1.0f, event_.timelineLength(1.0f));
    ctx.maxDistance = event_.maxDistance;
    return ctx;
}

// The event's modulations: the list and the editor of the selected one (ModulationUi.h).
void AudioDesigner::drawModulationPanel(EditorContext& context) {
    if (audioui::modulationPanel(event_, modSelected_, modulationContext(context))) save(context);
}

std::string AudioDesigner::instrumentName(EditorContext& context, const EffectElement& e) const {
    if (e.plugin == kGraphInstrument && e.state.is_object())
        if (const AssetInfo* a = context.assets().find(AssetDatabase::idFromString(e.state.value("graph", std::string())))) return pathToUtf8(a->path.stem());
    const PluginFactory* f = findPlugin(e.plugin);
    return f ? std::string(tr(f->info->name)) : audioui::elementName(e);
}

bool AudioDesigner::instrumentChoices(EditorContext& context, EffectElement& instrument) {
    const std::string chosen = audioui::instrumentMenu();
    if (!chosen.empty() && chosen != instrument.plugin) {
        instrument = instrumentOf(chosen);
        return true;
    }
    bool first = true, changed = false;
    for (const AssetInfo* a : context.assets().list(AssetType::Audio)) {
        if (!isSoundGraph(*a)) continue;
        if (first) ImGui::SeparatorText(tr("Sound graphs of the project")), first = false;
        ImGui::PushID(a);
        if (ImGui::MenuItem(pathToUtf8(a->path.stem()).c_str())) {
            instrument = instrumentOf(kGraphInstrument);
            instrument.state = {{"graph", AssetDatabase::idToString(a->id)}, {"voices", 8}};
            changed = true;
        }
        ImGui::PopID();
    }
    return changed;
}

bool AudioDesigner::instrumentPicker(EditorContext& context, const char* id, EffectElement& instrument, float width) {
    bool changed = false;
    ImGui::SetNextItemWidth(width);
    if (ImGui::BeginCombo(id, instrument.plugin.empty() ? tr("(choose an instrument)") : instrumentName(context, instrument).c_str(), ImGuiComboFlags_HeightLargest)) {
        changed = instrumentChoices(context, instrument);
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The instrument that plays the notes of this track"));
    return changed;
}

bool AudioDesigner::drawSends(EditorContext& context, AudioTrack& track) {
    const float fs = ImGui::GetFontSize();
    bool changed = false;
    ImGui::TextUnformatted(tr("Sends"));
    ui::hint(tr("Copies of the track's sound to buses of the mixer (a shared reverb). They are not spatialized."));
    int remove = -1;
    const std::vector<std::string> buses = audioui::busNames(context);
    for (int s = 0; s < static_cast<int>(track.sends.size()); ++s) {
        SendDesc& send = track.sends[static_cast<size_t>(s)];
        ImGui::PushID(s);
        ImGui::SetNextItemWidth(fs * 7);
        if (ImGui::BeginCombo("##bus", send.bus.c_str())) {
            for (const std::string& b : buses)
                if (b != "Master" && ImGui::Selectable(b.c_str(), b == send.bus)) send.bus = b, changed = true;
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ui::ValueSpec level;
        level.min = -60.0f, level.max = 6.0f, level.defaultValue = 0.0f, level.scale = ui::ValueScale::Decibel, level.unit = "dB";
        if (ui::valueSlider("##level", &send.levelDb, level, std::max(fs * 4, ImGui::GetContentRegionAvail().x - fs * 1.8f))) changed = true;
        ImGui::SameLine();
        if (ui::iconButton("remove", ui::Icon::Close, tr("Remove the send"))) remove = s;
        ImGui::PopID();
    }
    if (remove >= 0) track.sends.erase(track.sends.begin() + remove), changed = true;
    if (ui::button(tr("+ Send"), ui::Icon::None, tr("Send this track to a bus (make one in the Audio Mixer, e.g. \"Reverb\")"))) ImGui::OpenPopup("addSend");
    if (ImGui::BeginPopup("addSend")) {
        bool any = false;
        for (const std::string& b : buses) {
            if (b == "Master") continue;
            any = true;
            if (ImGui::MenuItem(b.c_str())) track.sends.push_back({b, -12.0f}), changed = true;
        }
        if (!any) ImGui::TextDisabled("%s", tr("No bus to send to (make one, e.g. \"Reverb\")."));
        ImGui::EndPopup();
    }
    return changed;
}

// ------------------------------------------------------------------------------------ the graphs

// One sound: its shape with the part the clip plays, and the graph it alone goes through.
void AudioDesigner::drawClipWindow(EditorContext& context, PanelWindow& w, int track, int clip) {
    const float fs = ImGui::GetFontSize();
    AudioTrack& t = event_.tracks[static_cast<size_t>(track)];
    AudioClip& c = t.clips[static_cast<size_t>(clip)];
    bool changed = false;
    if (ui::button(tr("Play it alone"), ui::Icon::Play, tr("This clip with its effects, from its start"))) playClip(context, track, clip);
    ImGui::SameLine();
    const bool playing = preview_ && AudioEngine::instance().playing(preview_);
    if (ui::button(playing ? tr("Stop") : tr("Play the event"), playing ? ui::Icon::Stop : ui::Icon::Play)) togglePlay(context);
    ImGui::SameLine();
    changed |= audioui::chainPresets(context, c.chain);
    const AssetInfo* sound = c.sounds.empty() ? nullptr : context.assets().find(c.sounds.front().source);
    if (sound && isSoundGraph(*sound)) {
        ImGui::SameLine();
        if (ui::button(tr("Edit how it is made"), ui::Icon::Tool, tr("This sound is generated: opens its graph (every clip that plays it changes)")) && openSoundGraph) openSoundGraph(sound->path);
    }
    if (c.pattern.empty() && !c.event) {
        if (ImGui::BeginChild("sound", ImVec2(0, fs * 9.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) drawClipEditor(context, &c);
        ImGui::EndChild();
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
                const AssetId id = *static_cast<const AssetId*>(p->Data);
                if (const AssetInfo* a = context.assets().find(id); a && a->type == AssetType::Audio) c.sounds.push_back({id, 1.0f}), changed = true;
            }
            ImGui::EndDragDropTarget();
        }
    }
    audioui::GraphScope scope;
    scope.event = &event_;
    scope.chain = &c.chain;
    scope.track = track;
    scope.prefix = c.id + ".";
    scope.source = !c.pattern.empty() ? tr("The notes") : c.event ? tr("The event") : tr("The sound");
    scope.volumeDb = &c.volumeDb;
    scope.pitch = &c.pitchSemitones;
    scope.output = trf("To the track {}", t.name);
    scope.sourcePanel = [&] {
        bool edited = false;
        if (c.pattern.empty() && !c.event) edited |= audioui::soundsList(context, c, &AudioDesigner::playSoundAlone, this);
        return edited | audioui::instrumentSettings(context, event_, c);
    };
    scope.outputPanel = [&] {
        ui::hint(tr("From here it joins the rest of its track."));
        if (ui::button(tr("Effects of the track"), ui::Icon::Link)) openPanel(Panel::Track, track);
        return false;
    };
    scope.effects = chainContext(context, event_.stripOf(track, clip));
    scope.effects.allowSpatial = false;
    scope.modulation = modulationContext(context);
    changed |= w.graph.draw(scope, ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows));
    if (changed) save(context);
}

void AudioDesigner::drawTrackWindow(EditorContext& context, PanelWindow& w, int track) {
    AudioTrack& t = event_.tracks[static_cast<size_t>(track)];
    bool changed = false;
    const bool playing = preview_ && AudioEngine::instance().playing(preview_);
    if (ui::button(playing ? tr("Stop") : tr("Play the event"), playing ? ui::Icon::Stop : ui::Icon::Play)) togglePlay(context);
    ImGui::SameLine();
    const bool solo = solo_.count(track) != 0;
    if (ui::button(tr("Solo"), ui::Icon::None, tr("Solo: the preview plays only soloed tracks. For listening; not saved."), solo)) {
        if (solo) solo_.erase(track);
        else solo_.insert(track);
        if (playing) AudioEngine::instance().updateEvent(preview_, previewDesc());
    }
    ImGui::SameLine();
    changed |= audioui::chainPresets(context, t.chain);
    audioui::GraphScope scope;
    scope.event = &event_;
    scope.chain = &t.chain;
    scope.track = track;
    scope.prefix = t.id + ".";
    scope.source = tr("The track");
    scope.volumeDb = &t.volumeDb;
    scope.pitch = nullptr;
    scope.volumeTarget = t.id + ".volume";
    scope.output = tr("To the event");
    scope.effects = chainContext(context, track);
    scope.modulation = modulationContext(context);
    const audioui::ChainContext& effects = scope.effects;
    scope.sourcePanel = [&] {
        ui::hint(tr("Everything on this track. Double-click a clip in the arrangement for the effects of one sound."));
        if (!t.isInstrument()) return false;
        ImGui::SeparatorText(tr("Instrument"));
        bool edited = instrumentPicker(context, "##instrument", t.instrument, ImGui::GetContentRegionAvail().x);
        edited |= audioui::instrumentDevice(t.instrument, effects);
        return edited;
    };
    scope.outputPanel = [&] { return drawSends(context, t); };
    changed |= w.graph.draw(scope, ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows));
    if (changed) save(context);
}

void AudioDesigner::drawEventWindow(EditorContext& context, PanelWindow& w) {
    bool changed = false;
    const bool playing = preview_ && AudioEngine::instance().playing(preview_);
    if (ui::button(playing ? tr("Stop") : tr("Play the event"), playing ? ui::Icon::Stop : ui::Icon::Play)) togglePlay(context);
    ImGui::SameLine();
    changed |= audioui::chainPresets(context, event_.chain);
    audioui::GraphScope scope;
    scope.event = &event_;
    scope.chain = &event_.chain;
    scope.whole = true;
    scope.source = tr("All tracks");
    scope.volumeDb = &event_.volumeDb;
    scope.pitch = &event_.pitchSemitones;
    scope.volumeTarget = "event.volume";
    scope.pitchTarget = "event.pitch";
    scope.output = trf("Bus: {}", event_.bus.empty() ? std::string("Master") : event_.bus);
    scope.effects = chainContext(context, -1);
    scope.modulation = modulationContext(context);
    scope.sourcePanel = [&] {
        ui::hint(tr("The tracks of the event, added together. FX on a track is its own graph."));
        for (int t = 0; t < static_cast<int>(event_.tracks.size()); ++t) {
            ImGui::PushID(t);
            const AudioTrack& x = event_.tracks[static_cast<size_t>(t)];
            if (ui::button(x.name.empty() ? x.id.c_str() : x.name.c_str(), ui::Icon::Link, tr("Opens the track's graph"))) openPanel(Panel::Track, t);
            ImGui::PopID();
        }
        return false;
    };
    scope.outputPanel = [&] { return audioui::eventMacros(context, event_); };
    changed |= w.graph.draw(scope, ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows));
    if (changed) save(context);
}

// ------------------------------------------------------------------------------------ notes and the keyboard

void AudioDesigner::drawInstrumentWindow(EditorContext& context, PanelWindow& w, int track) {
    AudioTrack& t = event_.tracks[static_cast<size_t>(track)];
    const float fs = ImGui::GetFontSize();
    bool changed = instrumentPicker(context, "##instrument", t.instrument, fs * 16);
    ImGui::SameLine();
    changed |= audioui::instrumentPresets(context, t.instrument);
    if (ImGui::BeginChild("device", ImVec2(0, std::max(fs * 8, ImGui::GetContentRegionAvail().y - fs * 8.5f)), ImGuiChildFlags_Borders)) {
        if (t.isInstrument()) changed |= audioui::instrumentDevice(t.instrument, chainContext(context, track));
        else ui::emptyState(tr("No instrument"), tr("Choose one above: this track can then play notes."), ui::Icon::Audio);
    }
    ImGui::EndChild();
    if (changed) save(context);
    drawKeys(context, w, track, -1, ImGui::GetContentRegionAvail().y, {}, nullptr);
}

void AudioDesigner::drawKeys(EditorContext& context, PanelWindow& w, int track, int clip, float height, const std::vector<int>& sounding, const std::function<std::string(int)>& name) {
    if (w.keysRevision != revision_ || !w.keys.running()) {
        w.keys.use(event_, track, clip);
        w.keysRevision = revision_;
    }
    const float top = ImGui::GetCursorPosY();
    audioui::keyboardControls(w.keyboard);
    const ImVec2 size(ImGui::GetContentRegionAvail().x, std::max(ImGui::GetFontSize() * 3.0f, height - (ImGui::GetCursorPosY() - top)));
    const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    for (const audioui::KeyPress& k : audioui::keyboard("keyboard", w.keyboard, size, focused, sounding, name)) {
        w.keys.press(k.key, k.velocity);
        if (w.recording) record(context, w, track, clip, k);
    }
    w.keys.update();
}

// A key pressed or let go while recording: when it is let go it is a note of the pattern, where it was pressed.
void AudioDesigner::record(EditorContext& context, PanelWindow& w, int track, int clip, const audioui::KeyPress& press) {
    const AudioClip& c = event_.tracks[static_cast<size_t>(track)].clips[static_cast<size_t>(clip)];
    AudioPattern* pattern = nullptr;
    for (AudioPattern& p : event_.patterns)
        if (p.id == c.pattern) pattern = &p;
    if (!pattern || !preview_) return;
    const TempoMap map = event_.noteMap();
    const double t = std::max<double>(c.start, AudioEngine::instance().timelinePosition(preview_));
    if (press.velocity > 0) {
        w.held[press.key] = {ImGui::GetTime(), static_cast<float>(std::fmod(map.beatAt(t) - map.beatAt(c.start), std::max(0.25, static_cast<double>(pattern->length)))), press.velocity};
        return;
    }
    const auto it = w.held.find(press.key);
    if (it == w.held.end()) return;
    const PanelWindow::Held h = it->second;
    w.held.erase(it);
    const double perSecond = map.beatAt(c.start + 1.0) - map.beatAt(c.start);
    PatternNote n;
    n.key = press.key;
    n.velocity = h.velocity;
    n.start = h.beat;
    n.length = std::max(0.05f, static_cast<float>((ImGui::GetTime() - h.at) * perSecond));
    if (w.quantize && w.notes.grid > 0.0) {
        const double grid = w.notes.grid;
        n.start = static_cast<float>(std::round(n.start / grid) * grid);
        n.length = static_cast<float>(std::max(1.0, std::round(n.length / grid)) * grid);
    }
    if (n.start >= pattern->length - 1e-4f) n.start = 0.0f;  // played a little before the next round
    n.length = std::min(n.length, pattern->length - n.start);
    std::erase_if(pattern->notes, [&](const PatternNote& o) { return o.key == n.key && std::fabs(o.start - n.start) < 1e-3f; });
    pattern->notes.push_back(n);
    w.notes.selected.clear();
    save(context);
}

void AudioDesigner::drawNotesWindow(EditorContext& context, PanelWindow& w, int track, int clip) {
    AudioEngine& engine = AudioEngine::instance();
    const float fs = ImGui::GetFontSize();
    AudioTrack& t = event_.tracks[static_cast<size_t>(track)];
    AudioClip& c = t.clips[static_cast<size_t>(clip)];
    auto patternOf = [&]() -> AudioPattern* {
        for (AudioPattern& p : event_.patterns)
            if (p.id == c.pattern) return &p;
        return nullptr;
    };
    AudioPattern* pattern = patternOf();
    if (!pattern) {
        ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", trf("The clip's pattern {} is missing.", c.pattern).c_str());
        if (ui::button(tr("Give it a new pattern"))) {
            c.pattern = newPattern(static_cast<float>(event_.meterBeats));
            save(context);
        }
        return;
    }
    if (w.pattern != pattern->id) {  // another pattern: fit its view again
        w.pattern = pattern->id;
        w.notes.fitted = false;
        w.notes.selected.clear();
    }
    bool changed = false;

    // ---- play, record, the instrument
    const bool playing = preview_ && engine.playing(preview_);
    if (!playing) w.recording = false;
    if (ui::button(playing ? tr("Stop") : tr("Play"), playing ? ui::Icon::Stop : ui::Icon::Play, tr("From the clip's start (Space: from the playhead)"))) {
        if (playing) stopPreview();
        else play(context, c.start);
        w.recording = false;
        recordTo_ = 0.0f;
    }
    ImGui::SameLine();
    if (w.recording) ImGui::PushStyleColor(ImGuiCol_Button, ui::colorVec(ui::Role::Bad, 0.75f));
    const bool lit = w.recording;
    if (ui::button(w.recording ? tr("Recording") : tr("Record"), ui::Icon::None, tr("Plays the clip round and round with a metronome: what you play on the keyboard becomes notes. Click again to stop."))) {
        w.held.clear();
        w.recording = !w.recording;
        for (auto& other : panels_)
            if (other.get() != &w) other->recording = false;
        if (w.recording) {
            recordFrom_ = c.start;
            recordTo_ = c.start + instrumentLength(c);
            play(context, c.start);
            if (preview_) engine.setMetronome(preview_, true);
        } else {
            recordTo_ = 0.0f;
            stopPreview();
        }
    }
    if (lit) ImGui::PopStyleColor();
    ImGui::SameLine();
    {
        ::me::editor::UndoService::Ignore view;
        ImGui::Checkbox(tr("Quantize"), &w.quantize);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Recorded notes go to the nearest line of the grid"));
    }
    ImGui::SameLine(0, fs);
    changed |= instrumentPicker(context, "##instrument", t.instrument, fs * 12);
    ImGui::SameLine();
    if (ui::button(tr("Knobs"), ui::Icon::Gear, tr("The instrument's own settings, next to the notes"), w.device)) w.device = !w.device;
    ImGui::SameLine();
    if (ui::button(chainEffects(c.chain) == 0 ? tr("Effects") : trf("Effects ({})", chainEffects(c.chain)).c_str(), ui::Icon::Link, tr("The effects of this clip alone, as a graph"))) openPanel(Panel::Clip, track, clip);

    // ---- the pattern: its name, who else plays it, MIDI
    ImGui::SameLine(0, fs);
    ImGui::SetNextItemWidth(fs * 8);
    changed |= audioui::inputText("##patternName", pattern->name);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The name of the pattern these notes are kept in"));
    int uses = 0;
    for (const AudioTrack& x : event_.tracks)
        for (const AudioClip& y : x.clips) uses += y.pattern == pattern->id ? 1 : 0;
    if (uses > 1) {
        ImGui::SameLine();
        if (ui::button(trf("Make unique (x{})", uses).c_str(), ui::Icon::None, trf("played by {} clips: editing changes all of them", uses).c_str())) {
            makeUnique(track, clip);
            changed = true;
            pattern = patternOf();
        }
    }
    ImGui::SameLine();
    if (ui::button(tr("MIDI file"), ui::Icon::File, tr("Not needed to write notes: brings in a .mid file from Audio/, or exports these notes"))) ImGui::OpenPopup("midi");
    if (ImGui::BeginPopup("midi")) {
        std::vector<fs::path> midis;
        std::error_code ec;
        const fs::path audio = context.project().audioDir();
        for (fs::recursive_directory_iterator it(audio, fs::directory_options::skip_permission_denied, ec), end; it != end && !ec; it.increment(ec)) {
            const std::string ext = lowered(pathToUtf8(it->path().extension()));
            if (ext == ".mid" || ext == ".midi") midis.push_back(it->path());
        }
        const std::string id = pattern->id;
        for (const bool here : {true, false}) {
            if (!ImGui::BeginMenu(here ? tr("Import into this pattern") : tr("New tracks from a MIDI file"))) continue;
            if (midis.empty()) ImGui::TextDisabled("%s", tr("No .mid files in Audio/ (put one there)."));
            for (const fs::path& m : midis)
                if (ImGui::MenuItem(pathToUtf8(m.lexically_relative(audio)).c_str())) {
                    importMidi(context, m, here ? id : std::string());
                    w.notes.fitted = false;
                    ImGui::EndMenu();
                    ImGui::EndPopup();
                    return;  // (tracks and patterns have moved: drawn again in the next frame)
                }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem(tr("Export this pattern as MIDI"))) {
            const fs::path file = audioui::uniqueFile(audio, pattern->name.empty() ? std::string("Pattern") : pattern->name, ".mid");
            std::string error;
            if (writeMidi(file, *pattern, event_.tempo > 0.0f ? event_.tempo : 120.0f, event_.meterBeats, event_.meterNote, 0, &error))
                logInfo("{}", trf("Wrote {}", pathToUtf8(file.lexically_relative(context.project().root))));
            else logError("{}", error);
        }
        ImGui::EndPopup();
    }

    // ---- where the preview is in the pattern, and the notes that sound there
    audioui::NotesContext nctx;
    nctx.beatsPerBar = event_.meterBeats;
    std::vector<int> sounding;
    const TempoMap map = event_.noteMap();
    if (playing) {
        const double at = engine.timelinePosition(preview_);
        if (at >= c.start && at < c.start + instrumentLength(c)) {
            nctx.playhead = static_cast<float>(std::fmod(map.beatAt(at) - map.beatAt(c.start), static_cast<double>(pattern->length)));
            for (const PatternNote& n : pattern->notes)
                if (n.start <= nctx.playhead && nctx.playhead < n.start + n.length) sounding.push_back(n.key);
        }
    }
    nctx.audition = [&w](int key, int velocity) { w.keys.tap(key, velocity); };
    // a drum kit (the sampler): its keys and their sounds' names
    if (t.instrument.state.is_object() && t.instrument.state.value("drumKit", false)) {
        std::map<int, std::string> names;
        if (auto it = t.instrument.state.find("zones"); it != t.instrument.state.end() && it->is_array())
            for (const auto& z : *it) {
                const int key = z.value("keyLow", 0);
                if (const AssetInfo* info = context.assets().find(AssetDatabase::idFromString(z.value("sound", std::string())))) names[key] = pathToUtf8(info->path.stem());
                nctx.stepKeys.push_back(key);
            }
        std::sort(nctx.stepKeys.begin(), nctx.stepKeys.end(), std::greater<int>());
        nctx.stepKeys.erase(std::unique(nctx.stepKeys.begin(), nctx.stepKeys.end()), nctx.stepKeys.end());
        nctx.keyName = [names](int key) {
            auto it = names.find(key);
            return it != names.end() ? it->second : std::string();
        };
    }

    // ---- the piano roll, the instrument's knobs next to it, the keyboard under both
    const float keysH = fs * 8.5f;
    const float height = std::max(fs * 10, ImGui::GetContentRegionAvail().y - keysH - ImGui::GetStyle().ItemSpacing.y);
    const float deviceW = w.device ? std::clamp(ImGui::GetContentRegionAvail().x * 0.32f, fs * 16, fs * 32) : 0.0f;
    const float before = pattern->length;
    const float round = static_cast<float>(map.timeOfBeat(map.beatAt(c.start) + before) - c.start);
    if (ImGui::BeginChild("notes", ImVec2(w.device ? std::max(fs * 14, ImGui::GetContentRegionAvail().x - deviceW - ImGui::GetStyle().ItemSpacing.x) : 0.0f, height), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
        changed |= audioui::notesEditor(*pattern, w.notes, nctx);
    ImGui::EndChild();
    if (pattern->length != before && std::fabs(c.length - round) < 1e-3f)  // a clip of one round stays one round
        c.length = static_cast<float>(map.timeOfBeat(map.beatAt(c.start) + pattern->length) - c.start), changed = true;
    if (w.device) {
        ImGui::SameLine();
        if (ImGui::BeginChild("device", ImVec2(0, height), ImGuiChildFlags_Borders)) {
            changed |= audioui::instrumentPresets(context, t.instrument);
            changed |= audioui::instrumentDevice(t.instrument, chainContext(context, event_.stripOf(track, clip)));
        }
        ImGui::EndChild();
    }
    const std::function<std::string(int)> names = nctx.keyName;
    if (changed) save(context);
    drawKeys(context, w, track, clip, ImGui::GetContentRegionAvail().y, sounding, names);
}

// ------------------------------------------------------------------------------------ adding

// A bar of notes at `at` on a track, played by its instrument (`instrument` when it has none).
int AudioDesigner::addNotes(int track, double at, const EffectElement& instrument) {
    if (event_.tempo <= 0.0f) event_.tempo = 120.0f;  // notes count in beats
    AudioTrack& t = event_.tracks[static_cast<size_t>(track)];
    if (!t.isInstrument()) t.instrument = instrument;
    AudioClip c;
    c.start = static_cast<float>(at);
    c.pattern = newPattern(static_cast<float>(event_.meterBeats));
    const TempoMap map = event_.noteMap();
    c.length = static_cast<float>(map.timeOfBeat(map.beatAt(c.start) + event_.meterBeats) - c.start);
    t.clips.push_back(c);
    return static_cast<int>(t.clips.size()) - 1;
}

void AudioDesigner::addNotesTrack(EditorContext& context) {
    AudioTrack t;
    t.instrument = instrumentOf(findPlugin(kDefaultInstrument) ? kDefaultInstrument : kGraphInstrument);
    t.name = instrumentName(context, t.instrument) + " " + std::to_string(event_.tracks.size() + 1);
    event_.tracks.push_back(t);
    const int track = static_cast<int>(event_.tracks.size()) - 1;
    const int clip = addNotes(track, 0.0, t.instrument);
    selectOnly(track, clip);
    openPanel(Panel::Notes, track, clip);
}

// The list of what a double-click on empty space can add there.
bool AudioDesigner::drawAddMenu(EditorContext& context, bool opened) {
    const float fs = ImGui::GetFontSize();
    // the track it goes to: the one that was clicked, or a new one
    auto trackFor = [&](const std::string& name) {
        if (addTrack_ < 0 || addTrack_ >= static_cast<int>(event_.tracks.size())) {
            AudioTrack t;
            t.name = name;
            event_.tracks.push_back(t);
            addTrack_ = static_cast<int>(event_.tracks.size()) - 1;
        }
        return addTrack_;
    };
    auto addClip = [&](const AudioClip& c, const std::string& name) {
        const int track = trackFor(name);
        auto& clips = event_.tracks[static_cast<size_t>(track)].clips;
        clips.push_back(c);
        clips.back().start = static_cast<float>(menuTime_);
        selectOnly(track, static_cast<int>(clips.size()) - 1);
    };
    const bool hasInstrument = addTrack_ >= 0 && addTrack_ < static_cast<int>(event_.tracks.size()) && event_.tracks[static_cast<size_t>(addTrack_)].isInstrument();
    auto notes = [&](const EffectElement& instrument) {
        const int track = trackFor(instrumentName(context, instrument));
        const int clip = addNotes(track, menuTime_, instrument);
        selectOnly(track, clip);
        openPanel(Panel::Notes, track, clip);
    };
    bool changed = false;

    // ---- notes
    if (hasInstrument) {
        const EffectElement& own = event_.tracks[static_cast<size_t>(addTrack_)].instrument;
        if (ImGui::MenuItem(trf("Notes ({})", instrumentName(context, own)).c_str())) notes(EffectElement(own)), changed = true;
    } else {
        if (ImGui::MenuItem(tr("Notes (a synthesizer)"))) notes(instrumentOf(findPlugin(kDefaultInstrument) ? kDefaultInstrument : kGraphInstrument)), changed = true;
        if (ImGui::BeginMenu(tr("Notes with another instrument"))) {
            EffectElement e;
            if (instrumentChoices(context, e)) notes(e), changed = true;
            ImGui::EndMenu();
        }
    }
    // ---- a sound made by a graph: a file of the project, played as any sound
    if (ImGui::BeginMenu(tr("Generated sound"))) {
        auto make = [&](const char* name, const SoundGraphDesc& graph) {
            const fs::path file = audioui::uniqueFile(context.project().audioDir() / "Sources", name, ".soundgraph");
            std::string error;
            if (!writeSoundGraph(file, graph, &error)) {
                logError("{}", error);
                return;
            }
            context.refreshAssets();
            const AssetInfo* info = context.assets().findByPath(file);
            if (!info) return;
            AudioClip c;
            c.sounds.push_back({info->id, 1.0f});
            addClip(c, pathToUtf8(file.stem()));
            changed = true;
            if (openSoundGraph) openSoundGraph(file);
        };
        std::vector<std::string> categories;
        for (const SoundGraphPreset& p : soundGraphPresets())
            if (std::find(categories.begin(), categories.end(), p.category) == categories.end()) categories.emplace_back(p.category);
        for (const std::string& category : categories) {
            if (!ImGui::BeginMenu(tr(category.c_str()))) continue;
            for (const SoundGraphPreset& p : soundGraphPresets())
                if (category == p.category && ImGui::MenuItem(tr(p.name))) make(p.name, SoundGraphDesc::fromJson(nlohmann::json::parse(p.json)));
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Empty (a tone)"))) make("Sound", SoundGraphDesc::starter());
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(tr("Another event"))) {
        bool any = false;
        for (const AssetInfo* a : context.assets().list(AssetType::AudioEvent)) {
            if (a->id == asset_) continue;
            any = true;
            ImGui::PushID(a);
            if (ImGui::MenuItem(pathToUtf8(a->path.stem()).c_str())) {
                AudioClip c;
                c.event = a->id;
                addClip(c, pathToUtf8(a->path.stem()));
                changed = true;
            }
            ImGui::PopID();
        }
        if (!any) ImGui::TextDisabled("%s", tr("No other events in the project."));
        ImGui::EndMenu();
    }
    // ---- the sounds of the project
    ImGui::SeparatorText(tr("Sounds of the project"));
    ImGui::SetNextItemWidth(fs * 20);
    if (opened) ImGui::SetKeyboardFocusHere();
    {
        ::me::editor::UndoService::Ignore typing;
        audioui::inputText("##find", addFilter_);
    }
    const bool enter = ImGui::IsItemDeactivated() && ImGui::IsKeyPressed(ImGuiKey_Enter, false);
    AssetId chosen = 0;
    std::string chosenName;
    if (ImGui::BeginChild("sounds", ImVec2(fs * 20, fs * 14))) {
        const std::string filter = lowered(addFilter_);
        bool any = false;
        for (const AssetInfo* a : context.assets().list(AssetType::Audio)) {
            const std::string name = pathToUtf8(a->path.stem());
            if (!filter.empty() && lowered(a->relative).find(filter) == std::string::npos) continue;
            ImGui::PushID(a);
            if (ui::iconButton("hear", ui::Icon::Play, tr("Hear it"))) playSoundAlone(this, a->id);
            ImGui::SameLine();
            if (ImGui::Selectable(name.c_str()) || (enter && !any)) chosen = a->id, chosenName = name;
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("%s", a->relative.c_str());
            ImGui::PopID();
            any = true;
        }
        if (!any) ImGui::TextDisabled("%s", addFilter_.empty() ? tr("No sounds yet: put files into Audio/Sources, or generate one.") : tr("Nothing matches."));
    }
    ImGui::EndChild();
    if (chosen) {
        AudioClip c;
        c.sounds.push_back({chosen, 1.0f});
        addClip(c, chosenName);
        changed = true;
    }
    if (changed) ImGui::CloseCurrentPopup();
    return changed;
}

}  // namespace me::editor
