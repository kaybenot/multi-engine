#pragma once
// The Audio Designer window: the editor's sound designer.
//
// The layout (docs/design/audio-workstation.md, section 10):
//
//   toolbar   transport (Space, Home), the playhead's time, snapping and its step, the tools (select, knife),
//             fit, the loop region, the 3D preview, rendering to a file, the list of shortcuts, save
//   left      the browser: Events (folders, search, a play button on every event, a mark on events with a
//             problem; "Find uses") and Sounds (Audio/Sources: one click hears it, drag it onto a track)
//   middle    the parameters of the event (sliders that drive the preview) and the arrangement
//   right     the inspector of what is selected: the clip, its track, the event
//
// Everything deeper is a window of its own, as many at once as one likes (docs/design/audio-graphs.md):
//
//   double-click notes       the piano roll, the instrument and a keyboard to play and record with
//   double-click a sound     the sound (trim, fades) and the graph of effects it alone goes through
//   double-click an event    the nested event
//   double-click empty space a list of what to put there: a sound, notes, a generated sound, another event
//   FX on a track            the graph of the whole track; Event effects in the toolbar: of the whole event
//
// The arrangement (me/editor/Timeline.h: Ctrl + wheel zooms at the cursor, the middle button pans, F fits): click
// or drag in the ruler to move the playhead (while it plays the sound follows); tracks with clips that show their
// sound's shape. A clip: drag it to move it (to another track too), its left edge to trim it (the content stays
// where it is), its right edge for its length (past the end of its sound it loops), Alt + drag to slip its content,
// the bar at its top middle for its gain, the handles at its top corners for its fades; the knife (K, or S at the
// playhead) cuts it in two. Drag over empty space to select several, Ctrl / Shift + click to add; Ctrl+C / Ctrl+V /
// Ctrl+D copy, paste at the playhead, duplicate; Ctrl+J joins two clips that follow each other; the context menu
// reverses, normalizes, picks fade curves and renders a clip to a new file. Clips snap to the grid and to each
// other's edges (Shift: freely). A track's header: mute, solo (for listening: not saved), automation (a lane
// under the track), volume and a meter of the preview.
//
// Changes are kept until saved (Ctrl+S; undo / redo, the unsaved marker and the question before they are lost
// come from AssetDocument); previews play what is on screen. The Inspector's view of an audio event
// (drawInspector) edits this same document: there is one place an event is written from.
#include <array>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ChainGraphUi.h"
#include "KeyboardUi.h"
#include "LiveKeys.h"
#include "NotesUi.h"
#include "Waveforms.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/AudioEvent.h"
#include "me/audio/Loudness.h"
#include "me/editor/AssetDocument.h"
#include "me/editor/Timeline.h"

namespace me::editor {
class EditorContext;

class AudioDesigner {
public:
    AudioDesigner();
    // The window (title with the unsaved marker); `open` = false asks before closing with unsaved changes.
    void drawWindow(EditorContext& context, bool& open, bool focus);
    // Opens an event (the window is shown by the caller); asks first when the current one has unsaved changes.
    void open(EditorContext& context, const std::filesystem::path& file);
    // The open event changed on disk (another tool wrote it): reload unless it is being edited here.
    void reloadIfChanged(EditorContext& context, const std::filesystem::path& file);
    // The project's files changed: shapes of sounds and the lists of uses are made again when asked for.
    void filesChanged();
    const std::filesystem::path& file() const { return path_; }
    void stopPreview();
    // The Inspector's view of an event: preview, a summary, its sounds when it is a simple event, and its macros,
    // edited in this document. `openWindow` shows the Audio Designer. True when it drew the inspector.
    bool drawInspector(EditorContext& context, const AssetInfo& info, const std::function<void()>& openWindow);
    WaveformCache& waveforms() { return waves_; }
    // Opens a .soundgraph file in the Sound Graph window (the package's editor sets it).
    std::function<void(const std::filesystem::path& file)> openSoundGraph;
    // The window is not shown: nothing of it sounds.
    void silence();

private:
    using Clip = std::pair<int, int>;  // track, instrument

    void drawBrowser(EditorContext& context);
    void drawEventList(EditorContext& context);
    void drawSoundList(EditorContext& context);
    void drawTransport(EditorContext& context);
    void drawInspectorPanel(EditorContext& context);
    void drawClipEditor(EditorContext& context, audio::AudioClip* clip);
    void drawModulationPanel(EditorContext& context);
    std::shared_ptr<audio::AudioEventDesc> previewDesc() const;  // what the preview plays (solo mutes the other tracks)
    void drawShortcuts();
    // export: the event, a range of it, a track or every track apart (stems) to files, with their loudness
    void drawExport(EditorContext& context);
    void exportAudio(EditorContext& context);
    // freezing: a track plays from its render (Library/AudioFreeze) while nothing it depends on changes
    void freeze(EditorContext& context, int track);
    void unfreeze(int track);
    // The render of a frozen track that is up to date (empty: none; it plays live), and its latency in frames.
    std::filesystem::path frozenRender(int track, uint32_t* latency = nullptr) const;
    void newEvent(EditorContext& context, int kind);
    // clip edits
    bool splitClip(int track, int clip, double at);  // false when `at` is not inside it
    void splitAtPlayhead();
    bool joinSelection();
    void normalizeSelection(EditorContext& context, bool loudness);
    void renderToFile(EditorContext& context, bool clipOnly);
    void playClip(EditorContext& context, int track, int clip);
    double frameTime(double t) const;  // `t` on the engine's frame grid
    float contentLength(const audio::AudioClip& in) const;  // seconds of its sound (0: unknown)
    void drawParameters(EditorContext& context);
    void drawTimeline(EditorContext& context);
    void drawTrackRow(EditorContext& context, int track, ImVec2 origin, float headerWidth, float laneWidth, bool& changed);
    void drawAutomationLane(EditorContext& context, int track, ImVec2 origin, float headerWidth, float laneWidth, bool& changed);
    void drawPreviewPad();
    void draw(EditorContext& context);
    void load(EditorContext& context, const std::filesystem::path& file);
    void play(EditorContext& context, double from);
    void togglePlay(EditorContext& context);
    void save(EditorContext& context);  // marks an edit (the file is written by Ctrl+S)
    float instrumentLength(const audio::AudioClip& in) const;
    float timelineEnd() const;
    Vec3 previewPosition() const;

    // selection
    bool selected(int track, int instrument) const { return selection_.count({track, instrument}) != 0; }
    void selectOnly(int track, int instrument);
    audio::AudioClip* primary();
    void fixSelection();
    void deleteSelection();
    void copySelection();
    void paste(double at, int track);
    void duplicateSelection();
    void moveSelectionToTracks(int delta);
    std::vector<double> snapEdges() const;
    // problems of an event of the browser ("" = none), remembered until the files change
    const std::string& problemsOf(EditorContext& context, const AssetInfo& info);
    void findUses(EditorContext& context, const AssetInfo& info);

    std::filesystem::path path_;
    std::filesystem::path openNested_;  // a nested event to open at the next draw (the inspector's Open)
    AssetDocument doc_;
    AssetId asset_ = 0;
    audio::AudioEventDesc event_;
    bool loaded_ = false;
    std::string error_;
    std::string filter_;
    // selection: the clips, and the one that was clicked last (what the details show)
    std::set<Clip> selection_;
    int track_ = -1;
    int instrument_ = -1;
    std::map<int, int> curve_;         // per track: the automation curve shown
    std::set<int> automationOpen_;     // tracks whose automation lane is open
    std::set<int> solo_;               // tracks soloed for the preview (not saved)
    // view
    TimelineView view_;
    bool fit_ = true;        // fit the event into the window at the next frame
    double cursor_ = 0.0;    // the playhead while nothing plays
    // tools
    enum class Tool { Select, Knife };
    Tool tool_ = Tool::Select;
    int browserTab_ = 0;  // events, sounds
    std::string soundFilter_;
    bool shortcutsOpen_ = false;
    struct ExportSettings {
        int range = 0;   // the whole event, the loop region, a section, from .. to
        int section = 0;
        float from = 0.0f, to = 10.0f;
        int tracks = 0;  // the mix, the selected track, every track apart (stems)
        int format = 1;  // WAV 16-bit, 24-bit, 32-bit float, Ogg Vorbis
        float quality = 0.6f;
        float tail = 1.0f;     // seconds after the end (reverbs ring out)
        bool toSources = false;  // into Audio/Sources (sounds of the project) instead of Exports/
    };
    ExportSettings export_;
    bool exportOpen_ = false;
    struct Exported {
        std::string name;
        float seconds = 0.0f;
        audio::Loudness loudness;
    };
    std::vector<Exported> exported_;
    std::filesystem::path exportedDir_;
    std::filesystem::path freezeDir_;  // Library/AudioFreeze
    // frozen renders found for the event's tracks (by track id): what the hash was, and when it was looked at
    struct FrozenLook {
        double at = -1.0;
        std::filesystem::path file;
        uint32_t latency = 0;
    };
    mutable std::map<std::string, FrozenLook> frozenLooks_;
    // meters of the preview's tracks: peak per channel, falling back
    std::vector<std::array<float, 2>> trackPeaks_;
    double meterTime_ = 0.0;
    // drag on the timeline (and in the clip editor)
    enum class Drag { None, Move, Resize, TrimLeft, Slip, Gain, FadeIn, FadeOut, LoopStart, LoopEnd, LoopMove, Scrub };
    Drag drag_ = Drag::None;
    double dragOffset_ = 0.0;
    double grabTime_ = 0.0;
    int grabTrack_ = 0;
    bool moved_ = false;
    struct Origin {
        Clip clip;
        float start;
        float offset = 0.0f, length = 0.0f, volumeDb = 0.0f;
    };
    float grabY_ = 0.0f;
    std::vector<Origin> origins_;
    BoxSelect box_;
    std::set<Clip> boxBase_;  // what was selected when the box began (Ctrl: kept)
    struct ClipRect {
        Clip clip;
        ImVec2 min, max;
    };
    std::vector<ClipRect> clipRects_;                   // this frame
    std::vector<std::pair<float, float>> rows_, rowsLast_;  // y ranges of the tracks' lanes
    double menuTime_ = 0.0;
    // preview
    audio::InstanceId preview_ = 0;
    bool preview3d_ = false;
    float previewAngle_ = 60.0f, previewDistance_ = 3.0f;
    std::map<std::string, float> previewParams_;
    std::string newParameter_;
    int modSelected_ = -1;  // the Modulation window's selected modulation
    // music
    audio::TempoMap tempoMap_;  // the event's, this frame
    bool metronome_ = false, countIn_ = false;
    int laneDrag_ = -1;         // the marker or section being dragged in the arrangement lane
    int laneDragKind_ = 0;      // 1 marker, 2 section start, 3 section end, 4 whole section
    double laneDragOffset_ = 0.0;
    int laneMenuMarker_ = -1, laneMenuSection_ = -1;
    double laneMenuTime_ = 0.0;
    void drawArrangementLane(ImVec2 min, ImVec2 max, bool& changed);
    // instruments and notes
    // `into`: a pattern whose notes are replaced; empty: new tracks
    void importMidi(EditorContext& context, const std::filesystem::path& file, const std::string& into);
    std::string newPattern(float beats);
    void makeUnique(int track, int clip);
    void drawTransitionsPanel(EditorContext& context);
    // the windows of clips, tracks and the event (AudioDesignerWindows.cpp)
    enum class Panel { Notes, Clip, Track, Event, Instrument, Modulation, Transitions };
    struct PanelWindow {
        Panel kind = Panel::Event;
        std::string track, clip;  // ids
        bool open = true, focus = true;
        audioui::ChainGraphView graph;
        // notes and the keyboard
        audioui::NotesView notes;
        std::string pattern;  // whose notes the view was fitted to
        audioui::KeyboardView keyboard;
        audioui::LiveKeys keys;
        uint64_t keysRevision = 0;
        bool device = true;  // the instrument's knobs are shown next to the notes
        bool recording = false, quantize = true;
        struct Held {
            double at = 0.0;   // when it was pressed (seconds)
            float beat = 0.0f;  // in the pattern
            int velocity = 100;
        };
        std::map<int, Held> held;  // keys being recorded
    };
    void openPanel(Panel kind, int track = -1, int clip = -1);
    void openClip(EditorContext& context, int track, int clip);
    void drawPanels(EditorContext& context);
    void drawNotesWindow(EditorContext& context, PanelWindow& w, int track, int clip);
    void drawClipWindow(EditorContext& context, PanelWindow& w, int track, int clip);
    void drawTrackWindow(EditorContext& context, PanelWindow& w, int track);
    void drawEventWindow(EditorContext& context, PanelWindow& w);
    void drawInstrumentWindow(EditorContext& context, PanelWindow& w, int track);
    void drawKeys(EditorContext& context, PanelWindow& w, int track, int clip, float height, const std::vector<int>& sounding, const std::function<std::string(int)>& name);
    void record(EditorContext& context, PanelWindow& w, int track, int clip, const audioui::KeyPress& press);
    bool drawSends(EditorContext& context, audio::AudioTrack& track);
    bool drawAddMenu(EditorContext& context, bool opened);
    int addNotes(int track, double at, const audio::EffectElement& instrument);  // the clip
    void addNotesTrack(EditorContext& context);  // a synthesizer, a bar of notes and their window
    std::string instrumentName(EditorContext& context, const audio::EffectElement& instrument) const;
    // What can be an instrument (inside an open menu): plugins, and sound graphs of the project. True: chosen.
    bool instrumentChoices(EditorContext& context, audio::EffectElement& instrument);
    bool instrumentPicker(EditorContext& context, const char* id, audio::EffectElement& instrument, float width);
    audioui::ChainContext chainContext(EditorContext& context, int strip);
    audioui::ModulationContext modulationContext(EditorContext& context) const;
    static void playSoundAlone(void* self, AssetId sound);
    std::vector<std::unique_ptr<PanelWindow>> panels_;
    uint64_t revision_ = 1;                       // of event_: grows with every edit
    float recordFrom_ = 0.0f, recordTo_ = 0.0f;  // seconds the preview goes round while notes are recorded
    bool addOpen_ = false;                        // opens the list of what to add at menuTime_ on addTrack_ (-1: a new track)
    int addTrack_ = -1;
    std::string addFilter_;
    WaveformCache waves_;
    // browser
    std::map<AssetId, std::string> problems_;
    AssetId usesOf_ = 0;
    std::vector<std::string> uses_;
    bool usesOpen_ = false;
};

}  // namespace me::editor
