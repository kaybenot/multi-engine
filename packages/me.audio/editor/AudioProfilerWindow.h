#pragma once
// The Audio Profiler window: what plays now and what it costs.
//   - numbers over time: the audio thread's time per block (against the block's length), voices mixed and
//     virtual, the memory of decoded sounds;
//   - the level of every bus over the last seconds;
//   - every playing event: where, how far, how loud it is heard, whether it is mixed or virtual, how many
//     voices it takes, where its timeline is, what it costs the audio thread. The quietest are the ones that go
//     virtual first;
//   - what each playing event costs, by track (instrument and effects) and effect, and an instrument's voices.
// Its scene overlay draws every playing 3D event of the world in the view: where it is and how far it reaches.
#include <string>
#include <unordered_map>
#include <vector>

#include "me/audio/AudioEngine.h"
#include "me/editor/EditorPackage.h"

namespace me::editor {
class EditorContext;

class AudioProfilerWindow {
public:
    void drawWindow(EditorContext& context, bool& open);
    // Once per frame while the window or the overlay is on: takes a sample of the engine.
    void sample();
    bool overlay() const { return overlay_; }
    // Every playing 3D event of `world` (null: every world) in a scene view.
    void drawOverlay(EditorContext& context, const SceneOverlay& view, audio::Owner world);

private:
    static constexpr int kHistory = 240;
    struct Series {
        float values[kHistory] = {};
        void push(float v, int at) { values[at] = v; }
    };
    void plot(const char* label, const Series& series, float scaleMax, const char* overlay, float lineAt = -1.0f) const;

    int at_ = 0;
    Series mixMs_, voices_, virtual_, cacheMb_;
    std::unordered_map<std::string, Series> busDb_;
    std::vector<audio::BusInfo> buses_;
    std::vector<audio::InstanceInfo> instances_;
    audio::AudioStats stats_;
    bool overlay_ = false;
    bool paused_ = false;
    std::string filter_;
    double lastSample_ = 0.0;
    // costs: measured while the window is open (AudioEngine::costs), averaged over half a second
    std::unordered_map<audio::InstanceId, audio::CostInfo> costs_;
    double lastCosts_ = 0.0;
    uint64_t lateAtOpen_ = 0;
    bool lateKnown_ = false;
};

}  // namespace me::editor
