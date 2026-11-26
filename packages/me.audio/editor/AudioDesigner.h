#pragma once
// The Audio Designer window: the editor's sound designer.
//
// Left: the events of Audio/Events (folders, search, a play button on every event, a mark on events with a
// problem: a missing sound file, a bus that is not in the mixer; "Find uses" lists the scenes and prefabs that
// name an event).
//
// Right: the open event.
//   - transport: play from the playhead (Space), stop, release the loop, the 3D preview pad;
//   - parameters: sliders that drive the preview;
//   - the timeline (me/editor/Timeline.h: Ctrl + wheel zooms at the cursor, the middle button pans, F fits):
//     click or drag in the ruler to move the playhead (while it plays the sound follows); tracks with clips
//     (the instruments) that show their sound's shape; drag a clip to move it (to another track too), its right
//     edge for its length, the handles at its top corners for its fades; drag over empty space to select
//     several, Ctrl / Shift + click to add; Ctrl+C / Ctrl+V / Ctrl+D copy, paste at the playhead, duplicate;
//     clips snap to the grid and to each other's edges (Shift: freely); the loop region on the ruler;
//   - a track's header: mute, solo (for listening: not saved), volume, and its automation as a lane under it;
//   - below: the selected clip, the selected track, the event's macros.
//
// Changes are kept until saved (Ctrl+S; undo / redo, the unsaved marker and the question before they are lost
// come from AssetDocument); previews play what is on screen. The Inspector's view of an audio event
// (drawInspector) edits this same document: there is one place an event is written from.
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Waveforms.h"
#include "me/audio/AudioEngine.h"
#include "me/audio/AudioEvent.h"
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

private:
    using Clip = std::pair<int, int>;  // track, instrument

    void drawBrowser(EditorContext& context);
    void drawTransport(EditorContext& context);
    void drawParameters(EditorContext& context);
    void drawTimeline(EditorContext& context);
    void drawTrackRow(EditorContext& context, int track, ImVec2 origin, float headerWidth, float laneWidth, bool& changed);
    void drawAutomationLane(EditorContext& context, int track, ImVec2 origin, float headerWidth, float laneWidth, bool& changed);
    void drawDetails(EditorContext& context);
    void drawPreviewPad();
    void draw(EditorContext& context);
    void load(EditorContext& context, const std::filesystem::path& file);
    void play(EditorContext& context, double from);
    void togglePlay(EditorContext& context);
    void save(EditorContext& context);  // marks an edit (the file is written by Ctrl+S)
    float instrumentLength(const audio::AudioInstrument& in) const;
    float timelineEnd() const;
    Vec3 previewPosition() const;

    // selection
    bool selected(int track, int instrument) const { return selection_.count({track, instrument}) != 0; }
    void selectOnly(int track, int instrument);
    audio::AudioInstrument* primary();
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
    // drag on the timeline
    enum class Drag { None, Move, Resize, FadeIn, FadeOut, LoopStart, LoopEnd, LoopMove, Scrub };
    Drag drag_ = Drag::None;
    double dragOffset_ = 0.0;
    double grabTime_ = 0.0;
    int grabTrack_ = 0;
    bool moved_ = false;
    struct Origin {
        Clip clip;
        float start;
    };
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
    WaveformCache waves_;
    // browser
    std::map<AssetId, std::string> problems_;
    AssetId usesOf_ = 0;
    std::vector<std::string> uses_;
    bool usesOpen_ = false;
};

}  // namespace me::editor
