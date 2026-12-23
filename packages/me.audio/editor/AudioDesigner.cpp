#include "AudioDesigner.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

#include "AudioUi.h"
#include "EffectsUi.h"
#include "ModulationUi.h"
#include "NotesUi.h"
#include "AudioBake.h"
#include "me/audio/Bake.h"
#include "me/audio/Midi.h"
#include "me/audio/Loudness.h"
#include "me/audio/OfflineRender.h"
#include "me/audio/SoundFile.h"
#include "me/core/Hash.h"
#include "me/core/Log.h"
#include "me/editor/Colors.h"
#include "me/editor/Controls.h"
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
constexpr float kEdge = 6.0f;    // pixels of a clip's edges that trim / resize it
constexpr float kHandle = 5.0f;  // radius of a fade handle
constexpr float kMeterFall = 24.0f;  // dB per second a track meter falls back

// What was copied (Ctrl+C): clips with their start relative to the earliest one and their track relative to
// the topmost one. Shared by every event, so clips can be carried from one event to another.
struct Copied {
    int track = 0;
    AudioClip instrument;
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
    instrument_ = track_ >= 0 && !event_.tracks[0].clips.empty() ? 0 : -1;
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
    event_.assignIds();  // new tracks and clips get theirs
    if (loaded_) doc_.changed();
    // what plays hears the edit at once: effect values in place, a new shape of a chain crossfades
    if (preview_ && AudioEngine::instance().playing(preview_)) AudioEngine::instance().updateEvent(preview_, previewDesc());
    (void)context;
}

// ------------------------------------------------------------------------------------ selection

void AudioDesigner::selectOnly(int track, int instrument) {
    selection_.clear();
    track_ = track;
    instrument_ = instrument;
    if (track >= 0 && instrument >= 0) selection_.insert({track, instrument});
}

AudioClip* AudioDesigner::primary() {
    if (track_ < 0 || track_ >= static_cast<int>(event_.tracks.size())) return nullptr;
    auto& list = event_.tracks[static_cast<size_t>(track_)].clips;
    if (instrument_ < 0 || instrument_ >= static_cast<int>(list.size())) return nullptr;
    return &list[static_cast<size_t>(instrument_)];
}

// After the event changed under the selection (undo, a reload): what no longer exists is dropped.
void AudioDesigner::fixSelection() {
    std::erase_if(selection_, [&](const Clip& c) {
        return c.first < 0 || c.first >= static_cast<int>(event_.tracks.size()) ||
               c.second >= static_cast<int>(event_.tracks[static_cast<size_t>(c.first)].clips.size());
    });
    if (track_ >= static_cast<int>(event_.tracks.size())) track_ = event_.tracks.empty() ? -1 : 0;
    if (track_ < 0 || instrument_ >= static_cast<int>(event_.tracks[static_cast<size_t>(track_)].clips.size())) instrument_ = -1;
    std::erase_if(automationOpen_, [&](int t) { return t >= static_cast<int>(event_.tracks.size()); });
    std::erase_if(solo_, [&](int t) { return t >= static_cast<int>(event_.tracks.size()); });
}

void AudioDesigner::deleteSelection() {
    // from the back of every track: the indexes before it stay what they are
    for (auto it = selection_.rbegin(); it != selection_.rend(); ++it) {
        auto& list = event_.tracks[static_cast<size_t>(it->first)].clips;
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
        first = std::min(first, event_.tracks[static_cast<size_t>(c.first)].clips[static_cast<size_t>(c.second)].start);
        top = std::min(top, c.first);
    }
    for (const Clip& c : selection_) {
        Copied copy{c.first - top, event_.tracks[static_cast<size_t>(c.first)].clips[static_cast<size_t>(c.second)]};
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
        AudioClip in = copy.instrument;
        in.start = static_cast<float>(std::max(0.0, at + in.start));
        auto& list = event_.tracks[static_cast<size_t>(t)].clips;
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
        const AudioClip& in = event_.tracks[static_cast<size_t>(c.first)].clips[static_cast<size_t>(c.second)];
        first = std::min(first, in.start);
        last = std::max(last, in.start + instrumentLength(in));
    }
    const std::set<Clip> source = selection_;
    selection_.clear();
    for (const Clip& c : source) {
        auto& list = event_.tracks[static_cast<size_t>(c.first)].clips;
        AudioClip copy = list[static_cast<size_t>(c.second)];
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
        AudioClip instrument;
        bool primary;
    };
    std::vector<Moving> moving;
    for (auto it = selection_.rbegin(); it != selection_.rend(); ++it) {
        auto& list = event_.tracks[static_cast<size_t>(it->first)].clips;
        moving.push_back({it->first + delta, std::move(list[static_cast<size_t>(it->second)]), it->first == track_ && it->second == instrument_});
        list.erase(list.begin() + it->second);
    }
    selection_.clear();
    for (Moving& m : moving) {
        auto& list = event_.tracks[static_cast<size_t>(m.track)].clips;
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
        for (size_t i = 0; i < event_.tracks[t].clips.size(); ++i) {
            if (selected(static_cast<int>(t), static_cast<int>(i))) continue;
            const AudioClip& in = event_.tracks[t].clips[i];
            edges.push_back(in.start);
            edges.push_back(in.start + instrumentLength(in));
        }
    return edges;
}

float AudioDesigner::instrumentLength(const AudioClip& in) const {
    if (in.length > 0.0f) return in.length;
    if (!in.pattern.empty()) {  // a note clip without a length: one round of its pattern
        const AudioPattern* p = event_.findPattern(in.pattern);
        const TempoMap map = event_.noteMap();
        return p ? static_cast<float>(map.timeOfBeat(map.beatAt(in.start) + p->length) - in.start) : 1.0f;
    }
    float longest = 0.0f;
    for (const AudioEventSound& s : in.sounds) longest = std::max(longest, AudioEngine::instance().soundLength(s.source));
    return longest > 0.0f ? longest * event_.clipStretch(in) : 1.0f;
}

float AudioDesigner::timelineEnd() const {
    float end = event_.loopRegion ? event_.loopEnd : 0.0f;
    for (const AudioSection& s : event_.sections) end = std::max(end, s.end);
    for (const AudioMarker& m : event_.markers) end = std::max(end, m.time);
    for (const AudioTrack& t : event_.tracks)
        for (const AudioClip& in : t.clips) end = std::max(end, in.start + instrumentLength(in));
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
    const TempoMap map = event_.tempoMap();
    if (countIn_ && !map.empty()) p.startDelay = static_cast<float>(map.timeOfBar(1.0));  // one bar of clicks first
    preview_ = AudioEngine::instance().play(asset_, previewDesc(), p);
    if (preview_) AudioEngine::instance().setTrackMetering(preview_, true);
    if (preview_ && (metronome_ || countIn_) && !map.empty()) AudioEngine::instance().setMetronome(preview_, true);
    if (!preview_ && !AudioEngine::instance().running()) logWarn("{}", tr("No sound: the audio engine could not start (see the console)."));
    (void)context;
}

std::shared_ptr<AudioEventDesc> AudioDesigner::previewDesc() const {
    auto desc = std::make_shared<AudioEventDesc>(event_);
    if (!solo_.empty())  // solo is for listening: the preview's copy mutes the other tracks
        for (size_t t = 0; t < desc->tracks.size(); ++t)
            if (!solo_.count(static_cast<int>(t))) desc->tracks[t].mute = true;
    // frozen tracks whose render is up to date play it
    for (size_t t = 0; t < desc->tracks.size(); ++t) {
        if (!desc->tracks[t].frozen) continue;
        uint32_t latency = 0;
        const fs::path file = frozenRender(static_cast<int>(t), &latency);
        SoundFileInfo info;
        if (file.empty() || !readSoundFileInfo(file, info) || !info.sampleRate) continue;
        const AssetId sound = static_cast<AssetId>(fnv1a64(file.generic_string()) | 1);
        freezeTrack(*desc, t, sound, static_cast<float>(info.frames) / static_cast<float>(info.sampleRate), renderLatency(latency, info.sampleRate));
        desc->files.emplace_back(sound, file);
    }
    return desc;
}

// ------------------------------------------------------------------------------------ freezing

namespace {
std::string freezePrefix(AssetId event, const AudioTrack& track) { return AssetDatabase::idToString(event) + "-" + track.id + "-"; }
}  // namespace

fs::path AudioDesigner::frozenRender(int track, uint32_t* latency) const {
    if (track < 0 || track >= static_cast<int>(event_.tracks.size()) || freezeDir_.empty()) return {};
    const AudioTrack& t = event_.tracks[static_cast<size_t>(track)];
    FrozenLook& look = frozenLooks_[t.id];
    const double now = ImGui::GetTime();
    if (look.at < 0.0 || now - look.at > 0.25) {  // (the hash is a few hundred microseconds: not every frame)
        look.at = now;
        look.file.clear();
        std::vector<std::pair<std::string, float>> params(previewParams_.begin(), previewParams_.end());
        char hash[24];
        std::snprintf(hash, sizeof(hash), "%016llx", static_cast<unsigned long long>(stemHash(event_, {track}, params)));
        const std::string prefix = freezePrefix(asset_, t) + hash + "-";
        std::error_code ec;
        for (auto it = fs::directory_iterator(freezeDir_, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            const std::string name = pathToUtf8(it->path().filename());
            if (name.rfind(prefix, 0) != 0 || it->path().extension() != ".wav") continue;
            look.file = it->path();
            look.latency = static_cast<uint32_t>(std::strtoul(name.c_str() + prefix.size(), nullptr, 10));
        }
    }
    if (latency) *latency = look.latency;
    return look.file;
}

void AudioDesigner::freeze(EditorContext& context, int track) {
    if (track < 0 || track >= static_cast<int>(event_.tracks.size())) return;
    AudioTrack& t = event_.tracks[static_cast<size_t>(track)];
    std::vector<std::pair<std::string, float>> params(previewParams_.begin(), previewParams_.end());
    MixerDesc empty;
    empty.limiter = false;
    RenderOptions o;
    o.mixer = &empty;
    o.maxSeconds = 1800.0f;
    o.parameters = params;
    RenderResult r;
    std::string error;
    if (!renderEvent(stemEvent(event_, {track}), o, r, &error)) {
        logError("{}", trf("Freeze: {}", error));
        return;
    }
    // the render drops the frame a clip adds when it plays (Bake.h), the hash and latency go into its name
    const uint64_t skip = std::min<uint64_t>(kPlaybackDelayFrames, r.frames);
    std::error_code ec;
    fs::create_directories(freezeDir_, ec);
    const std::string prefix = freezePrefix(asset_, t);
    for (auto it = fs::directory_iterator(freezeDir_, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        if (pathToUtf8(it->path().filename()).rfind(prefix, 0) == 0) fs::remove(it->path(), ec);  // earlier renders
    char name[96];
    std::snprintf(name, sizeof(name), "%016llx-%u.wav", static_cast<unsigned long long>(stemHash(event_, {track}, params)), r.latencyFrames);
    const fs::path file = freezeDir_ / (prefix + name);
    if (!writeWavFile(file, r.samples.data() + skip * 2, r.frames - skip, 2, r.sampleRate, 32, &error)) {
        logError("{}", trf("Freeze: {}", error));
        return;
    }
    frozenLooks_.erase(t.id);
    if (!t.frozen) {
        t.frozen = true;
        save(context);
    }
    logInfo("{}", trf("Froze {}: {:.1f} s rendered", t.name, static_cast<double>(r.frames) / r.sampleRate));
    if (preview_ && AudioEngine::instance().playing(preview_)) play(context, AudioEngine::instance().timelinePosition(preview_));
}

void AudioDesigner::unfreeze(int track) {
    if (track < 0 || track >= static_cast<int>(event_.tracks.size())) return;
    AudioTrack& t = event_.tracks[static_cast<size_t>(track)];
    t.frozen = false;
    std::error_code ec;
    const std::string prefix = freezePrefix(asset_, t);
    for (auto it = fs::directory_iterator(freezeDir_, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        if (pathToUtf8(it->path().filename()).rfind(prefix, 0) == 0) fs::remove(it->path(), ec);
    frozenLooks_.erase(t.id);
}

// ------------------------------------------------------------------------------------ export

namespace {

// The event as it plays up to `to` seconds: clips cut there (their tails still ring), no loops.
void cropAt(AudioEventDesc& d, float to) {
    d.loopRegion = false;
    for (AudioSection& s : d.sections) s.loop = false;
    d.transitions.clear();
    for (AudioTrack& t : d.tracks) {
        t.clips.erase(std::remove_if(t.clips.begin(), t.clips.end(), [&](const AudioClip& c) { return c.start >= to; }), t.clips.end());
        for (AudioClip& c : t.clips)
            if (c.length <= 0.0f || c.start + c.length > to) c.length = to - c.start;
    }
}

}  // namespace

void AudioDesigner::exportAudio(EditorContext& context) {
    exported_.clear();
    const ExportSettings& s = export_;
    AudioEventDesc d = event_;
    d.spatial = false;  // as heard in front of the listener
    d.cooldown = 0.0f;
    for (size_t t = 0; t < d.tracks.size(); ++t) d.tracks[t].frozen = false;
    float from = 0.0f, to = -1.0f;
    if (s.range == 1 && event_.loopRegion) from = event_.loopStart, to = event_.loopEnd;
    else if (s.range == 2 && s.section >= 0 && s.section < static_cast<int>(event_.sections.size()))
        from = event_.sections[static_cast<size_t>(s.section)].start, to = event_.sections[static_cast<size_t>(s.section)].end;
    else if (s.range == 3) from = std::max(0.0f, s.from), to = std::max(s.from + 0.01f, s.to);
    if (to > 0.0f) cropAt(d, to);
    RenderOptions base;
    base.startTime = from;
    base.maxSeconds = to > 0.0f ? (to - from) + s.tail : 1800.0f;
    base.tailSeconds = s.tail;
    for (const auto& [name, value] : previewParams_) base.parameters.emplace_back(name, value);
    // which renders: the mix, the selected track, or one per track
    std::vector<std::pair<std::string, std::vector<int>>> jobs;
    const std::string stem = pathToUtf8(path_.stem());
    if (s.tracks == 1 && track_ >= 0 && track_ < static_cast<int>(d.tracks.size())) {
        jobs.push_back({stem + " - " + d.tracks[static_cast<size_t>(track_)].name, {track_}});
    } else if (s.tracks == 2) {
        for (size_t t = 0; t < d.tracks.size(); ++t)
            if (!d.tracks[t].mute) jobs.push_back({stem + " - " + d.tracks[t].name, {static_cast<int>(t)}});
    } else {
        jobs.push_back({stem, {}});
    }
    const fs::path dir = s.toSources ? context.project().audioDir() / "Sources" : context.project().root / "Exports" / stem;
    std::error_code ec;
    fs::create_directories(dir, ec);
    exportedDir_ = dir;
    const char* extension = s.format == 3 ? ".ogg" : ".wav";
    for (const auto& [name, tracks] : jobs) {
        RenderOptions o = base;
        o.tracks = tracks;
        RenderResult r;
        std::string error;
        if (!renderEvent(d, o, r, &error)) {
            logError("{}", trf("Export {}: {}", name, error));
            continue;
        }
        const fs::path file = audioui::uniqueFile(dir, name, extension);
        const bool ok = s.format == 3 ? writeOggVorbis(file, r.samples.data(), r.frames, 2, r.sampleRate, s.quality, &error)
                                      : writeWavFile(file, r.samples.data(), r.frames, 2, r.sampleRate, s.format == 0 ? 16 : s.format == 1 ? 24 : 32, &error);
        if (!ok) {
            logError("{}", trf("Export {}: {}", name, error));
            continue;
        }
        exported_.push_back({pathToUtf8(file.filename()), static_cast<float>(static_cast<double>(r.frames) / r.sampleRate), r.loudness});
    }
    if (s.toSources) context.refreshAssets();
    logInfo("{}", trf("Exported {} files to {}", exported_.size(), pathToUtf8(dir)));
}

void AudioDesigner::drawExport(EditorContext& context) {
    const float fs = ImGui::GetFontSize();
    const std::string title = std::string(tr("Export audio")) + "###AudioExport";
    if (!ImGui::IsPopupOpen(title.c_str())) ImGui::OpenPopup(title.c_str());
    if (!ImGui::BeginPopupModal(title.c_str(), &exportOpen_, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::PushItemWidth(fs * 18);
    ExportSettings& s = export_;
    ImGui::TextDisabled("%s", pathToUtf8(path_.stem()).c_str());
    // what
    {
        std::vector<const char*> ranges = {tr("The whole event"), tr("The loop region"), tr("A section"), tr("From .. to")};
        if (ImGui::BeginCombo(tr("Range"), ranges[static_cast<size_t>(std::clamp(s.range, 0, 3))])) {
            for (int i = 0; i < 4; ++i) {
                const bool can = i != 1 ? (i != 2 || !event_.sections.empty()) : event_.loopRegion;
                if (ImGui::Selectable(ranges[static_cast<size_t>(i)], s.range == i, can ? 0 : ImGuiSelectableFlags_Disabled)) s.range = i;
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("A looping event plays its loop once, then the rest of its timeline. A range is cut at its end; tails still ring out."));
        if (s.range == 2 && !event_.sections.empty()) {
            s.section = std::clamp(s.section, 0, static_cast<int>(event_.sections.size()) - 1);
            if (ImGui::BeginCombo(tr("Section"), event_.sections[static_cast<size_t>(s.section)].name.c_str())) {
                for (int i = 0; i < static_cast<int>(event_.sections.size()); ++i)
                    if (ImGui::Selectable(event_.sections[static_cast<size_t>(i)].name.c_str(), s.section == i)) s.section = i;
                ImGui::EndCombo();
            }
        }
        if (s.range == 3) {
            ui::dragFloat(tr("From (s)"), &s.from, 0.05f, 0.0f, 3600.0f, "%.2f");
            ui::dragFloat(tr("To (s)"), &s.to, 0.05f, 0.0f, 3600.0f, "%.2f");
        }
        const char* tracks[3] = {tr("The mix"), tr("The selected track"), tr("Every track apart (stems)")};
        audioui::combo(tr("Tracks"), s.tracks, tracks, 3);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Stems: one file per track, each through the event's own effects (so they add up to the mix unless those effects compress)."));
        if (s.tracks == 1 && (track_ < 0 || track_ >= static_cast<int>(event_.tracks.size())))
            ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("No track selected: the mix is exported."));
    }
    // how
    {
        const char* formats[4] = {"WAV 16-bit", "WAV 24-bit", "WAV 32-bit float", "Ogg Vorbis"};
        audioui::combo(tr("Format"), s.format, formats, 4);
        if (s.format == 3) {
            ui::dragFloat(tr("Quality"), &s.quality, 0.01f, -0.1f, 1.0f, "%.2f");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Ogg Vorbis quality: 0.3 is about 110 kbit/s, 0.5 about 160, 0.8 about 250 (stereo, 48 kHz)."));
        }
        ui::dragFloat(tr("Tail (s)"), &s.tail, 0.05f, 0.0f, 30.0f, "%.2f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Silence after the end, so that reverbs and delays ring out into the file."));
        ImGui::Checkbox(tr("Into Audio/Sources (a sound of the project)"), &s.toSources);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Off: into the project's Exports folder, which is not part of the game."));
    }
    ImGui::PopItemWidth();
    if (ui::button(tr("Export"), ui::Icon::File, nullptr, false, fs * 28)) exportAudio(context);
    if (!exported_.empty()) {
        ImGui::SeparatorText(trf("{} files in {}", exported_.size(), pathToUtf8(exportedDir_)).c_str());
        if (ImGui::BeginTable("exported", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit)) {
            ImGui::TableSetupColumn(tr("File"), ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn(tr("Length"));
            ImGui::TableSetupColumn(tr("Peak"));
            ImGui::TableSetupColumn(tr("True peak"));
            ImGui::TableSetupColumn(tr("Loudness"));
            ImGui::TableHeadersRow();
            for (const Exported& e : exported_) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(e.name.c_str());
                ImGui::TableNextColumn();
                ImGui::Text("%.2f s", e.seconds);
                ImGui::TableNextColumn();
                ImGui::Text("%.1f dBFS", e.loudness.samplePeakDb);
                ImGui::TableNextColumn();
                if (e.loudness.truePeakDb > -1.0f) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%.1f dBTP", e.loudness.truePeakDb);
                else ImGui::Text("%.1f dBTP", e.loudness.truePeakDb);
                if (ImGui::IsItemHovered() && e.loudness.truePeakDb > -1.0f)
                    ImGui::SetTooltip("%s", tr("Above -1 dBTP: lossy encoding or another device may clip it."));
                ImGui::TableNextColumn();
                ImGui::Text("%.1f LUFS", e.loudness.integrated);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", trf("Integrated {:.1f} LUFS, loudest 3 s {:.1f} LUFS, range {:.1f} LU", e.loudness.integrated, e.loudness.shortTermMax, e.loudness.range).c_str());
            }
            ImGui::EndTable();
        }
        if (ui::button(tr("Show the folder"))) revealInFileManager(exportedDir_);
    }
    ImGui::EndPopup();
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
    if (!openNested_.empty()) {  // "Open" of a nested event in the inspector
        const fs::path file = std::move(openNested_);
        openNested_.clear();
        open(context, file);
    }
    const float fs = ImGui::GetFontSize();
    freezeDir_ = context.project().libraryDir() / "AudioFreeze";
    // an event with a tempo counts in bars and beats
    tempoMap_ = event_.tempoMap();
    if (!tempoMap_.empty()) {
        const TempoMap* map = &tempoMap_;
        view_.music.beatAt = [map](double s) { return map->beatAt(s); };
        view_.music.timeOfBeat = [map](double b) { return map->timeOfBeat(b); };
        view_.music.barAt = [map](double s) { return map->barAt(s); };
        view_.music.timeOfBar = [map](double b) { return map->timeOfBar(b); };
    } else {
        view_.music = {};
    }
    if (preview_ && !AudioEngine::instance().playing(preview_)) preview_ = 0;
    drawTransport(context);
    if (ImGui::BeginChild("browser", ImVec2(fs * 15, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX)) drawBrowser(context);
    ImGui::EndChild();
    ImGui::SameLine();
    // the inspector takes a quarter of what is left (at least 19 lines of text wide), the arrangement the rest: a
    // size computed each frame, so a larger window gives the arrangement the room (a resizable child would keep
    // the pixels it had in a smaller window)
    const float rest = ImGui::GetContentRegionAvail().x;
    const float middleW = std::max(fs * 20, rest - std::clamp(rest * 0.27f, fs * 19, fs * 30));
    if (ImGui::BeginChild("event", ImVec2(middleW, 0), ImGuiChildFlags_None)) {
        if (!loaded_) {
            if (!error_.empty()) ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", error_.c_str());
            ui::emptyState(tr("Open an audio event"), tr("Pick one on the left, or make one with New event (one-shot, loop, music)."), ui::Icon::Audio);
        } else {
            drawParameters(context);
            const float timelineH = std::max(fs * 9, ImGui::GetContentRegionAvail().y * 0.62f);
            if (ImGui::BeginChild("timeline", ImVec2(0, timelineH), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY,
                                  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
                drawTimeline(context);
            ImGui::EndChild();
            if (ImGui::BeginChild("bottom", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar)) {
                if (ImGui::BeginTabBar("bottomTabs")) {
                    if (ImGui::BeginTabItem(tr("Clip"))) {
                        drawClipEditor(context);
                        ImGui::EndTabItem();
                    }
                    if (ImGui::BeginTabItem(tr("Effects"))) {
                        drawEffectsPanel(context);
                        ImGui::EndTabItem();
                    }
                    if (ImGui::BeginTabItem(tr("Notes"))) {
                        drawNotesPanel(context);
                        ImGui::EndTabItem();
                    }
                    if (ImGui::BeginTabItem(event_.transitions.empty() ? tr("Transitions") : trf("Transitions ({})", event_.transitions.size()).c_str())) {
                        drawTransitionsPanel(context);
                        ImGui::EndTabItem();
                    }
                    const std::string modTab = event_.modulations.empty() ? std::string(tr("Modulation")) : trf("Modulation ({})", event_.modulations.size());
                    if (ImGui::BeginTabItem((modTab + "###modulation").c_str())) {
                        drawModulationPanel(context);
                        ImGui::EndTabItem();
                    }
                    ImGui::EndTabBar();
                }
            }
            ImGui::EndChild();
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild("inspector", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
        if (loaded_) drawInspectorPanel(context);
        else ui::emptyState(tr("Nothing selected"), nullptr, ui::Icon::Info);
    }
    ImGui::EndChild();
    if (shortcutsOpen_) drawShortcuts();
    if (exportOpen_ && loaded_) drawExport(context);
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
    const bool instruments = std::any_of(d.tracks.begin(), d.tracks.end(), [](const AudioTrack& t) { return t.isInstrument(); });
    if (sounds.empty() && !instruments) out += tr("No sound in it.");
    for (const AudioTrack& t : d.tracks)
        if (t.isInstrument() && !findPlugin(t.instrument.plugin)) {
            if (!out.empty()) out += "\n";
            out += trf("The instrument {} of track {} is missing (enable its package).", t.instrument.plugin, t.name);
        }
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

void AudioDesigner::newEvent(EditorContext& context, int kind) {
    const fs::path eventsDir = context.project().audioDir() / "Events";
    AudioEventDesc d;
    d.tracks.push_back(AudioTrack{});
    const char* stem = "New Audio Event";
    switch (kind) {
        case 1:  // a one-shot: a sound at a place, a little variation
            stem = "New One-shot";
            d.tracks[0].name = "Sound";
            d.bus = "SFX";
            d.volumeRandomDb = 1.5f;
            d.pitchRandomSemitones = 0.5f;
            break;
        case 2:  // a loop or an ambience: plays until stopped, far sounds fade
            stem = "New Loop";
            d.tracks[0].name = "Loop";
            d.tracks[0].clips.push_back(AudioClip{});
            d.tracks[0].clips.back().loop = true;
            d.bus = "Ambience";
            d.fadeIn = 0.5f;
            d.fadeOut = 1.0f;
            break;
        case 3:  // music: 2D, streamed, on the music bus, a loop region over the whole piece
            stem = "New Music";
            d.tracks[0].name = "Music";
            d.spatial = false;
            d.stream = true;
            d.bus = "Music";
            d.fadeOut = 2.0f;
            d.priority = 90;
            break;
        case 4:  // music with a tempo: bars and beats, one looping section
            stem = "New Song";
            d.tracks[0].name = "Drums";
            d.tracks.push_back(AudioTrack{});
            d.tracks[1].name = "Bass";
            d.spatial = false;
            d.bus = "Music";
            d.fadeOut = 2.0f;
            d.priority = 90;
            d.tempo = 120.0f;
            d.sections = {{"Loop", 0.0f, 8.0f, true}};
            break;
        case 5: {  // adaptive music: two sections, a labeled State that moves between them on the bar
            stem = "New Adaptive Music";
            d.tracks[0].name = "Base";
            d.tracks.push_back(AudioTrack{});
            d.tracks[1].name = "Intensity layer";
            d.tracks[1].layer.parameter = "Intensity";
            d.tracks[1].layer.min = 0.5f;
            d.spatial = false;
            d.bus = "Music";
            d.fadeOut = 2.0f;
            d.priority = 90;
            d.tempo = 120.0f;
            d.sections = {{"Explore", 0.0f, 8.0f, true}, {"Combat", 8.0f, 16.0f, true}};
            AudioParameterDesc state;
            state.name = "State";
            state.kind = ParameterKind::Labeled;
            state.labels = {"Explore", "Combat"};
            state.max = 1.0f;
            AudioParameterDesc intensity;
            intensity.name = "Intensity";
            d.parameters = {state, intensity};
            AudioTransition toCombat, toExplore;
            toCombat.from = "Explore", toCombat.to = "Combat", toCombat.parameter = "State", toCombat.label = "Combat";
            toExplore.from = "Combat", toExplore.to = "Explore", toExplore.parameter = "State", toExplore.label = "Explore", toExplore.fade = 2.0f;
            d.transitions = {toCombat, toExplore};
            break;
        }
        default: break;
    }
    d.assignIds();
    const fs::path file = audioui::uniqueFile(eventsDir, stem, ".audioevent");
    std::string error;
    if (writeAudioEvent(file, d, &error)) {
        context.refreshAssets();
        open(context, file);
    } else {
        logError("{}", error);
    }
}

void AudioDesigner::drawBrowser(EditorContext& context) {
    if (ui::button(tr("New event"), ui::Icon::Plus)) ImGui::OpenPopup("newEvent");
    if (ImGui::BeginPopup("newEvent")) {
        if (ImGui::MenuItem(tr("One-shot sound"))) newEvent(context, 1);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("A sound at a place: steps, hits, impacts. 3D, on the SFX bus, with a little random volume and pitch."));
        if (ImGui::MenuItem(tr("Loop / ambience"))) newEvent(context, 2);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Plays until stopped: an engine, wind, a machine. A looping clip, on the Ambience bus, with fades."));
        if (ImGui::MenuItem(tr("Music"))) newEvent(context, 3);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("2D, streamed, on the Music bus, high priority."));
        if (ImGui::MenuItem(tr("Music with a tempo"))) newEvent(context, 4);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Bars and beats: 120 bpm in 4/4, a looping section of four bars, tracks for drums and bass."));
        if (ImGui::MenuItem(tr("Adaptive music"))) newEvent(context, 5);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Sections Explore and Combat, a State parameter that moves between them on the bar, and a layer that comes in with Intensity."));
        ImGui::Separator();
        if (ImGui::MenuItem(tr("Empty event"))) newEvent(context, 0);
        ImGui::EndPopup();
    }
    if (ImGui::BeginTabBar("browserTabs")) {
        if (ImGui::BeginTabItem(tr("Events"))) {
            browserTab_ = 0;
            drawEventList(context);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr("Sounds"))) {
            browserTab_ = 1;
            drawSoundList(context);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
}

void AudioDesigner::drawSoundList(EditorContext& context) {
    AudioEngine& engine = AudioEngine::instance();
    const fs::path sourcesDir = context.project().audioDir() / "Sources";
    ImGui::SetNextItemWidth(-FLT_MIN);
    {
        ::me::editor::UndoService::Ignore search;
        audioui::inputText("##soundFilter", soundFilter_);
    }
    if (soundFilter_.empty() && !ImGui::IsItemActive()) {
        const ImVec2 r = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(ImVec2(r.x + ImGui::GetStyle().FramePadding.x, r.y + ImGui::GetStyle().FramePadding.y),
                                            ImGui::GetColorU32(ImGuiCol_TextDisabled), tr("Search"));
    }
    const std::string lowerFilter = lower(soundFilter_);
    ImGui::Separator();
    int shown = 0;
    for (const AssetInfo* info : context.assets().all()) {
        if (info->type != AssetType::Audio) continue;
        const fs::path rel = info->path.lexically_relative(sourcesDir);
        const bool inSources = !rel.empty() && *rel.begin() != "..";
        const std::string name = pathToUtf8(inSources ? fs::path(rel).replace_extension() : info->path.stem());
        if (!lowerFilter.empty() && lower(name).find(lowerFilter) == std::string::npos) continue;
        ++shown;
        ImGui::PushID(info->relative.c_str());
        if (ui::iconButton("audition", ui::Icon::Play, tr("Play it"))) {
            stopPreview();
            PlayParams p;
            p.owner = this;
            preview_ = engine.playSound(info->id, p);
        }
        ImGui::SameLine();
        ImGui::Selectable(name.c_str(), false);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", trf("{:.2f} s. Drag it onto a track: a new clip.", engine.soundLength(info->id)).c_str());
        if (ImGui::BeginDragDropSource()) {  // onto a track of the arrangement
            ImGui::SetDragDropPayload("ME_ASSET", &info->id, sizeof(AssetId));
            ImGui::TextUnformatted(name.c_str());
            ImGui::EndDragDropSource();
        }
        ImGui::PopID();
    }
    if (shown == 0) ui::hint(tr("No sounds: put .wav, .ogg, .flac or .mp3 files into Audio/Sources (drag them into the Project window)."));
}

void AudioDesigner::drawEventList(EditorContext& context) {
    AudioEngine& engine = AudioEngine::instance();
    const fs::path eventsDir = context.project().audioDir() / "Events";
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
        std::string parent = pathToUtf8(fs::path(name).parent_path());
        std::replace(parent.begin(), parent.end(), '\\', '/');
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
    if (!ui::beginToolbar("toolbar")) return;
    if (!loaded_) {
        ui::toolbarText(tr("No event open"));
        ui::endToolbar();
        return;
    }
    ui::toolbarText(pathToUtf8(path_.stem()).c_str(), false);
    ui::toolbarSeparator();
    if (ui::toolbarButton("play", playing ? ui::Icon::Stop : ui::Icon::Play, playing ? tr("Stop") : tr("Play"),
                          tr("Plays what is on screen from the playhead (Space). Click the ruler to move the playhead.")))
        togglePlay(context);
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyPressed(ImGuiKey_Space) && !ImGui::GetIO().WantTextInput) togglePlay(context);
    if (ui::toolbarButton("toStart", ui::Icon::Step, nullptr, tr("Playhead to the start (Home)"))) {
        cursor_ = 0.0;
        if (playing) engine.seek(preview_, 0.0f);
    }
    ImGui::BeginDisabled(!playing);
    if (ui::toolbarButton("release", ui::Icon::Refresh, tr("Release"), tr("Lets it end: the playhead leaves the loop region (game code: AudioInstance.Release).")))
        engine.release(preview_);
    ImGui::EndDisabled();
    const double t = playing ? engine.timelinePosition(preview_) : cursor_;
    const int minutes = static_cast<int>(t / 60.0);
    if (!tempoMap_.empty()) {  // bar.beat, then seconds
        int beats = 4, note = 4;
        tempoMap_.meterAt(t, beats, note);
        const double bar = tempoMap_.barAt(std::max(0.0, t)) + 1e-9;
        const int beat = static_cast<int>(std::floor((bar - std::floor(bar)) * beats));
        ui::toolbarText(trf("{}.{}", static_cast<int>(std::floor(bar)) + 1, beat + 1).c_str(), false);
    }
    ui::toolbarText(trf("{}:{:06.3f}", minutes, t - minutes * 60.0).c_str(), false);
    ui::toolbarSeparator();
    // tools
    if (ui::toolbarToggle("select", ui::Icon::Move, nullptr, tool_ == Tool::Select, tr("Select and move clips (V)"))) tool_ = Tool::Select;
    if (ui::toolbarToggle("knife", ui::Icon::Tool, nullptr, tool_ == Tool::Knife, tr("Knife: click a clip to cut it in two (K). S cuts at the playhead.")))
        tool_ = Tool::Knife;
    ui::toolbarSeparator();
    {
        ::me::editor::UndoService::Ignore view;
        if (ui::toolbarToggle("snap", ui::Icon::Snap, tr("Snap"), view_.snapping,
                              tr("Clips move in steps of the grid and stick to each other's edges and the playhead (hold Shift to move freely).")))
            view_.snapping = !view_.snapping;
        ui::toolbarNextItem();
        static const double kSteps[] = {0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1.0};
        // with a tempo: bars, beats and their divisions (with triplets)
        static const double kBeats[] = {0.0, 1.0, 0.5, 0.25, 1.0 / 3.0, 1.0 / 6.0};
        static const char* const kBeatNames[] = {TR_NOOP("Bar"), TR_NOOP("Beat"), TR_NOOP("1/2 beat"), TR_NOOP("1/4 beat"), TR_NOOP("Beat triplet"), TR_NOOP("1/2 triplet")};
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.5f);
        if (!tempoMap_.empty()) {
            int current = 1;
            for (int k = 0; k < 6; ++k)
                if (std::fabs(view_.snapBeats - kBeats[k]) < 1e-6) current = k;
            if (ImGui::BeginCombo("##grid", tr(kBeatNames[current]))) {
                for (int k = 0; k < 6; ++k)
                    if (ImGui::Selectable(tr(kBeatNames[k]), k == current)) view_.snapBeats = kBeats[k];
                ImGui::EndCombo();
            }
        } else if (ImGui::BeginCombo("##grid", trf("{:g} s", view_.snapStep).c_str())) {
            for (double s : kSteps)
                if (ImGui::Selectable(trf("{:g} s", s).c_str(), view_.snapStep == s)) view_.snapStep = s;
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The grid clips snap to"));
    }
    if (ui::toolbarButton("fit", ui::Icon::Expand, nullptr, tr("Shows the whole event (F). Ctrl + wheel zooms at the cursor, the middle button pans."))) fit_ = true;
    ui::toolbarSeparator();
    // tempo and meter, metronome and count-in
    {
        const std::string label = event_.tempo > 0.0f ? trf("{:g} bpm  {}/{}", event_.tempo, event_.meterBeats, event_.meterNote) : std::string(tr("No tempo"));
        if (ui::toolbarDropdown("tempo", ui::Icon::None, label.c_str(), tr("Tempo and meter: the ruler counts bars and clips snap to beats. Without a tempo the event counts in seconds.")))
            ImGui::OpenPopup("tempoMenu");
        if (ImGui::BeginPopup("tempoMenu")) {
            bool on = event_.tempo > 0.0f;
            if (ImGui::Checkbox(tr("Tempo"), &on)) {
                event_.tempo = on ? 120.0f : 0.0f;
                save(context);
            }
            if (on) {
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
                if (ImGui::DragFloat(tr("Beats per minute"), &event_.tempo, 0.2f, 20.0f, 400.0f, "%.1f")) save(context);
                int meter[2] = {event_.meterBeats, event_.meterNote};
                ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6);
                if (ImGui::InputInt2(tr("Meter"), meter)) {
                    event_.meterBeats = std::clamp(meter[0], 1, 32);
                    event_.meterNote = std::clamp(meter[1], 1, 32);
                    save(context);
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Beats in a bar / the note of a beat: 4/4, 3/4, 6/8. The tempo counts that note."));
                ::me::editor::UndoService::Ignore previewOnly;
                if (ImGui::Checkbox(tr("Metronome"), &metronome_) && playing) engine.setMetronome(preview_, metronome_);
                ImGui::SameLine();
                ImGui::Checkbox(tr("Count-in"), &countIn_);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Play starts after one bar of clicks."));
                ImGui::TextDisabled("%s", tr("Tempo and meter changes: right-click a marker in the lane under the ruler."));
            }
            ImGui::EndPopup();
        }
    }
    ui::toolbarSeparator();
    if (ui::toolbarToggle("3d", ui::Icon::World, tr("3D"), preview3d_, tr("Where the preview is heard from"))) ImGui::OpenPopup("pad");
    if (ImGui::BeginPopup("pad")) {
        ::me::editor::UndoService::Ignore previewOnly;
        if (ImGui::Checkbox(tr("Preview in 3D"), &preview3d_) && playing) play(context, t);  // another kind of voice: started again
        ImGui::BeginDisabled(!preview3d_ || !event_.spatial);
        drawPreviewPad();
        ImGui::EndDisabled();
        if (!event_.spatial) ImGui::TextColored(ui::colorVec(ui::Role::Warn), "%s", tr("The event is 2D (Event > 3D sound)."));
        ImGui::EndPopup();
    }
    if (event_.sections.empty() && ui::toolbarToggle("loop", ui::Icon::Refresh, tr("Loop region"), event_.loopRegion,
                          tr("The playhead jumps back from its end to its start until the event is released or stopped. Drag its ends on the ruler."))) {
        event_.loopRegion = !event_.loopRegion;
        if (event_.loopRegion && event_.loopEnd <= event_.loopStart + 0.01f) {
            event_.loopStart = 0.0f;
            event_.loopEnd = std::max(1.0f, timelineEnd());
        }
        save(context);
    }
    if (event_.loopRegion && ui::toolbarButton("playLoop", ui::Icon::Play, nullptr, tr("Play the loop region"))) play(context, event_.loopStart);
    ui::toolbarSeparator();
    if (ui::toolbarDropdown("render", ui::Icon::File, tr("Export"), tr("Writes the sound of the event, a part of it or its tracks to files")))
        ImGui::OpenPopup("renderMenu");
    if (ImGui::BeginPopup("renderMenu")) {
        if (ImGui::MenuItem(tr("Export audio..."))) exportOpen_ = true;
        if (ImGui::MenuItem(tr("Render the event to a new sound"))) renderToFile(context, false);
        if (ImGui::MenuItem(tr("Render the selected clip to a new sound"), nullptr, false, primary() != nullptr)) renderToFile(context, true);
        ImGui::EndPopup();
    }
    if (ui::toolbarButton("shortcuts", ui::Icon::Info, nullptr, tr("Keys and mouse of the Audio Designer"))) shortcutsOpen_ = true;
    if (doc_.dirty()) {
        ui::toolbarSeparator();
        if (ui::toolbarButton("save", ui::Icon::Check, tr("Save"), tr("Writes the event (Ctrl+S)"))) doc_.save();
    }
    ui::endToolbar();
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
            if (p.kind == ParameterKind::Labeled && !p.labels.empty()) {
                const int at = std::clamp(static_cast<int>(value + 0.5f), 0, static_cast<int>(p.labels.size()) - 1);
                if (ImGui::BeginCombo(p.name.c_str(), p.labels[static_cast<size_t>(at)].c_str())) {
                    for (size_t k = 0; k < p.labels.size(); ++k)
                        if (ImGui::Selectable(p.labels[k].c_str(), static_cast<int>(k) == at)) {
                            value = static_cast<float>(k);
                            engine.setParameter(preview_, p.name, value);
                        }
                    ImGui::EndCombo();
                }
            } else if (p.kind == ParameterKind::Discrete) {
                int v = static_cast<int>(std::lround(value));
                if (ImGui::SliderInt(p.name.c_str(), &v, static_cast<int>(std::ceil(p.min)), static_cast<int>(std::floor(p.max)))) {
                    value = static_cast<float>(v);
                    engine.setParameter(preview_, p.name, value);
                }
            } else if (ImGui::SliderFloat(p.name.c_str(), &value, p.min, p.max, "%.2f")) {
                engine.setParameter(preview_, p.name, value);
            }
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
                    for (AudioClip& in : t.clips)
                        if (in.conditionParameter == p.name) in.conditionParameter = name;
                }
                for (Modulation& m : event_.modulations)
                    if (m.parameter == p.name) m.parameter = name;
                previewParams_[name] = value;
                p.name = name;
                changed = true;
            }
            static const char* const kKinds[] = {TR_NOOP("Continuous"), TR_NOOP("Whole numbers"), TR_NOOP("Labels")};
            int kind = static_cast<int>(p.kind);
            if (ImGui::BeginCombo(tr("Kind"), tr(kKinds[kind]))) {
                for (int k = 0; k < 3; ++k)
                    if (ImGui::Selectable(tr(kKinds[k]), k == kind)) {
                        p.kind = static_cast<ParameterKind>(k);
                        if (p.kind == ParameterKind::Labeled && p.labels.empty()) p.labels = {"A", "B"};
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("Labels: a state with names (Explore, Combat, Boss); game code sets it by name. Whole numbers: steps, counts."));
            if (p.kind == ParameterKind::Labeled) {
                int removeLabel = -1;
                for (size_t k = 0; k < p.labels.size(); ++k) {
                    ImGui::PushID(static_cast<int>(k));
                    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
                    changed |= audioui::inputText("##label", p.labels[k]);
                    ImGui::SameLine();
                    ImGui::TextDisabled("= %d", static_cast<int>(k));
                    ImGui::SameLine();
                    if (p.labels.size() > 1 && ui::iconButton("removeLabel", ui::Icon::Close, tr("Remove the label"))) removeLabel = static_cast<int>(k);
                    ImGui::PopID();
                }
                if (removeLabel >= 0) p.labels.erase(p.labels.begin() + removeLabel), changed = true;
                if (ui::button(tr("+ Label"))) p.labels.push_back(trf("State {}", p.labels.size() + 1)), changed = true;
                p.min = 0.0f;
                p.max = static_cast<float>(p.labels.size() - 1);
            } else {
                changed |= ImGui::DragFloat(tr("Min"), &p.min, 0.05f);
                changed |= ImGui::DragFloat(tr("Max"), &p.max, 0.05f);
            }
            if (p.max < p.min) p.max = p.min;
            changed |= ImGui::SliderFloat(tr("Default"), &p.defaultValue, p.min, p.max, "%.2f");
            p.defaultValue = p.constrain(p.defaultValue);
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
    if (ui::button(tr("Add track"), ui::Icon::Plus)) ImGui::OpenPopup("addTrack");
    if (ImGui::BeginPopup("addTrack")) {
        if (ImGui::MenuItem(tr("Audio track"))) {
            AudioTrack t;
            t.name = "Audio " + std::to_string(event_.tracks.size() + 1);
            event_.tracks.push_back(t);
            selectOnly(static_cast<int>(event_.tracks.size()) - 1, -1);
            changed = true;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Clips of sounds."));
        if (ImGui::BeginMenu(tr("Instrument track"))) {
            const std::string chosen = audioui::instrumentMenu();
            if (!chosen.empty() && addInstrumentTrack(chosen)) changed = true;
            ImGui::EndMenu();
        }
        ImGui::EndPopup();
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

    // ---- markers and sections, in a lane under the ruler
    const float laneH = std::round(fs * 1.4f);
    drawArrangementLane(ImVec2(lanesMin.x, r1.y), ImVec2(lanesMax.x, r1.y + laneH), changed);

    // ---- the preview's track meters: the newest peaks, falling back
    {
        const double now = ImGui::GetTime();
        const float fall = std::pow(10.0f, -kMeterFall * static_cast<float>(std::clamp(now - meterTime_, 0.0, 0.5)) / 20.0f);
        meterTime_ = now;
        trackPeaks_.resize(event_.tracks.size(), {0.0f, 0.0f});
        for (auto& p : trackPeaks_) p = {p[0] * fall, p[1] * fall};
        if (playing) {
            const auto peaks = engine.takeTrackPeaks(preview_);
            for (size_t t = 0; t < peaks.size() && t < trackPeaks_.size(); ++t)
                for (int c = 0; c < 2; ++c) trackPeaks_[t][c] = std::max(trackPeaks_[t][c], peaks[t][c]);
        }
    }

    // ---- the tracks (they scroll up and down; time scrolls with the view)
    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + kRulerHeight + laneH));
    clipRects_.clear();
    rowsLast_.swap(rows_);
    rows_.clear();
    if (ImGui::BeginChild("tracks", ImVec2(avail.x, std::max(1.0f, avail.y - kRulerHeight - laneH - scrollbar)), ImGuiChildFlags_None,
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
    view_.drawPlayhead(dl, playhead, r0.y, r1.y + laneH, true);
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
                for (size_t i = 0; i < event_.tracks[t].clips.size(); ++i) selection_.insert({static_cast<int>(t), static_cast<int>(i)});
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Home)) {
            cursor_ = 0.0;
            if (playing) engine.seek(preview_, 0.0f);
        }
        if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) splitAtPlayhead(), changed = true;
        if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_K, false)) tool_ = Tool::Knife;
        if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) tool_ = Tool::Select;
        if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_J, false) && joinSelection()) changed = true;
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
    if (ui::smallButton("M")) track.mute = !track.mute, changed = true;
    if (muted) ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Mute the track (saved with the event)."));
    ImGui::SameLine(0, 3);
    const bool solo = solo_.count(ti) != 0;
    if (solo) ImGui::PushStyleColor(ImGuiCol_Button, ui::colorVec(ui::Role::Warn, 0.75f));
    if (ui::smallButton("S")) {
        if (solo) solo_.erase(ti);
        else solo_.insert(ti);
        if (preview_ && AudioEngine::instance().playing(preview_)) play(context, AudioEngine::instance().timelinePosition(preview_));
    }
    if (solo) ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Solo: the preview plays only soloed tracks. For listening; not saved."));
    ImGui::SameLine(0, 3);
    const bool automation = automationOpen_.count(ti) != 0;
    if (automation) ImGui::PushStyleColor(ImGuiCol_Button, ui::colorVec(ui::Role::Accent, 0.75f));
    if (ui::smallButton(track.automation.empty() ? "A" : "A*")) {
        if (automation) automationOpen_.erase(ti);
        else automationOpen_.insert(ti);
        track_ = ti;
    }
    if (automation) ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Automation: curves of the track's volume or pitch against a parameter, in a lane under the track."));
    ImGui::SameLine(0, 3);
    {
        const bool fresh = track.frozen && !frozenRender(ti).empty();
        if (track.frozen) ImGui::PushStyleColor(ImGuiCol_Button, ui::colorVec(fresh ? ui::Role::Accent : ui::Role::Warn, 0.75f));
        if (ui::smallButton("F")) {
            if (track.frozen) unfreeze(ti);
            else freeze(context, ti);
            changed = true;
        }
        if (track.frozen) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", !track.frozen ? tr("Freeze: the track plays from a render of it while you work on the rest (its instrument and effects cost nothing).")
                                    : fresh      ? tr("Frozen: it plays from its render. Click to play it live again.")
                                                 : tr("Frozen, but changed since: it plays live until it is frozen again (Track > Freeze again)."));
    }
    ImGui::SameLine(0, 3);
    const float meterW = 9.0f;
    {
        ui::ValueSpec volume;
        volume.min = -60.0f;
        volume.max = 12.0f;
        volume.defaultValue = 0.0f;
        volume.scale = ui::ValueScale::Decibel;
        volume.unit = "dB";
        volume.decimals = 1;
        if (ui::valueSlider("##volume", &track.volumeDb, volume, std::max(30.0f, origin.x + headerW - 10 - meterW - ImGui::GetCursorScreenPos().x - fs * 1.6f)))
            changed = true;
        if (ImGui::IsItemHovered() && !ImGui::IsItemActive())
            ImGui::SetTooltip("%s", tr("The track's volume: drag (Shift: finer), wheel, double-click for 0 dB, Ctrl+click to type."));
    }
    ImGui::SameLine(0, 3);
    bool removeTrack = false;
    if (ui::iconButton("delete", ui::Icon::Close, tr("Delete the track"), false, fs * 1.2f)) removeTrack = true;
    // the preview's level on this track
    if (static_cast<size_t>(ti) < trackPeaks_.size()) {
        const float peak[2] = {trackPeaks_[static_cast<size_t>(ti)][0], trackPeaks_[static_cast<size_t>(ti)][1]};
        const float rms[2] = {peak[0] * 0.7f, peak[1] * 0.7f};
        ImGui::SetCursorScreenPos(ImVec2(origin.x + headerW - meterW - 3, origin.y + 2));
        ui::levelMeter("meter", peak, rms, 2, peak[0] > 1.0f || peak[1] > 1.0f, ImVec2(meterW, rowH - 10));
    }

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
    if (track.frozen) {
        const bool fresh = !frozenRender(ti).empty();
        const char* label = fresh ? tr("frozen") : tr("frozen, changed: plays live");
        const ImVec2 size = ImGui::CalcTextSize(label);
        dl->AddText(ImVec2(l1.x - size.x - 6, l1.y - size.y - 2), ui::color(fresh ? ui::Role::Accent : ui::Role::Warn, 0.9f), label);
    }
    if (event_.loopRegion) dl->AddRectFilled(ImVec2(view_.x(event_.loopStart), l0.y), ImVec2(view_.x(event_.loopEnd), l1.y), ui::color(ui::Role::Loop, 0.10f));

    // the clips
    int hovered = -1;
    enum class Zone { Body, Edge, LeftEdge, Gain, FadeIn, FadeOut } zone = Zone::Body;
    for (size_t i = 0; i < track.clips.size(); ++i) {
        const AudioClip& in = track.clips[i];
        const float len = instrumentLength(in);
        const float x0 = view_.x(in.start);
        const float x1 = std::max(x0 + 8.0f, view_.x(in.start + len));
        const ImVec2 c0(x0, l0.y + 2), c1(x1, l1.y - 2);
        clipRects_.push_back({{ti, static_cast<int>(i)}, c0, c1});
        if (x1 < l0.x || x0 > l1.x) continue;
        const bool isSelected = selected(ti, static_cast<int>(i));
        const float round = ui::rounding(ui::Shape::Frame);
        dl->AddRectFilled(c0, c1, ui::seriesColor(ti, track.mute ? 0.18f : 0.38f), round);
        // the sound's shape: the first sound of the clip, from its offset (reversed: backwards); a looping clip
        // repeats it, with a mark where each round begins
        const float ratio = semitonesToPitch(in.pitchSemitones);
        if (const AudioPattern* pattern = in.pattern.empty() ? nullptr : event_.findPattern(in.pattern); pattern && !pattern->notes.empty()) {
            // the pattern's notes, repeated over the clip
            int lo = 127, hi = 0;
            for (const PatternNote& n : pattern->notes) lo = std::min(lo, n.key), hi = std::max(hi, n.key);
            const float span = static_cast<float>(std::max(12, hi - lo + 1));
            const TempoMap map = event_.noteMap();
            const double beat0 = map.beatAt(in.start), end = in.start + len;
            dl->PushClipRect(ImVec2(std::max(c0.x, l0.x), c0.y), ImVec2(std::min(c1.x, l1.x), c1.y), true);
            for (int pass = 0; pass < 256; ++pass) {
                const double passBeat = beat0 + pass * std::max(0.25f, pattern->length);
                if (map.timeOfBeat(passBeat) >= end) break;
                for (const PatternNote& n : pattern->notes) {
                    if (n.start >= pattern->length) continue;
                    const double t0 = map.timeOfBeat(passBeat + n.start), t1 = std::min(end, map.timeOfBeat(passBeat + n.start + n.length));
                    if (t0 >= end) continue;
                    const float y = c1.y - 3.0f - (static_cast<float>(n.key - lo) + 1.0f) / span * (c1.y - c0.y - fs - 6.0f);
                    dl->AddRectFilled(ImVec2(view_.x(t0), y), ImVec2(std::max(view_.x(t0) + 2.0f, view_.x(t1)), y + 2.5f), ui::color(ui::Role::Waveform, 0.85f));
                }
                if (pass > 0) {
                    const float mx = view_.x(map.timeOfBeat(passBeat));
                    dl->AddLine(ImVec2(mx, c0.y + 2), ImVec2(mx, c1.y - 2), ui::color(ui::Role::Loop, 0.5f), 1.0f);
                }
            }
            dl->PopClipRect();
        }
        if (!in.sounds.empty()) {
            if (const Waveform* wave = waves_.get(context, in.sounds.front().source); wave && wave->seconds > 0.0f) {
                const ImU32 waveColor = ui::color(ui::Role::Waveform, track.mute ? 0.35f : 0.8f);
                const float gain = dbToGain(std::min(in.volumeDb, 12.0f));
                dl->PushClipRect(ImVec2(std::max(c0.x, l0.x), c0.y), ImVec2(std::min(c1.x, l1.x), c1.y), true);
                auto drawPart = [&](float timelineFrom, float contentFrom, float contentTo) {  // content seconds of the sound
                    const float a = in.reverse ? wave->seconds - contentTo : contentFrom, b = in.reverse ? wave->seconds - contentFrom : contentTo;
                    const float t0 = in.start + timelineFrom, t1 = t0 + (contentTo - contentFrom) / ratio;
                    WaveformCache::draw(dl, *wave, ImVec2(view_.x(t0), c0.y), ImVec2(view_.x(t1), c1.y), a, b, waveColor, gain, in.reverse);
                };
                float content = std::fmod(in.offset, wave->seconds);
                if (!in.loop) content = in.offset;
                float at = 0.0f;
                while (at < len && content < wave->seconds) {
                    const float part = std::min((wave->seconds - content) / ratio, len - at);
                    drawPart(at, content, content + part * ratio);
                    at += part;
                    if (!in.loop) break;
                    content = 0.0f;
                    if (at < len) {  // a new round of the loop
                        const float mx = view_.x(in.start + at);
                        dl->AddLine(ImVec2(mx, c0.y + 2), ImVec2(mx, c1.y - 2), ui::color(ui::Role::Loop, 0.8f), 1.0f);
                    }
                }
                dl->PopClipRect();
            }
        }
        // overlapping the next clip on a crossfading track: an X over the overlap
        if (track.crossfade)
            for (size_t j = 0; j < track.clips.size(); ++j) {
                const AudioClip& o = track.clips[j];
                if (j == i || o.start <= in.start || o.start >= in.start + len) continue;
                const float ox0 = view_.x(o.start), ox1 = view_.x(std::min(in.start + len, o.start + instrumentLength(o)));
                if (ox1 - ox0 < 3.0f) continue;
                dl->AddLine(ImVec2(ox0, c0.y), ImVec2(ox1, c1.y), ui::color(ui::Role::Handle, 0.8f), 1.5f);
                dl->AddLine(ImVec2(ox0, c1.y), ImVec2(ox1, c0.y), ui::color(ui::Role::Handle, 0.8f), 1.5f);
            }
        // fades: the part of the clip they take off, in the shape of their curve
        const float fadeIn = std::min(in.fadeIn, len) * view_.pxPerSecond;
        const float fadeOut = in.length > 0.0f ? std::min(in.fadeOut, len) * view_.pxPerSecond : 0.0f;
        const ImU32 shade = ImGui::GetColorU32(ImGuiCol_WindowBg, 0.7f);
        auto fadeShape = [&](float fx0, float fx1, bool rising, FadeCurve curve) {
            const int steps = std::clamp(static_cast<int>((fx1 - fx0) / 4.0f), 2, 32);
            for (int s = 0; s < steps; ++s) {
                const float u0 = static_cast<float>(s) / steps, u1 = static_cast<float>(s + 1) / steps;
                const float g0 = audio::fadeGain(curve, rising ? u0 : 1.0f - u0), g1 = audio::fadeGain(curve, rising ? u1 : 1.0f - u1);
                const float xa = fx0 + (fx1 - fx0) * u0, xb = fx0 + (fx1 - fx0) * u1;
                const float h = c1.y - c0.y;
                dl->AddQuadFilled(ImVec2(xa, c0.y), ImVec2(xb, c0.y), ImVec2(xb, c0.y + h * (1.0f - g1)), ImVec2(xa, c0.y + h * (1.0f - g0)), shade);
            }
        };
        if (fadeIn > 1.0f) fadeShape(c0.x, c0.x + fadeIn, true, in.fadeInCurve);
        if (fadeOut > 1.0f) fadeShape(c1.x - fadeOut, c1.x, false, in.fadeOutCurve);
        // the gain handle: a bar at the top middle, lower the quieter the clip
        const float gainY = c0.y + 3.0f + std::clamp(-in.volumeDb, 0.0f, 24.0f) / 24.0f * (c1.y - c0.y - 8.0f);
        const ImVec2 gain0((c0.x + c1.x) * 0.5f - 7.0f, gainY), gain1((c0.x + c1.x) * 0.5f + 7.0f, gainY + 3.0f);
        dl->AddRect(c0, c1, isSelected ? ui::color(ui::Role::Selection) : ui::seriesColor(ti), round, isSelected ? 2.0f : 1.0f);
        // label: name or the first sound, the condition below
        std::string label = in.name;
        if (label.empty() && !in.pattern.empty()) {
            const AudioPattern* p = event_.findPattern(in.pattern);
            label = p && !p->name.empty() ? p->name : in.pattern;
            int uses = 0;
            for (const AudioTrack& t : event_.tracks)
                for (const AudioClip& c : t.clips) uses += c.pattern == in.pattern ? 1 : 0;
            if (uses > 1) label += "  x" + std::to_string(uses);
        }
        if (label.empty() && in.event)  // a nested event: its name behind an arrow
            label = "> " + (context.assets().find(in.event) ? pathToUtf8(context.assets().find(in.event)->path.stem()) : std::string(tr("(event missing)")));
        if (label.empty() && !in.sounds.empty())
            if (const AssetInfo* s = context.assets().find(in.sounds.front().source)) label = pathToUtf8(s->path.stem());
        if (in.sounds.size() > 1) label += " (" + std::to_string(in.sounds.size()) + ")";
        if (in.loop) label += "  ~";
        if (in.reverse) label += "  <<";
        if (in.volumeDb != 0.0f) label += trf("  {:+.1f} dB", in.volumeDb);
        dl->PushClipRect(ImVec2(std::max(c0.x, l0.x), c0.y), ImVec2(std::min(c1.x - 2, l1.x), c1.y), true);
        dl->AddText(ImVec2(c0.x + 5, c0.y + 3), ui::color(ui::Role::Text), label.empty() ? (track.isInstrument() ? tr("(no notes)") : tr("(no sound)")) : label.c_str());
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
            if (c1.x - c0.x > 40.0f) dl->AddRectFilled(gain0, gain1, ui::color(ui::Role::Handle, 0.9f), ui::rounding(ui::Shape::Grab));
        }
        if (inside && laneHovered) {
            hovered = static_cast<int>(i);
            const auto near = [&](ImVec2 h) { return std::fabs(mouse.x - h.x) <= kHandle + 2 && std::fabs(mouse.y - h.y) <= kHandle + 2; };
            if (in.length > 0.0f && near(outHandle)) zone = Zone::FadeOut;
            else if (near(inHandle)) zone = Zone::FadeIn;
            else if (c1.x - c0.x > 40.0f && mouse.x >= gain0.x - 2 && mouse.x <= gain1.x + 2 && std::fabs(mouse.y - gainY) <= 5.0f) zone = Zone::Gain;
            else if (mouse.x >= c1.x - kEdge) zone = Zone::Edge;
            else if (mouse.x <= c0.x + kEdge && c1.x - c0.x > 3 * kEdge) zone = Zone::LeftEdge;
            else zone = Zone::Body;
        }
    }
    const double mouseTime = std::max(0.0, view_.time(mouse.x));
    // the knife: where it would cut
    if (tool_ == Tool::Knife && laneHovered && hovered >= 0) {
        const float kx = view_.x(frameTime(io.KeyShift ? mouseTime : view_.snap(mouseTime)));
        dl->AddLine(ImVec2(kx, l0.y), ImVec2(kx, l1.y), ui::color(ui::Role::Playhead), 1.5f);
    }
    dl->PopClipRect();
    if (laneHovered && hovered >= 0) {
        if (tool_ == Tool::Knife) ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
        else if (zone == Zone::Edge || zone == Zone::LeftEdge) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        else if (zone == Zone::Gain) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        else if (zone != Zone::Body) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        else if (io.KeyAlt) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        if (zone == Zone::Gain && !ImGui::IsItemActive()) ImGui::SetTooltip("%s", tr("Drag up or down: the clip's gain (double-click: 0 dB)"));
    }

    // ---- press: cut (knife), select, start a drag
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && tool_ == Tool::Knife && hovered >= 0) {
        if (splitClip(ti, hovered, io.KeyShift ? mouseTime : view_.snap(mouseTime))) changed = true;
    } else if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && zone == Zone::Gain && hovered >= 0 && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        track.clips[static_cast<size_t>(hovered)].volumeDb = 0.0f;
        changed = true;
    } else if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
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
                drag_ = zone == Zone::Edge       ? Drag::Resize
                        : zone == Zone::LeftEdge ? Drag::TrimLeft
                        : zone == Zone::Gain     ? Drag::Gain
                        : zone == Zone::FadeIn   ? Drag::FadeIn
                        : zone == Zone::FadeOut  ? Drag::FadeOut
                        : io.KeyAlt              ? Drag::Slip
                                                 : Drag::Move;
                grabTime_ = mouseTime;
                grabY_ = mouse.y;
                grabTrack_ = ti;
                moved_ = false;
                origins_.clear();
                for (const Clip& c : selection_) {
                    const AudioClip& o = event_.tracks[static_cast<size_t>(c.first)].clips[static_cast<size_t>(c.second)];
                    origins_.push_back({c, o.start, o.offset, o.length, o.volumeDb});
                }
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
        AudioClip* in = primary();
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
                    event_.tracks[static_cast<size_t>(o.clip.first)].clips[static_cast<size_t>(o.clip.second)].start = static_cast<float>(o.start + delta);
            }
        } else if (in && drag_ == Drag::Resize) {
            in->length = std::max(0.02f, static_cast<float>(view_.snap(mouseTime, &edges)) - in->start);
            // past the end of its sound it repeats the sound
            const float content = contentLength(*in);
            if (!in->loop && content > 0.0f && !in->reverse && in->length > (content - in->offset) / semitonesToPitch(in->pitchSemitones) + 0.01f) in->loop = true;
            moved_ = true;
        } else if (in && drag_ == Drag::TrimLeft && !origins_.empty()) {
            // the left edge: start and offset move together, the content stays where it is on the timeline
            const Origin* o = &origins_.front();
            for (const Origin& x : origins_)
                if (x.clip == Clip{track_, instrument_}) o = &x;
            const float ratio = semitonesToPitch(in->pitchSemitones);
            double newStart = frameTime(view_.snap(mouseTime, &edges));
            const double earliest = o->start - o->offset / ratio;  // the sound's first sample
            if (!in->loop) newStart = std::max(newStart, earliest);
            const double end = o->length > 0.0f ? o->start + o->length : o->start + instrumentLength(*in);
            newStart = std::clamp(newStart, 0.0, end - 0.01);
            const float delta = static_cast<float>(newStart - o->start);
            in->start = static_cast<float>(newStart);
            in->offset = std::max(0.0f, o->offset + delta * ratio);
            if (o->length > 0.0f) in->length = std::max(0.01f, o->length - delta);
            moved_ = true;
        } else if (in && drag_ == Drag::Slip && !origins_.empty()) {
            // the content slides inside the clip; the clip stays
            const Origin* o = &origins_.front();
            for (const Origin& x : origins_)
                if (x.clip == Clip{track_, instrument_}) o = &x;
            const float ratio = semitonesToPitch(in->pitchSemitones);
            float offset = o->offset - static_cast<float>(mouseTime - grabTime_) * ratio;
            const float content = contentLength(*in);
            if (in->loop && content > 0.0f) offset = std::fmod(std::fmod(offset, content) + content, content);
            in->offset = std::clamp(offset, 0.0f, content > 0.0f ? content : 3600.0f);
            moved_ = true;
        } else if (in && drag_ == Drag::Gain && !origins_.empty()) {
            const float dy = mouse.y - grabY_;
            for (const Origin& o : origins_)
                event_.tracks[static_cast<size_t>(o.clip.first)].clips[static_cast<size_t>(o.clip.second)].volumeDb =
                    std::clamp(std::round((o.volumeDb - dy * (io.KeyShift ? 0.02f : 0.2f)) * 10.0f) / 10.0f, -60.0f, 24.0f);
            ImGui::SetTooltip("%s", trf("{:+.1f} dB", in->volumeDb).c_str());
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
    if (laneHovered && hovered < 0 && tool_ == Tool::Select && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        const float start = static_cast<float>(view_.snap(mouseTime));
        if (track.isInstrument()) {
            addNoteClip(ti, start);
        } else {
            AudioClip in;
            in.start = start;
            track.clips.push_back(in);
            selectOnly(ti, static_cast<int>(track.clips.size()) - 1);
        }
        changed = true;
    }
    // a sound file dropped: a new clip with it
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ME_ASSET"); p && p->DataSize == sizeof(AssetId)) {
            AssetId id;
            std::memcpy(&id, p->Data, sizeof(id));
            const AssetInfo* info = context.assets().find(id);
            if (info && (info->type == AssetType::Audio || (info->type == AssetType::AudioEvent && id != asset_))) {
                AudioClip in;
                in.start = static_cast<float>(view_.snap(mouseTime));
                if (info->type == AssetType::AudioEvent) in.event = id;  // a nested event
                else in.sounds.push_back({id, 1.0f});
                track.clips.push_back(in);
                selectOnly(ti, static_cast<int>(track.clips.size()) - 1);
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
            if (AudioClip* in = primary(); in && ImGui::MenuItem(tr("Length of the sound"), nullptr, false, in->length > 0.0f)) {
                for (const Clip& c : selection_) event_.tracks[static_cast<size_t>(c.first)].clips[static_cast<size_t>(c.second)].length = 0.0f;
                changed = true;
            }
            if (ImGui::MenuItem(tr("Cut at the playhead"), "S")) splitAtPlayhead(), changed = true;
            if (AudioClip* in = primary(); in && !in->pattern.empty()) {
                int uses = 0;
                for (const AudioTrack& t : event_.tracks)
                    for (const AudioClip& c : t.clips) uses += c.pattern == in->pattern ? 1 : 0;
                if (ImGui::MenuItem(tr("Make unique"), nullptr, false, uses > 1)) makeUnique(track_, instrument_), changed = true;
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The clip gets a copy of its pattern: editing it no longer changes the other clips."));
            }
            if (ImGui::MenuItem(tr("Join"), "Ctrl+J", false, selection_.size() == 2) && joinSelection()) changed = true;
            if (AudioClip* in = primary()) {
                if (ImGui::MenuItem(tr("Reverse"), nullptr, in->reverse, !event_.stream)) {
                    const bool reverse = !in->reverse;
                    for (const Clip& c : selection_) event_.tracks[static_cast<size_t>(c.first)].clips[static_cast<size_t>(c.second)].reverse = reverse;
                    changed = true;
                }
                if (ImGui::MenuItem(tr("Loop"), nullptr, in->loop)) {
                    const bool loop = !in->loop;
                    for (const Clip& c : selection_) event_.tracks[static_cast<size_t>(c.first)].clips[static_cast<size_t>(c.second)].loop = loop;
                    changed = true;
                }
                static const char* kCurves[] = {TR_NOOP("Linear"), TR_NOOP("Equal power"), TR_NOOP("Exponential"), TR_NOOP("S-curve")};
                for (int side = 0; side < 2; ++side) {
                    if (!ImGui::BeginMenu(side == 0 ? tr("Fade in curve") : tr("Fade out curve"))) continue;
                    const FadeCurve shownCurve = side == 0 ? in->fadeInCurve : in->fadeOutCurve;
                    for (int k = 0; k < 4; ++k)
                        if (ImGui::MenuItem(tr(kCurves[k]), nullptr, static_cast<int>(shownCurve) == k)) {
                            for (const Clip& c : selection_) {
                                AudioClip& x = event_.tracks[static_cast<size_t>(c.first)].clips[static_cast<size_t>(c.second)];
                                (side == 0 ? x.fadeInCurve : x.fadeOutCurve) = static_cast<FadeCurve>(k);
                            }
                            changed = true;
                        }
                    ImGui::EndMenu();
                }
                if (ImGui::BeginMenu(tr("Normalize"))) {
                    if (ImGui::MenuItem(tr("Peak to -1 dBFS"))) normalizeSelection(context, false), changed = true;
                    if (ImGui::MenuItem(tr("Loudness to -16 LUFS"))) normalizeSelection(context, true), changed = true;
                    ImGui::EndMenu();
                }
                if (ImGui::MenuItem(tr("Play the clip alone"))) playClip(context, track_, instrument_);
                if (ImGui::MenuItem(tr("Render the clip to a new file"))) renderToFile(context, true);
            }
            if (ImGui::MenuItem(tr("Delete"), "Del")) deleteSelection(), changed = true;
            ImGui::Separator();
        }
        if (ImGui::MenuItem(tr("Paste here"), "Ctrl+V", false, !g_clipboard.empty())) paste(view_.snap(menuTime_), ti), changed = true;
        if (ImGui::MenuItem(tr("New clip here"))) {
            AudioClip in;
            in.start = static_cast<float>(view_.snap(menuTime_));
            track.clips.push_back(in);
            selectOnly(ti, static_cast<int>(track.clips.size()) - 1);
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

void AudioDesigner::drawInspectorPanel(EditorContext& context) {
    const bool hasTrack = track_ >= 0 && track_ < static_cast<int>(event_.tracks.size());
    AudioClip* in = primary();
    bool changed = false;
    if (in && !in->pattern.empty()) {  // a note clip: its pattern and where it is
        ImGui::SeparatorText(tr("Note clip"));
        ImGui::PushID("noteClip");
        AudioPattern* pattern = nullptr;
        for (AudioPattern& p : event_.patterns)
            if (p.id == in->pattern) pattern = &p;
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##pattern", pattern ? (pattern->name.empty() ? pattern->id.c_str() : pattern->name.c_str()) : tr("(missing pattern)"))) {
            for (const AudioPattern& p : event_.patterns)
                if (ImGui::Selectable((p.name.empty() ? p.id : p.name).c_str(), p.id == in->pattern)) in->pattern = p.id, changed = true;
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The pattern it plays: clips that play the same pattern change together."));
        changed |= ui::dragFloat(tr("Start (s)"), &in->start, 0.01f, 0.0f, 3600.0f, "%.2f");
        changed |= ui::dragFloat(tr("Length (s)"), &in->length, 0.01f, 0.0f, 3600.0f, in->length > 0.0f ? "%.2f" : tr("one round"));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The pattern repeats over the clip's length."));
        ui::hint(tr("Its notes are in the Notes tab under the arrangement."));
        ImGui::PopID();
        in = nullptr;  // (not an audio clip)
    }
    if (in) {
        ImGui::SeparatorText(selection_.size() > 1 ? trf("Clip ({} selected)", selection_.size()).c_str() : tr("Clip"));
        ImGui::PushID("clip");
        changed |= audioui::nestedEventField(context, *in, asset_);
        if (in->event) {
            if (const AssetInfo* nested = context.assets().find(in->event); nested && ui::smallButton(tr("Open"), tr("Opens the nested event in the Audio Designer")))
                openNested_ = nested->path;
        } else {
            changed |= audioui::soundsList(context, *in, [](void* self, AssetId id) {
                auto* d = static_cast<AudioDesigner*>(self);
                d->stopPreview();
                PlayParams p;
                p.owner = d;
                d->preview_ = AudioEngine::instance().playSound(id, p);
            }, this);
        }
        changed |= audioui::instrumentSettings(context, event_, *in);
        ImGui::PopID();
    }
    if (hasTrack) {
        AudioTrack& track = event_.tracks[static_cast<size_t>(track_)];
        ImGui::SeparatorText(tr("Track"));
        ImGui::PushID("track");
        ImGui::SetNextItemWidth(-FLT_MIN);
        changed |= audioui::inputText("##trackName", track.name);
        ui::ValueSpec volume;
        volume.min = -40.0f, volume.max = 12.0f, volume.defaultValue = 0.0f, volume.unit = "dB", volume.scale = ui::ValueScale::Decibel, volume.decimals = 1;
        changed |= ui::valueSlider("##trackVolume", &track.volumeDb, volume, ImGui::GetContentRegionAvail().x);
        changed |= ImGui::Checkbox(tr("Mute"), &track.mute);
        ImGui::SameLine(0, ImGui::GetFontSize());
        changed |= ImGui::Checkbox(tr("Crossfade overlaps"), &track.crossfade);

        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("Clips that overlap on this track fade into each other over the overlap (tracks of older files add them up)."));
        if (track.crossfade) {
            static const char* kCurves[] = {TR_NOOP("Linear"), TR_NOOP("Equal power"), TR_NOOP("Exponential"), TR_NOOP("S-curve")};
            int curve = static_cast<int>(track.crossfadeCurve);
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (audioui::combo("##crossfadeCurve", curve, kCurves, 4)) track.crossfadeCurve = static_cast<FadeCurve>(curve), changed = true;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Crossfade curve"));
        }
        // freezing
        if (!track.frozen) {
            if (ui::button(tr("Freeze"), ui::Icon::None, tr("The track plays from a render of it while you work on the rest: its instrument and effects cost nothing. Editing it plays it live until it is frozen again.")))
                freeze(context, track_);
        } else {
            const bool fresh = !frozenRender(track_).empty();
            ImGui::TextColored(ui::colorVec(fresh ? ui::Role::Good : ui::Role::Warn), "%s", fresh ? tr("Frozen: plays from its render") : tr("Frozen, changed since: plays live"));
            if (!fresh) {
                if (ui::button(tr("Freeze again"))) freeze(context, track_);
                ImGui::SameLine();
            }
            if (ui::button(tr("Unfreeze"))) unfreeze(track_), changed = true;
        }
        // a layer of adaptive music: plays only while a parameter is in range (checked at bar lines)
        ImGui::SeparatorText(tr("Layer"));
        const auto params = audioui::parametersOf(context, event_);
        LayerCondition& layer = track.layer;
        std::string when = layer.active() ? layer.parameter : std::string(tr("always plays"));
        if (layer.active()) when += !layer.label.empty() ? " = " + layer.label : trf(" in {:g}..{:g}", layer.min, layer.max);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##layer", when.c_str(), ImGuiComboFlags_HeightLarge)) {
            if (ImGui::Selectable(tr("always plays"), !layer.active())) layer.parameter.clear(), layer.label.clear(), changed = true;
            for (const AudioParameterDesc& p : params) {
                if (p.kind == ParameterKind::Labeled) {
                    for (const std::string& l : p.labels)
                        if (ImGui::Selectable((p.name + " = " + l).c_str(), layer.parameter == p.name && layer.label == l)) layer.parameter = p.name, layer.label = l, changed = true;
                } else if (ImGui::Selectable(p.name.c_str(), layer.parameter == p.name && layer.label.empty())) {
                    layer.parameter = p.name, layer.label.clear(), layer.min = p.min + (p.max - p.min) * 0.5f, layer.max = p.max;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", tr("The track plays only while this holds: a layer that comes in with Intensity. It is checked at bar lines (always, without a tempo)."));
        if (layer.active()) {
            if (layer.label.empty()) {
                float range[2] = {layer.min, layer.max};
                ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
                if (ImGui::DragFloat2(tr("Range"), range, 0.01f)) layer.min = std::min(range[0], range[1]), layer.max = std::max(range[0], range[1]), changed = true;
            }
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
            changed |= ImGui::DragFloat(tr("Fade (s)"), &layer.fade, 0.01f, 0.0f, 10.0f, "%.2f");
        }
        ImGui::PopID();
    }
    if (ImGui::CollapsingHeader(tr("Event"), in || hasTrack ? 0 : ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::PushID("event");
        changed |= audioui::eventMacros(context, event_);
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
        ImGui::PopID();
    }
    if (changed) save(context);
}

// ------------------------------------------------------------------------------------ the clip editor

// The selected clip's whole sound across the panel, the part the clip plays bright, the rest dimmed; handles for
// its offset (the left edge: trims), its end (its length), its fades; marks where a looping clip begins again.
void AudioDesigner::drawClipEditor(EditorContext& context) {
    AudioClip* in = primary();
    if (!in) {
        ui::emptyState(tr("No clip selected"), tr("Click a clip in the arrangement to see its sound here: drag the edges of the bright part to trim it."), ui::Icon::Audio);
        return;
    }
    if (!in->pattern.empty()) {
        ui::emptyState(tr("A note clip"), tr("It plays notes, not a sound: they are in the Notes tab."), ui::Icon::Audio);
        return;
    }
    if (in->event) {
        ui::emptyState(tr("A nested event"), tr("It plays another event: open it from the inspector to edit what it plays."), ui::Icon::Audio);
        return;
    }
    const float fs = ImGui::GetFontSize();
    bool changed = false;
    // the strip above the sound
    std::string name = in->name;
    if (name.empty() && !in->sounds.empty())
        if (const AssetInfo* s = context.assets().find(in->sounds.front().source)) name = pathToUtf8(s->path.stem());
    ImGui::TextUnformatted(name.empty() ? tr("(no sound)") : name.c_str());
    ImGui::SameLine();
    if (ui::smallButton(tr("Play clip"), tr("Plays this clip alone, from its start"))) playClip(context, track_, instrument_);
    ImGui::SameLine();
    const float ratio = semitonesToPitch(in->pitchSemitones);
    const float content = contentLength(*in);
    const float len = instrumentLength(*in);
    ImGui::TextDisabled("%s", trf("offset {:.3f} s   length {:.3f} s   gain {:+.1f} dB{}{}", in->offset, len, in->volumeDb, in->loop ? tr("   loops") : "",
                                  in->reverse ? tr("   reversed") : "").c_str());
    if (in->sounds.empty() || content <= 0.0f) {
        ui::hint(tr("Drop a sound on the clip (or pick one in the inspector) to see it here."));
        return;
    }
    const Waveform* wave = waves_.get(context, in->sounds.front().source);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 size(std::max(40.0f, avail.x), std::max(fs * 4.0f, avail.y - 4.0f));
    const ImVec2 p1(p0.x + size.x, p0.y + size.y);
    ImGui::InvisibleButton("sound", size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, ui::color(ui::Role::Canvas), ui::rounding(ui::Shape::Frame));
    // content seconds (of the sound as the clip reads it: reversed when it plays backwards) <-> x
    auto xOf = [&](float t) { return p0.x + t / content * size.x; };
    auto tOf = [&](float x) { return std::clamp((x - p0.x) / size.x * content, 0.0f, content); };
    // what the clip plays: from its offset for its length (in content seconds), bright; the rest of the sound dim
    const float played = len * ratio;
    const float from = in->loop ? std::fmod(in->offset, content) : std::min(in->offset, content);
    const float to = in->loop ? std::min(content, from + played) : std::min(content, from + played);
    const float gain = dbToGain(std::min(in->volumeDb, 12.0f));
    dl->AddRectFilled(ImVec2(xOf(from), p0.y), ImVec2(xOf(to), p1.y), ui::color(ui::Role::Selection, 0.10f));
    if (wave) {
        WaveformCache::draw(dl, *wave, p0, p1, 0.0f, wave->seconds, ui::color(ui::Role::Waveform, 0.25f), gain, in->reverse);
        dl->PushClipRect(ImVec2(xOf(from), p0.y), ImVec2(xOf(to), p1.y), true);
        WaveformCache::draw(dl, *wave, p0, p1, 0.0f, wave->seconds, ui::color(ui::Role::Waveform, 0.95f), gain, in->reverse);
        dl->PopClipRect();
    }
    if (in->loop && played > content - from + 1e-3f) {  // it comes round again: the rest of its rounds start at 0
        dl->AddRectFilled(p0, ImVec2(xOf(std::min(content, played - (content - from))), p1.y), ui::color(ui::Role::Loop, 0.12f));
        ImGui::SetCursorScreenPos(ImVec2(p0.x + 4, p1.y - fs - 4));
        ImGui::TextColored(ui::colorVec(ui::Role::Loop), "%s", trf("loops {:.1f} times", played / content).c_str());
    }
    const ImU32 edge = ui::color(ui::Role::Selection);
    dl->AddLine(ImVec2(xOf(from), p0.y), ImVec2(xOf(from), p1.y), edge, 2.0f);
    dl->AddLine(ImVec2(xOf(to), p0.y), ImVec2(xOf(to), p1.y), edge, 2.0f);
    // fades as lines from the corners
    const float fadeInX = xOf(std::min(to, from + in->fadeIn * ratio));
    const float fadeOutX = xOf(std::max(from, to - (in->length > 0.0f ? in->fadeOut * ratio : 0.0f)));
    dl->AddLine(ImVec2(xOf(from), p1.y), ImVec2(fadeInX, p0.y), ui::color(ui::Role::Handle), 1.5f);
    if (in->length > 0.0f) dl->AddLine(ImVec2(fadeOutX, p0.y), ImVec2(xOf(to), p1.y), ui::color(ui::Role::Handle), 1.5f);
    dl->AddCircleFilled(ImVec2(fadeInX, p0.y + kHandle + 1), kHandle, ui::color(ui::Role::Handle));
    if (in->length > 0.0f) dl->AddCircleFilled(ImVec2(fadeOutX, p0.y + kHandle + 1), kHandle, ui::color(ui::Role::Handle));
    // dragging: the nearest of the handles when the press began
    static int grabbed = -1;  // 0 offset (trim), 1 end, 2 fade in, 3 fade out
    static float grabStart = 0.0f, grabOffset = 0.0f, grabLength = 0.0f;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool hovered = ImGui::IsItemHovered();
    int near = -1;
    if (hovered || ImGui::IsItemActive()) {
        const float d[4] = {std::fabs(mouse.x - xOf(from)), std::fabs(mouse.x - xOf(to)),
                            mouse.y < p0.y + 3 * kHandle ? std::fabs(mouse.x - fadeInX) : 1e9f, mouse.y < p0.y + 3 * kHandle && in->length > 0.0f ? std::fabs(mouse.x - fadeOutX) : 1e9f};
        float best = 8.0f;
        for (int k = 0; k < 4; ++k)
            if (d[k] < best) best = d[k], near = k;
    }
    if (hovered && near >= 0) ImGui::SetMouseCursor(near < 2 ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_Hand);
    if (ImGui::IsItemActivated()) {
        grabbed = near;
        grabStart = in->start;
        grabOffset = in->offset;
        grabLength = in->length > 0.0f ? in->length : len;
    }
    if (ImGui::IsItemActive() && grabbed >= 0) {
        const float t = tOf(mouse.x);
        if (grabbed == 0 && !in->loop) {  // the left edge: trim, the content stays on the timeline
            const float delta = std::clamp((t - grabOffset) / ratio, -grabStart, grabLength - 0.01f);
            in->start = static_cast<float>(frameTime(grabStart + delta));
            in->offset = std::max(0.0f, grabOffset + (in->start - grabStart) * ratio);
            in->length = std::max(0.01f, grabLength - (in->start - grabStart));
        } else if (grabbed == 0) {  // a looping clip: slip where it begins in the sound
            in->offset = t;
        } else if (grabbed == 1) {
            in->length = std::max(0.01f, (t - from) / ratio);
        } else if (grabbed == 2) {
            in->fadeIn = std::clamp((t - from) / ratio, 0.0f, len);
        } else {
            in->fadeOut = std::clamp((to - t) / ratio, 0.0f, len);
        }
        changed = true;
    }
    if (ImGui::IsItemDeactivated()) grabbed = -1;
    if (changed) save(context);
}

// ------------------------------------------------------------------------------------ the effects panel

// Markers (named points, which may change the tempo or meter) and sections (named ranges with their own loops) in a
// lane under the ruler: drag them, right-click to add, rename, loop or remove; double-click a section to put the
// playhead at its start.
void AudioDesigner::drawArrangementLane(ImVec2 min, ImVec2 max, bool& changed) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const float fs = ImGui::GetFontSize();
    dl->AddRectFilled(min, max, ui::color(ui::Role::LaneAlt));
    dl->PushClipRect(min, max, true);
    int hoverMarker = -1, hoverSection = -1, hoverEdge = 0;
    const float mx = io.MousePos.x;
    const bool inLane = io.MousePos.y >= min.y && io.MousePos.y < max.y && mx >= min.x && mx < max.x;
    const float textY = min.y + (max.y - min.y - fs) * 0.5f;
    for (size_t i = 0; i < event_.sections.size(); ++i) {
        const AudioSection& s = event_.sections[i];
        const float x0 = view_.x(s.start), x1 = view_.x(s.end);
        dl->AddRectFilled(ImVec2(x0, min.y + 2), ImVec2(x1, max.y - 2), ui::seriesColor(static_cast<int>(i), 0.45f), ui::rounding(ui::Shape::Frame));
        dl->AddRect(ImVec2(x0, min.y + 2), ImVec2(x1, max.y - 2), ui::seriesColor(static_cast<int>(i)), ui::rounding(ui::Shape::Frame));
        const std::string label = s.loop ? s.name + "  " + tr("(loops)") : s.name;
        dl->AddText(ImVec2(x0 + 5, textY), ui::color(ui::Role::Text), label.c_str());
        if (inLane && mx >= x0 - 4 && mx <= x1 + 4) {
            hoverSection = static_cast<int>(i);
            hoverEdge = std::fabs(mx - x0) < 5 ? 2 : std::fabs(mx - x1) < 5 ? 3 : 4;
        }
    }
    for (size_t i = 0; i < event_.markers.size(); ++i) {
        const AudioMarker& m = event_.markers[i];
        const float x = view_.x(m.time);
        dl->AddLine(ImVec2(x, min.y), ImVec2(x, max.y), ui::color(ui::Role::Accent), 2.0f);
        dl->AddTriangleFilled(ImVec2(x, min.y), ImVec2(x + 8, min.y), ImVec2(x, min.y + 8), ui::color(ui::Role::Accent));
        std::string label = m.name;
        if (m.tempo > 0.0f) label += trf("  {:g} bpm", m.tempo);
        if (m.meterBeats > 0) label += trf("  {}/{}", m.meterBeats, m.meterNote);
        // a marker where a section's name is written: after it (no overlap); one of the same name says nothing more
        float textX = x + 10;
        bool said = false;
        for (const AudioSection& s : event_.sections) {
            const float sx = view_.x(s.start);
            if (sx > x + 2 || sx + ImGui::CalcTextSize((s.name + "  " + tr("(loops)")).c_str()).x + 10 < x) continue;
            said = said || (s.name == m.name && std::fabs(sx - x) < 3 && m.tempo <= 0.0f && m.meterBeats <= 0);
            textX = std::max(textX, sx + ImGui::CalcTextSize((s.loop ? s.name + "  " + tr("(loops)") : s.name).c_str()).x + 16);
        }
        if (!said) dl->AddText(ImVec2(textX, textY), ui::color(ui::Role::Text), label.c_str());
        if (inLane && std::fabs(mx - x) < 6) hoverMarker = static_cast<int>(i);
    }
    if (event_.sections.empty() && event_.markers.empty())
        dl->AddText(ImVec2(min.x + 6, textY), ui::color(ui::Role::TextDim), tr("Markers and sections: right-click to add one"));
    dl->PopClipRect();
    ImGui::SetCursorScreenPos(min);
    ImGui::InvisibleButton("lane", ImVec2(std::max(1.0f, max.x - min.x), std::max(1.0f, max.y - min.y)));
    const double t = std::max(0.0, view_.time(mx));
    if (ImGui::IsItemHovered() && (hoverMarker >= 0 || (hoverSection >= 0 && hoverEdge != 4))) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    if (ImGui::IsItemActivated()) {
        laneDrag_ = -1;
        if (hoverMarker >= 0) laneDrag_ = hoverMarker, laneDragKind_ = 1;
        else if (hoverSection >= 0) laneDrag_ = hoverSection, laneDragKind_ = hoverEdge, laneDragOffset_ = t - event_.sections[static_cast<size_t>(hoverSection)].start;
    }
    if (ImGui::IsItemActive() && laneDrag_ >= 0 && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0f)) {
        const std::vector<double> edges = snapEdges();
        if (laneDragKind_ == 1 && laneDrag_ < static_cast<int>(event_.markers.size())) {
            event_.markers[static_cast<size_t>(laneDrag_)].time = static_cast<float>(std::max(0.0, view_.snap(t, &edges)));
        } else if (laneDragKind_ > 1 && laneDrag_ < static_cast<int>(event_.sections.size())) {
            AudioSection& s = event_.sections[static_cast<size_t>(laneDrag_)];
            if (laneDragKind_ == 2) s.start = std::clamp(static_cast<float>(view_.snap(t, &edges)), 0.0f, s.end - 0.05f);
            else if (laneDragKind_ == 3) s.end = std::max(static_cast<float>(view_.snap(t, &edges)), s.start + 0.05f);
            else {
                const float len = s.end - s.start;
                s.start = std::max(0.0f, static_cast<float>(view_.snap(t - laneDragOffset_, &edges)));
                s.end = s.start + len;
            }
        }
    }
    if (ImGui::IsItemDeactivated() && laneDrag_ >= 0) {
        laneDrag_ = -1;
        changed = true;
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && hoverSection >= 0) cursor_ = event_.sections[static_cast<size_t>(hoverSection)].start;
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        laneMenuMarker_ = hoverMarker;
        laneMenuSection_ = hoverMarker >= 0 ? -1 : hoverSection;
        laneMenuTime_ = view_.snap(t);
        ImGui::OpenPopup("laneMenu");
    }
    if (ImGui::BeginPopup("laneMenu")) {
        if (laneMenuMarker_ >= 0 && laneMenuMarker_ < static_cast<int>(event_.markers.size())) {
            AudioMarker& m = event_.markers[static_cast<size_t>(laneMenuMarker_)];
            ImGui::SetNextItemWidth(fs * 10);
            changed |= audioui::inputText(tr("Name"), m.name);
            bool tempo = m.tempo > 0.0f, meter = m.meterBeats > 0;
            if (ImGui::Checkbox(tr("Tempo from here"), &tempo)) m.tempo = tempo ? std::max(20.0f, event_.tempo > 0.0f ? event_.tempo : 120.0f) : 0.0f, changed = true;
            if (tempo) {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(fs * 5);
                changed |= ImGui::DragFloat("##tempo", &m.tempo, 0.2f, 20.0f, 400.0f, "%.1f bpm");
            }
            if (ImGui::Checkbox(tr("Meter from here"), &meter)) m.meterBeats = meter ? event_.meterBeats : 0, m.meterNote = meter ? event_.meterNote : 0, changed = true;
            if (meter) {
                ImGui::SameLine();
                int v[2] = {m.meterBeats, m.meterNote};
                ImGui::SetNextItemWidth(fs * 5);
                if (ImGui::InputInt2("##meter", v)) m.meterBeats = std::clamp(v[0], 1, 32), m.meterNote = std::clamp(v[1], 1, 32), changed = true;
            }
            if (ImGui::MenuItem(tr("Remove the marker"))) {
                event_.markers.erase(event_.markers.begin() + laneMenuMarker_);
                laneMenuMarker_ = -1;
                changed = true;
            }
        } else if (laneMenuSection_ >= 0 && laneMenuSection_ < static_cast<int>(event_.sections.size())) {
            AudioSection& s = event_.sections[static_cast<size_t>(laneMenuSection_)];
            ImGui::SetNextItemWidth(fs * 10);
            std::string name = s.name;
            if (audioui::inputText(tr("Name"), name) && !name.empty() && !event_.findSection(name)) {
                for (AudioTransition& x : event_.transitions) {  // the transitions follow the rename
                    if (x.from == s.name) x.from = name;
                    if (x.to == s.name) x.to = name;
                }
                s.name = name;
                changed = true;
            }
            changed |= ImGui::Checkbox(tr("Loops"), &s.loop);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("The playhead repeats the section until a transition leaves it (or the event is released)."));
            if (ImGui::MenuItem(tr("Play from here"))) cursor_ = s.start;
            if (ImGui::MenuItem(tr("Remove the section"))) {
                event_.sections.erase(event_.sections.begin() + laneMenuSection_);
                laneMenuSection_ = -1;
                changed = true;
            }
        } else {
            if (ImGui::MenuItem(tr("Add a marker here"))) {
                AudioMarker m;
                m.time = static_cast<float>(laneMenuTime_);
                m.name = trf("Marker {}", event_.markers.size() + 1);
                event_.markers.push_back(m);
                changed = true;
            }
            if (ImGui::MenuItem(tr("Add a section here"))) {
                AudioSection s;
                s.start = static_cast<float>(laneMenuTime_);
                const double length = tempoMap_.empty() ? 4.0 : tempoMap_.timeOfBar(tempoMap_.barAt(s.start) + 4.0) - s.start;  // four bars
                s.end = s.start + static_cast<float>(length);
                for (int n = static_cast<int>(event_.sections.size()) + 1;; ++n) {
                    s.name = trf("Section {}", n);
                    if (!event_.findSection(s.name)) break;
                }
                event_.sections.push_back(s);
                changed = true;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", tr("Four bars from here (four seconds without a tempo). An event with sections plays them instead of its loop region."));
        }
        ImGui::EndPopup();
    }
    if (changed && laneDrag_ < 0) {
        std::sort(event_.markers.begin(), event_.markers.end(), [](const AudioMarker& a, const AudioMarker& b) { return a.time < b.time; });
        std::stable_sort(event_.sections.begin(), event_.sections.end(), [](const AudioSection& a, const AudioSection& b) { return a.start < b.start; });
    }
}

// The rules that move the music between sections and markers, and buttons that try them on the preview.
void AudioDesigner::drawTransitionsPanel(EditorContext& context) {
    AudioEngine& engine = AudioEngine::instance();
    const float fs = ImGui::GetFontSize();
    bool changed = false;
    const bool playing = preview_ && engine.playing(preview_);
    if (event_.sections.empty() && event_.markers.empty()) {
        ui::emptyState(tr("No sections yet"), tr("Right-click the lane under the ruler to add sections (Explore, Combat) and markers; transitions move the music between them."),
                       ui::Icon::Info);
        return;
    }
    // try them on the preview
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", tr("Go to (while the preview plays):"));
    MusicPosition pos;
    const bool known = playing && engine.musicPosition(preview_, pos);
    auto goTo = [&](const std::string& name) {
        ImGui::SameLine();
        const bool pending = known && pos.pendingTransition == name;
        ImGui::BeginDisabled(!playing);
        ImGui::PushID(name.c_str());
        if (ui::button(name.c_str(), ui::Icon::None, pending ? tr("Waiting for its quantization point") : nullptr, pending || (known && pos.section == name)))
            engine.transitionTo(preview_, name);
        ImGui::PopID();
        ImGui::EndDisabled();
    };
    for (const AudioSection& s : event_.sections) goTo(s.name);
    for (const AudioMarker& m : event_.markers) goTo(m.name);
    if (known && !pos.section.empty()) {
        ImGui::SameLine(0, fs);
        ImGui::TextDisabled("%s", trf("now: {}, bar {}.{}", pos.section, pos.bar + 1, pos.beat + 1).c_str());
    }
    ImGui::Separator();
    static const char* const kQuantize[] = {TR_NOOP("At once"), TR_NOOP("Next beat"), TR_NOOP("Next bar"), TR_NOOP("Section end"), TR_NOOP("Next marker")};
    static const char* const kKinds[] = {TR_NOOP("Cut"), TR_NOOP("Crossfade"), TR_NOOP("Let it ring")};
    const auto params = audioui::parametersOf(context, event_);
    int remove = -1;
    if (ImGui::BeginTable("transitions", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV)) {
        ImGui::TableSetupColumn(tr("From"));
        ImGui::TableSetupColumn(tr("To"));
        ImGui::TableSetupColumn(tr("When"));
        ImGui::TableSetupColumn(tr("Lands on"));
        ImGui::TableSetupColumn(tr("How"));
        ImGui::TableSetupColumn(tr("Fade"));
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, fs * 1.6f);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < event_.transitions.size(); ++i) {
            AudioTransition& t = event_.transitions[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo("##from", t.from.empty() ? tr("anywhere") : t.from.c_str())) {
                if (ImGui::Selectable(tr("anywhere"), t.from.empty())) t.from.clear(), changed = true;
                for (const AudioSection& s : event_.sections)
                    if (ImGui::Selectable(s.name.c_str(), s.name == t.from)) t.from = s.name, changed = true;
                ImGui::EndCombo();
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            const bool missing = !event_.findSection(t.to) && !event_.findMarker(t.to);
            if (missing) ImGui::PushStyleColor(ImGuiCol_Text, ui::colorVec(ui::Role::Bad));
            if (ImGui::BeginCombo("##to", t.to.empty() ? tr("(choose)") : t.to.c_str())) {
                for (const AudioSection& s : event_.sections)
                    if (ImGui::Selectable(s.name.c_str(), s.name == t.to)) t.to = s.name, changed = true;
                for (const AudioMarker& m : event_.markers)
                    if (ImGui::Selectable(trf("{} (marker)", m.name).c_str(), m.name == t.to)) t.to = m.name, changed = true;
                ImGui::EndCombo();
            }
            if (missing) ImGui::PopStyleColor();
            // when: by a parameter, or only when game code asks
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            std::string when = t.parameter.empty() ? std::string(tr("game code asks")) : t.parameter;
            if (!t.parameter.empty()) when += !t.label.empty() ? " = " + t.label : trf(" in {:g}..{:g}", t.min, t.max);
            if (ImGui::BeginCombo("##when", when.c_str(), ImGuiComboFlags_HeightLarge)) {
                if (ImGui::Selectable(tr("game code asks"), t.parameter.empty())) t.parameter.clear(), t.label.clear(), changed = true;
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tr("Only AudioInstance.TransitionTo starts it."));
                for (const AudioParameterDesc& p : params) {
                    if (p.kind == ParameterKind::Labeled) {
                        for (const std::string& l : p.labels)
                            if (ImGui::Selectable((p.name + " = " + l).c_str(), t.parameter == p.name && t.label == l)) t.parameter = p.name, t.label = l, changed = true;
                    } else if (ImGui::Selectable(p.name.c_str(), t.parameter == p.name && t.label.empty())) {
                        t.parameter = p.name, t.label.clear(), t.min = p.min + (p.max - p.min) * 0.5f, t.max = p.max;
                        changed = true;
                    }
                }
                if (!t.parameter.empty() && t.label.empty()) {
                    ImGui::Separator();
                    float range[2] = {t.min, t.max};
                    if (ImGui::DragFloat2(tr("Range"), range, 0.01f)) t.min = std::min(range[0], range[1]), t.max = std::max(range[0], range[1]), changed = true;
                }
                ImGui::EndCombo();
            }
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            int q = static_cast<int>(t.quantize);
            if (audioui::combo("##q", q, kQuantize, 5)) t.quantize = static_cast<Quantize>(q), changed = true;
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            int k = static_cast<int>(t.kind);
            if (audioui::combo("##kind", k, kKinds, 3)) t.kind = static_cast<TransitionKind>(k), changed = true;
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(t.kind != TransitionKind::Crossfade);
            ImGui::SetNextItemWidth(-FLT_MIN);
            changed |= ImGui::DragFloat("##fade", &t.fade, 0.01f, 0.0f, 10.0f, "%.2f s");
            ImGui::EndDisabled();
            ImGui::TableNextColumn();
            if (ui::iconButton("remove", ui::Icon::Close, tr("Remove the transition"))) remove = static_cast<int>(i);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (remove >= 0) event_.transitions.erase(event_.transitions.begin() + remove), changed = true;
    if (ui::button(tr("+ Transition"))) {
        AudioTransition t;
        t.to = event_.sections.empty() ? event_.markers.front().name : event_.sections.back().name;
        event_.transitions.push_back(t);
        event_.assignIds();
        changed = true;
    }
    ui::hint(tr("A transition goes to its target at its quantization point (the next bar, ...). Without a condition, game code starts it with AudioInstance.TransitionTo."));
    if (changed) save(context);
}

// A new pattern of `beats` (no notes yet): its id.
std::string AudioDesigner::newPattern(float beats) {
    AudioPattern p;
    p.length = std::max(0.25f, beats);
    p.name = trf("Pattern {}", event_.patterns.size() + 1);
    event_.patterns.push_back(p);
    event_.assignIds();
    return event_.patterns.back().id;
}

// A new track played by the instrument plugin `plugin`, selected. False when there is no such plugin.
bool AudioDesigner::addInstrumentTrack(const std::string& plugin) {
    const PluginFactory* f = findPlugin(plugin);
    if (!f) return false;
    AudioTrack t;
    t.name = std::string(tr(f->info->name)) + " " + std::to_string(event_.tracks.size() + 1);
    t.instrument = audioui::newElement({}, *f->info);
    t.instrument.id = "inst";
    event_.tracks.push_back(t);
    selectOnly(static_cast<int>(event_.tracks.size()) - 1, -1);
    if (event_.tempo <= 0.0f) event_.tempo = 120.0f;  // notes count in beats
    return true;
}

// A clip on an instrument track: a bar of a new pattern from `start` on, selected (the Notes tab shows it).
void AudioDesigner::addNoteClip(int track, float start) {
    AudioClip in;
    in.start = start;
    in.pattern = newPattern(static_cast<float>(event_.meterBeats));
    const TempoMap map = event_.noteMap();
    in.length = static_cast<float>(map.timeOfBeat(map.beatAt(start) + event_.meterBeats) - start);
    std::vector<AudioClip>& clips = event_.tracks[static_cast<size_t>(track)].clips;
    clips.push_back(in);
    selectOnly(track, static_cast<int>(clips.size()) - 1);
}

// Where a new note clip goes when nobody pointed at a place: the bar of the playhead, or after the clips in its way.
float AudioDesigner::freeNoteClipStart(int track) const {
    const TempoMap map = event_.noteMap();
    double start = std::max(0.0, map.timeOfBar(std::floor(map.barAt(cursor_) + 1e-6)));
    const std::vector<AudioClip>& clips = event_.tracks[static_cast<size_t>(track)].clips;
    for (bool moved = true; moved;) {
        moved = false;
        const double end = map.timeOfBeat(map.beatAt(start) + std::max(1, event_.meterBeats));
        for (const AudioClip& c : clips) {
            const double clipEnd = c.start + instrumentLength(c);
            if (c.start < end - 1e-3 && clipEnd > start + 1e-3) start = clipEnd, moved = true;
        }
    }
    return static_cast<float>(start);
}

// The Notes tab without a note clip: a button that makes one (and its instrument track when the event has none), so
// writing notes never starts with looking for the right lane, or with a MIDI file.
void AudioDesigner::drawNoNoteClip(EditorContext& context, const std::function<void()>& midiMenu) {
    auto isInstrumentTrack = [&](int t) { return t >= 0 && t < static_cast<int>(event_.tracks.size()) && event_.tracks[static_cast<size_t>(t)].isInstrument(); };
    int target = isInstrumentTrack(track_) ? track_ : -1;  // the selected track, or the first with an instrument
    for (int t = 0; target < 0 && t < static_cast<int>(event_.tracks.size()); ++t)
        if (isInstrumentTrack(t)) target = t;
    const std::string instrument = audioui::defaultInstrument();
    const bool hasNotes = target >= 0 && !event_.tracks[static_cast<size_t>(target)].clips.empty();

    auto centeredButton = [](const char* label, ui::Icon icon, const char* tooltip) {
        const float w = ImGui::CalcTextSize(label).x + ImGui::GetFontSize() * (icon == ui::Icon::None ? 1.5f : 3.0f);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (ImGui::GetContentRegionAvail().x - w) * 0.5f));
        return ui::button(label, icon, tooltip, false, w);
    };
    if (instrument.empty()) {  // the package with them is off
        ui::emptyState(tr("No instruments"),
                       tr("Notes are played by an instrument (a synthesizer, a sampler). They come with the package Audio: Music (me.audio.music): enable it in the Package Manager."));
        if (centeredButton(tr("Open Package Manager"), ui::Icon::None, nullptr)) context.focusWindow("PackageManager");
        return;
    }
    ui::emptyState(tr("No note clip selected"), hasNotes ? tr("Click a note clip on the timeline to edit its notes, or make a new one.")
                                                         : tr("Make a note clip and draw its notes here, in a piano roll or as steps."));
    if (centeredButton(tr("New note clip"), ui::Icon::Plus,
                       target >= 0 ? trf("A bar on the track {}, at the playhead or after the clips there.", event_.tracks[static_cast<size_t>(target)].name).c_str()
                                   : tr("Adds an instrument track with a synthesizer and a bar for your notes. The Effects tab changes the instrument."))) {
        const double before = timelineEnd();
        if (target < 0 && addInstrumentTrack(instrument)) target = track_;
        if (target >= 0) {
            addNoteClip(target, freeNoteClipStart(target));
            if (timelineEnd() > before) fit_ = true;  // past the end of the event: show it
            save(context);
        }
        return;
    }
    if (centeredButton(tr("Import MIDI..."), ui::Icon::None, tr("Optional: new instrument tracks with the notes of a .mid file of Audio/"))) ImGui::OpenPopup("midiTracks");
    if (ImGui::BeginPopup("midiTracks")) {
        midiMenu();
        ImGui::EndPopup();
    }
}

// The clip gets a copy of its pattern (editing it no longer changes the clips that shared it).
void AudioDesigner::makeUnique(int track, int clip) {
    if (track < 0 || track >= static_cast<int>(event_.tracks.size())) return;
    AudioTrack& t = event_.tracks[static_cast<size_t>(track)];
    if (clip < 0 || clip >= static_cast<int>(t.clips.size())) return;
    const AudioPattern* p = event_.findPattern(t.clips[static_cast<size_t>(clip)].pattern);
    if (!p) return;
    AudioPattern copy = *p;
    copy.id.clear();
    copy.name = p->name + " " + tr("(copy)");
    event_.patterns.push_back(copy);
    event_.assignIds();
    t.clips[static_cast<size_t>(clip)].pattern = event_.patterns.back().id;
}

// The notes of the selected note clip's pattern: the piano roll or the step sequencer, and MIDI in and out.
void AudioDesigner::drawNotesPanel(EditorContext& context) {
    AudioEngine& engine = AudioEngine::instance();
    const float fs = ImGui::GetFontSize();
    AudioClip* clip = primary();
    auto midiMenu = [&](bool newTracks) {
        // MIDI files of the project (put a .mid anywhere in Audio/: import makes patterns of it)
        std::vector<fs::path> midis;
        std::error_code ec;
        const fs::path audio = context.project().audioDir();
        for (fs::recursive_directory_iterator it(audio, fs::directory_options::skip_permission_denied, ec), end; it != end && !ec; it.increment(ec)) {
            const std::string ext = pathToUtf8(it->path().extension());
            if (ext == ".mid" || ext == ".midi" || ext == ".MID") midis.push_back(it->path());
        }
        if (midis.empty()) ImGui::TextDisabled("%s", tr("No .mid files in Audio/ (put one there)."));
        for (const fs::path& m : midis)
            if (ImGui::MenuItem(pathToUtf8(m.lexically_relative(audio)).c_str())) importMidi(context, m, newTracks);
    };
    if (!clip || clip->pattern.empty()) {
        drawNoNoteClip(context, [&] { midiMenu(true); });
        return;
    }
    AudioPattern* pattern = nullptr;
    for (AudioPattern& p : event_.patterns)
        if (p.id == clip->pattern) pattern = &p;
    if (!pattern) {
        ImGui::TextColored(ui::colorVec(ui::Role::Bad), "%s", trf("The clip's pattern {} is missing.", clip->pattern).c_str());
        if (ui::button(tr("Give it a new pattern"))) {
            clip->pattern = newPattern(static_cast<float>(event_.meterBeats));
            save(context);
        }
        return;
    }
    if (notesPattern_ != pattern->id) {  // another pattern: fit its view again
        notesPattern_ = pattern->id;
        notesView_.fitted = false;
        notesView_.selected.clear();
    }
    bool changed = false;
    // the pattern: its name, who else plays it, MIDI
    ImGui::SetNextItemWidth(fs * 9);
    changed |= audioui::inputText("##patternName", pattern->name);
    int uses = 0;
    for (const AudioTrack& t : event_.tracks)
        for (const AudioClip& c : t.clips) uses += c.pattern == pattern->id ? 1 : 0;
    if (uses > 1) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", trf("played by {} clips: editing changes all of them", uses).c_str());
        ImGui::SameLine();
        if (ui::button(tr("Make unique"))) {
            makeUnique(track_, instrument_);
            changed = true;
        }
    }
    ImGui::SameLine();
    if (ui::button(tr("MIDI"), ui::Icon::None, tr("Import the notes of a .mid file of Audio/, or export this pattern"))) ImGui::OpenPopup("midi");
    if (ImGui::BeginPopup("midi")) {
        if (ImGui::BeginMenu(tr("Import into this pattern"))) {
            midiMenu(false);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(tr("New tracks from a MIDI file"))) {
            midiMenu(true);
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem(tr("Export this pattern as MIDI"))) {
            const fs::path file = audioui::uniqueFile(context.project().audioDir(), pattern->name.empty() ? std::string("Pattern") : pattern->name, ".mid");
            std::string error;
            if (writeMidi(file, *pattern, event_.tempo > 0.0f ? event_.tempo : 120.0f, event_.meterBeats, event_.meterNote, 0, &error))
                logInfo("{}", trf("Wrote {}", pathToUtf8(file.lexically_relative(context.project().root))));
            else
                logError("{}", error);
        }
        ImGui::EndPopup();
    }
    // where the preview's playhead is in the pattern
    audioui::NotesContext nctx;
    nctx.beatsPerBar = event_.meterBeats;
    if (preview_ && engine.playing(preview_)) {
        const TempoMap map = event_.noteMap();
        const double t = engine.timelinePosition(preview_);
        const float len = instrumentLength(*clip);
        if (t >= clip->start && t < clip->start + len) nctx.playhead = static_cast<float>(std::fmod(map.beatAt(t) - map.beatAt(clip->start), static_cast<double>(pattern->length)));
    }
    // a drum kit (the sampler): its keys and their sounds' names
    const AudioTrack& track = event_.tracks[static_cast<size_t>(track_)];
    if (track.instrument.state.is_object() && track.instrument.state.value("drumKit", false)) {
        std::map<int, std::string> names;
        if (auto it = track.instrument.state.find("zones"); it != track.instrument.state.end() && it->is_array())
            for (const auto& z : *it) {
                const int key = z.value("keyLow", 0);
                const AssetId sound = AssetDatabase::idFromString(z.value("sound", std::string()));
                if (const AssetInfo* info = context.assets().find(sound)) names[key] = pathToUtf8(info->path.stem());
                nctx.stepKeys.push_back(key);
            }
        std::sort(nctx.stepKeys.begin(), nctx.stepKeys.end(), std::greater<int>());
        nctx.stepKeys.erase(std::unique(nctx.stepKeys.begin(), nctx.stepKeys.end()), nctx.stepKeys.end());
        nctx.keyName = [names](int key) {
            auto it = names.find(key);
            return it != names.end() ? it->second : std::string();
        };
    }
    changed |= audioui::notesEditor(*pattern, notesView_, nctx);
    if (changed) save(context);
}

// A .mid file of the project: into the selected clip's pattern (its first track with notes), or as new instrument
// tracks (one per MIDI track, a synthesizer each, drums with the sampler as a drum kit), with the file's tempo when
// the event has none.
void AudioDesigner::importMidi(EditorContext& context, const fs::path& file, bool newTracks) {
    MidiSong song;
    std::string error;
    if (!readMidi(file, song, &error)) {
        logError("{}", trf("{}: {}", pathToUtf8(file.filename()), error));
        return;
    }
    if (song.tracks.empty()) {
        logWarn("{}", trf("{} has no notes.", pathToUtf8(file.filename())));
        return;
    }
    if (event_.tempo <= 0.0f) {
        event_.tempo = song.tempo;
        event_.meterBeats = song.meterBeats;
        event_.meterNote = song.meterNote;
    }
    const float bars = std::max(1.0f, std::ceil(song.length / std::max(1, event_.meterBeats)));
    const float beats = bars * static_cast<float>(event_.meterBeats);
    if (!newTracks) {
        AudioClip* clip = primary();
        if (!clip || clip->pattern.empty()) return;
        for (AudioPattern& p : event_.patterns)
            if (p.id == clip->pattern) {
                p.notes = song.tracks.front().notes;
                p.length = beats;
            }
        notesView_.fitted = false;
        save(context);
        return;
    }
    const TempoMap map = event_.noteMap();
    for (const MidiTrack& mt : song.tracks) {
        AudioTrack t;
        t.name = mt.name;
        const char* plugin = mt.drums() && findPlugin("me.sampler") ? "me.sampler" : "me.synth";
        if (const PluginFactory* f = findPlugin(plugin)) {
            t.instrument = audioui::newElement({}, *f->info);
            if (std::string(plugin) == "me.sampler") t.instrument.state = nlohmann::json{{"drumKit", true}, {"zones", nlohmann::json::array()}};
        } else {
            t.instrument.plugin = plugin;  // the package is off: kept, shown as missing
        }
        t.instrument.id = "inst";
        AudioPattern p;
        p.name = mt.name;
        p.length = beats;
        p.notes = mt.notes;
        event_.patterns.push_back(p);
        event_.assignIds();
        AudioClip c;
        c.start = 0.0f;
        c.pattern = event_.patterns.back().id;
        c.length = static_cast<float>(map.timeOfBeat(beats));
        t.clips.push_back(c);
        event_.tracks.push_back(t);
    }
    event_.assignIds();
    logInfo("{}", trf("{}: {} tracks, {:.0f} bpm", pathToUtf8(file.filename()), song.tracks.size(), song.tempo));
    save(context);
}

// The event's modulations: the list and the editor of the selected one (ModulationUi.h).
void AudioDesigner::drawModulationPanel(EditorContext& context) {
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
    if (audioui::modulationPanel(event_, modSelected_, ctx)) save(context);
}

// The chain of the selected track (or of another one, or of the event: the sum of the tracks) as a rack of
// devices, and the track's sends to buses of the mixer.
void AudioDesigner::drawEffectsPanel(EditorContext& context) {
    const float fs = ImGui::GetFontSize();
    int target = effectsTarget_ == -2 ? (track_ >= 0 ? track_ : -1) : effectsTarget_;
    if (target >= static_cast<int>(event_.tracks.size())) target = -1;
    auto label = [&](int t) {
        return t < 0 ? std::string(tr("Event (after all tracks)")) : trf("Track: {}", event_.tracks[static_cast<size_t>(t)].name);
    };
    ImGui::SetNextItemWidth(fs * 14);
    if (ImGui::BeginCombo("##effectsOf", label(target).c_str())) {
        ::me::editor::UndoService::Ignore view;
        if (ImGui::Selectable(tr("The selected track"), effectsTarget_ == -2)) effectsTarget_ = -2;
        if (ImGui::Selectable(label(-1).c_str(), effectsTarget_ == -1)) effectsTarget_ = -1;
        for (int t = 0; t < static_cast<int>(event_.tracks.size()); ++t)
            if (ImGui::Selectable(label(t).c_str(), effectsTarget_ == t)) effectsTarget_ = t;
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", target < 0 ? tr("Effects on the sum of the tracks. A 3D event ends with its spatializer; add it here to put effects after it.")
                                         : tr("Effects on this track's sound, after its volume."));
    audioui::ChainContext ctx;
    ctx.allowSpatial = target < 0;
    ctx.sounds = audioui::soundChoices(context);
    ctx.audioDir = context.project().audioDir();
    ctx.soundOf = [&context](const fs::path& file) -> uint64_t {
        context.refreshAssets();
        const AssetInfo* info = context.assets().findByPath(file);
        return info ? info->id : 0;
    };
    {
        AudioEngine& engine = AudioEngine::instance();
        if (const uint32_t rate = engine.stats().sampleRate) ctx.sampleRate = static_cast<float>(rate);
        // the effects' live numbers (gain reduction, spectrum, loudness) while the preview plays
        if (preview_ && engine.playing(preview_)) {
            const audio::InstanceId id = preview_;
            ctx.readout = [id, target](const std::string& element, int index) { return AudioEngine::instance().readout(id, target, element, index); };
        }
    }
    for (const std::string& bus : audioui::busNames(context)) {
        ctx.sidechainValues.push_back(bus);
        ctx.sidechainLabels.push_back(bus);
    }
    bool changed = false;
    ImGui::SameLine();
    changed |= audioui::chainPresets(context, target < 0 ? event_.chain : event_.tracks[static_cast<size_t>(target)].chain);
    if (target < 0) {
        changed |= audioui::chainRack("eventChain", event_.chain, ctx);
    } else {
        AudioTrack& track = event_.tracks[static_cast<size_t>(target)];
        if (track.isInstrument()) {  // the instrument, then its effects
            if (ImGui::BeginChild("instrumentDevice", ImVec2(0, ImGui::GetContentRegionAvail().y * 0.5f), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY)) {
                changed |= audioui::instrumentPresets(context, track.instrument);
                changed |= audioui::instrumentDevice(track.instrument, ctx);
            }
            ImGui::EndChild();
        }
        const float sendsW = fs * 15;
        if (ImGui::BeginChild("trackChain", ImVec2(std::max(fs * 10, ImGui::GetContentRegionAvail().x - sendsW), 0))) changed |= audioui::chainRack("trackChain", track.chain, ctx);
        ImGui::EndChild();
        ImGui::SameLine();
        if (ImGui::BeginChild("sends", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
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
                level.min = -60.0f;
                level.max = 6.0f;
                level.defaultValue = 0.0f;
                level.scale = ui::ValueScale::Decibel;
                level.unit = "dB";
                if (ui::valueSlider("##level", &send.levelDb, level, std::max(fs * 4, ImGui::GetContentRegionAvail().x - fs * 1.8f))) changed = true;
                ImGui::SameLine();
                if (ui::iconButton("remove", ui::Icon::Close, tr("Remove the send"))) remove = s;
                ImGui::PopID();
            }
            if (remove >= 0) {
                track.sends.erase(track.sends.begin() + remove);
                changed = true;
            }
            if (ui::button(tr("+ Send"), ui::Icon::None, tr("Send this track to a bus (make one in the Audio Mixer, e.g. \"Reverb\")"))) ImGui::OpenPopup("addSend");
            if (ImGui::BeginPopup("addSend")) {
                bool any = false;
                for (const std::string& b : buses) {
                    if (b == "Master") continue;
                    any = true;
                    if (ImGui::MenuItem(b.c_str())) {
                        track.sends.push_back({b, -12.0f});
                        changed = true;
                    }
                }
                if (!any) ImGui::TextDisabled("%s", tr("No bus to send to (make one, e.g. \"Reverb\")."));
                ImGui::EndPopup();
            }
        }
        ImGui::EndChild();
    }
    if (changed) save(context);
}

// ------------------------------------------------------------------------------------ clip edits

double AudioDesigner::frameTime(double t) const {
    const AudioStats st = AudioEngine::instance().stats();
    const double rate = st.sampleRate ? st.sampleRate : 48000.0;
    return std::round(t * rate) / rate;
}

float AudioDesigner::contentLength(const AudioClip& in) const {
    AudioEngine& engine = AudioEngine::instance();
    if (in.event) {  // a nested event: its timeline (with its longest sound)
        const auto nested = engine.event(in.event);
        if (!nested) return 0.0f;
        float longest = 0.0f;
        for (AssetId sound : nested->allSounds()) longest = std::max(longest, engine.soundLength(sound));
        return nested->timelineLength(longest);
    }
    return in.sounds.empty() ? 0.0f : engine.soundLength(in.sounds.front().source);
}

// Cuts a clip in two at `at` (on the frame grid): the first part keeps its fade in, the second its fade out, and
// the second begins in the sound exactly where the first stops, so together they play what the clip played.
bool AudioDesigner::splitClip(int track, int clip, double at) {
    if (track < 0 || track >= static_cast<int>(event_.tracks.size())) return false;
    auto& clips = event_.tracks[static_cast<size_t>(track)].clips;
    if (clip < 0 || clip >= static_cast<int>(clips.size())) return false;
    AudioClip& a = clips[static_cast<size_t>(clip)];
    const float len = instrumentLength(a);
    at = frameTime(at);
    if (at <= a.start + 0.005 || at >= a.start + len - 0.005) return false;
    const float first = static_cast<float>(at - a.start);
    AudioClip b = a;
    b.id.clear();
    b.start = static_cast<float>(at);
    b.offset = a.offset + first * semitonesToPitch(a.pitchSemitones);
    if (a.loop) {
        const float content = contentLength(a);
        if (content > 0.0f) b.offset = std::fmod(b.offset, content);
    }
    b.length = a.length > 0.0f ? a.length - first : (a.loop ? 0.0f : 0.0f);
    b.fadeIn = 0.0f;
    a.length = first;
    a.fadeOut = 0.0f;
    clips.insert(clips.begin() + clip + 1, std::move(b));
    // the selection's indexes on this track after the new clip move up by one
    std::set<Clip> moved;
    for (const Clip& c : selection_) moved.insert(c.first == track && c.second > clip ? Clip{c.first, c.second + 1} : c);
    selection_ = moved;
    selection_.insert({track, clip + 1});
    return true;
}

// S: the selected clips the playhead is inside are cut there; with nothing selected, every clip under the playhead.
void AudioDesigner::splitAtPlayhead() {
    std::vector<Clip> targets;
    for (size_t t = 0; t < event_.tracks.size(); ++t)
        for (size_t i = 0; i < event_.tracks[t].clips.size(); ++i) {
            const AudioClip& c = event_.tracks[t].clips[i];
            if (cursor_ <= c.start || cursor_ >= c.start + instrumentLength(c)) continue;
            if (!selection_.empty() && !selected(static_cast<int>(t), static_cast<int>(i))) continue;
            targets.push_back({static_cast<int>(t), static_cast<int>(i)});
        }
    // from the back, so earlier indexes stay valid
    for (auto it = targets.rbegin(); it != targets.rend(); ++it) splitClip(it->first, it->second, cursor_);
}

// Ctrl+J: two selected clips on one track that follow each other in the sound and on the timeline become one.
bool AudioDesigner::joinSelection() {
    if (selection_.size() != 2) return false;
    Clip a = *selection_.begin(), b = *std::next(selection_.begin());
    if (a.first != b.first) return false;
    auto& clips = event_.tracks[static_cast<size_t>(a.first)].clips;
    if (clips[static_cast<size_t>(b.second)].start < clips[static_cast<size_t>(a.second)].start) std::swap(a, b);
    AudioClip& x = clips[static_cast<size_t>(a.second)];
    const AudioClip& y = clips[static_cast<size_t>(b.second)];
    const float ratio = semitonesToPitch(x.pitchSemitones);
    const bool sameSound = x.sounds.size() == y.sounds.size() && !x.sounds.empty() && x.sounds.front().source == y.sounds.front().source;
    const float xLen = instrumentLength(x);
    const bool follows = std::fabs(x.start + xLen - y.start) < 0.002f && std::fabs(x.offset + xLen * ratio - y.offset) < 0.002f;
    if (!sameSound || !follows || x.reverse != y.reverse || x.pitchSemitones != y.pitchSemitones || x.loop != y.loop) {
        logWarn("{}", tr("Join: the two clips must be the same sound, one right after the other (as a cut leaves them)."));
        return false;
    }
    x.length = y.length > 0.0f ? xLen + y.length : 0.0f;
    x.fadeOut = y.fadeOut;
    x.fadeOutCurve = y.fadeOutCurve;
    clips.erase(clips.begin() + b.second);
    selectOnly(a.first, a.second);
    return true;
}

// The clip's gain so that the part of its sound it plays peaks at -1 dBFS, or is -16 LUFS loud.
void AudioDesigner::normalizeSelection(EditorContext& context, bool loudness) {
    for (const Clip& c : selection_) {
        AudioClip& in = event_.tracks[static_cast<size_t>(c.first)].clips[static_cast<size_t>(c.second)];
        if (in.sounds.empty()) continue;
        const AssetInfo* info = context.assets().find(in.sounds.front().source);
        if (!info) continue;
        const auto sound = decodeSoundFile(info->path, 0);
        if (!sound || sound->frames == 0) continue;
        const double rate = sound->sampleRate;
        uint64_t first = std::min<uint64_t>(sound->frames - 1, static_cast<uint64_t>(in.offset * rate));
        uint64_t count = static_cast<uint64_t>(instrumentLength(in) * semitonesToPitch(in.pitchSemitones) * rate);
        if (in.reverse) first = sound->frames - std::min(sound->frames, first + count);  // the same samples, from the other end
        count = std::max<uint64_t>(1, std::min(count, sound->frames - first));
        const Loudness l = measureLoudness(sound->samples.data() + first * sound->channels, count, sound->channels, sound->sampleRate);
        if (loudness && l.integrated > -70.0f) in.volumeDb = std::clamp(-16.0f - l.integrated, -60.0f, 24.0f);
        else if (!loudness && l.samplePeakDb > -120.0f) in.volumeDb = std::clamp(-1.0f - l.samplePeakDb, -60.0f, 24.0f);
        logInfo("{}", trf("Normalized {}: {:+.1f} dB (peak {:.1f} dBFS, {:.1f} LUFS)", pathToUtf8(info->path.stem()), in.volumeDb, l.samplePeakDb, l.integrated));
    }
}

// The event (or the selected clip alone) rendered offline to Audio/Sources/<name> render.wav, 24-bit.
void AudioDesigner::renderToFile(EditorContext& context, bool clipOnly) {
    AudioEventDesc d = event_;
    std::string stem = pathToUtf8(path_.stem());
    if (clipOnly) {
        const AudioClip* in = primary();
        if (!in) return;
        AudioTrack track = event_.tracks[static_cast<size_t>(track_)];
        track.clips = {*in};
        track.clips[0].start = 0.0f;
        track.mute = false;
        track.automation.clear();
        d.tracks = {track};
        d.loopRegion = false;
        d.fadeIn = 0.0f;
        std::string name = in->name;
        if (name.empty() && !in->sounds.empty())
            if (const AssetInfo* s = context.assets().find(in->sounds.front().source)) name = pathToUtf8(s->path.stem());
        stem = name.empty() ? stem + " clip" : name + " clip";
    }
    d.spatial = false;  // as heard in front of the listener
    d.cooldown = 0.0f;
    RenderOptions options;
    options.maxSeconds = 600.0f;
    options.tailSeconds = 0.5f;
    for (const auto& [name, value] : previewParams_) options.parameters.emplace_back(name, value);
    RenderResult result;
    std::string error;
    if (!renderEvent(d, options, result, &error)) {
        logError("{}", trf("Render: {}", error));
        return;
    }
    const fs::path file = audioui::uniqueFile(context.project().audioDir() / "Sources", stem + " render", ".wav");
    if (!writeWavFile(file, result.samples.data(), result.frames, 2, result.sampleRate, 24, &error)) {
        logError("{}", trf("Render: {}", error));
        return;
    }
    context.refreshAssets();
    logInfo("{}", trf("Rendered {}: {:.2f} s, {:.1f} LUFS, true peak {:.1f} dBTP", pathToUtf8(file.filename()), static_cast<double>(result.frames) / result.sampleRate,
                      result.loudness.integrated, result.loudness.truePeakDb));
}

void AudioDesigner::playClip(EditorContext& context, int track, int clip) {
    if (track < 0 || track >= static_cast<int>(event_.tracks.size())) return;
    const auto& clips = event_.tracks[static_cast<size_t>(track)].clips;
    if (clip < 0 || clip >= static_cast<int>(clips.size())) return;
    stopPreview();
    auto d = std::make_shared<AudioEventDesc>(event_);
    AudioTrack t = event_.tracks[static_cast<size_t>(track)];
    t.clips = {clips[static_cast<size_t>(clip)]};
    t.clips[0].start = 0.0f;
    t.mute = false;
    d->tracks = {t};
    d->loopRegion = false;
    d->spatial = false;
    PlayParams p;
    p.owner = this;
    for (const auto& [name, value] : previewParams_) p.parameters.emplace_back(name, value);
    preview_ = AudioEngine::instance().play(asset_, d, p);
    (void)context;
}

void AudioDesigner::drawShortcuts() {
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 30, 0), ImGuiCond_Appearing);
    if (!ImGui::Begin(tr("Audio Designer: keys and mouse"), &shortcutsOpen_, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }
    struct Row {
        const char* keys;
        const char* what;
    };
    static const Row kRows[] = {
        {"Space", TR_NOOP("Play / stop from the playhead")},
        {"Home", TR_NOOP("Playhead to the start")},
        {"F", TR_NOOP("Fit the whole event")},
        {"Ctrl + wheel", TR_NOOP("Zoom at the cursor")},
        {TR_NOOP("Middle button drag"), TR_NOOP("Pan")},
        {"V / K", TR_NOOP("Select tool / knife")},
        {"S", TR_NOOP("Cut at the playhead (the selected clips, or all under it)")},
        {"Ctrl+J", TR_NOOP("Join two clips that follow each other")},
        {"Ctrl+C / Ctrl+V / Ctrl+D", TR_NOOP("Copy / paste at the playhead / duplicate")},
        {"Ctrl+A / Del", TR_NOOP("Select all / delete")},
        {"Ctrl+Z / Ctrl+Y / Ctrl+S", TR_NOOP("Undo / redo / save")},
        {TR_NOOP("Drag a clip"), TR_NOOP("Move it (to another track too); Shift: without snapping")},
        {TR_NOOP("Drag its left edge"), TR_NOOP("Trim it: the content stays where it is")},
        {TR_NOOP("Drag its right edge"), TR_NOOP("Its length; past the end of its sound it loops")},
        {TR_NOOP("Alt + drag a clip"), TR_NOOP("Slip its content inside it")},
        {TR_NOOP("Drag the bar at its top"), TR_NOOP("Its gain (double-click: 0 dB)")},
        {TR_NOOP("Drag a corner handle"), TR_NOOP("Its fade in / out (right-click the clip for the curve)")},
        {TR_NOOP("Double-click empty space"), TR_NOOP("A new clip")},
        {TR_NOOP("Drop a sound on a track"), TR_NOOP("A new clip with it")},
        {TR_NOOP("Knobs and sliders"), TR_NOOP("Drag, Shift: finer, wheel, double-click: default, Ctrl+click: type")},
    };
    if (ImGui::BeginTable("keys", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV)) {
        for (const Row& r : kRows) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(tr(r.keys));
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", tr(r.what));
        }
        ImGui::EndTable();
    }
    ImGui::End();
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
        AudioClip& in = event_.simpleInstrument();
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
        for (const AudioTrack& t : event_.tracks) clips += t.clips.size();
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
