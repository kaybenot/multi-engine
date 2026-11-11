#pragma once
// The Audio Designer window: the editor's FMOD Studio. Left: the events of Audio/Events (folders,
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

namespace me::editor {
class EditorContext;

class AudioDesigner {
public:
    void draw(EditorContext& context);
    // Opens an event (the window is shown by the caller).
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
    void play(EditorContext& context);
    void save(EditorContext& context);
    void selectInstrument(int track, int instrument);
    float instrumentLength(const audio::AudioInstrument& in) const;
    float timelineEnd() const;

    std::filesystem::path path_;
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
