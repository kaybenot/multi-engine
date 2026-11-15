#pragma once
// The Audio Designer window: the editor's sound designer. Left: the events of Audio/Events (folders,
// search, new event). Right: the open event - transport (play / stop / release, the playhead),
// parameters (sliders that drive the preview), the timeline (tracks with instruments: drag to move,
// drag the right edge to set a length, double-click or drop a sound file to add one, the loop
// region on the ruler), and below it the selected instrument, the selected track with its automation
// curves, and the event's macros. Every change is saved at once; previews play what is on screen.
#include <filesystem>
#include <map>
#include <string>

#include "me/audio/AudioEngine.h"
#include "me/audio/AudioEvent.h"
#include "me/editor/AssetDocument.h"

namespace me::editor {
class EditorContext;

// Edits one audio event. Changes are kept until saved (Ctrl+S; undo / redo, the unsaved marker and the
// question before they are lost come from AssetDocument); the preview plays what is being edited.
class AudioDesigner {
public:
    AudioDesigner();
    // The window (title with the unsaved marker); `open` = false asks before closing with unsaved changes.
    void drawWindow(EditorContext& context, bool& open, bool focus);
    // Opens an event (the window is shown by the caller); asks first when the current one has unsaved changes.
    void open(EditorContext& context, const std::filesystem::path& file);
    // The open event changed on disk (another tool wrote it): reload unless it is being edited here.
    void reloadIfChanged(EditorContext& context, const std::filesystem::path& file);
    const std::filesystem::path& file() const { return path_; }
    void stopPreview();

private:
    void drawBrowser(EditorContext& context);
    void drawTransport(EditorContext& context);
    void drawParameters(EditorContext& context);
    void drawTimeline(EditorContext& context);
    void drawDetails(EditorContext& context);
    void drawTrackDetails(EditorContext& context, audio::AudioTrack& track);
    void draw(EditorContext& context);
    void load(EditorContext& context, const std::filesystem::path& file);
    void play(EditorContext& context);
    void save(EditorContext& context);  // marks an edit (the file is written by Ctrl+S)
    void selectInstrument(int track, int instrument);
    float instrumentLength(const audio::AudioInstrument& in) const;
    float timelineEnd() const;

    std::filesystem::path path_;
    AssetDocument doc_;
    AssetId asset_ = 0;
    audio::AudioEventDesc event_;
    bool loaded_ = false;
    std::string error_;
    std::string filter_;
    // selection
    int track_ = -1;
    int instrument_ = -1;
    int curve_ = 0;
    // view
    float pxPerSecond_ = 120.0f;
    bool snap_ = true;
    // drag on the timeline
    enum class Drag { None, Move, Resize, LoopStart, LoopEnd, LoopMove };
    Drag drag_ = Drag::None;
    float dragOffset_ = 0.0f;
    // preview
    audio::InstanceId preview_ = 0;
    bool preview3d_ = false;
    float previewAngle_ = 60.0f, previewDistance_ = 3.0f;
    std::map<std::string, float> previewParams_;
    std::string newParameter_;
};

}  // namespace me::editor
