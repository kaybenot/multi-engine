#pragma once
// The Audio Mixer window: Audio/Mixer.json as a mixing console. One channel strip per bus, Master last: its
// name, where it plays into, its effects and sends, mute and solo, a level meter (peak and RMS, with a clip
// lamp and the gain reduction of its compressors) and a fader.
//
// Two things are edited here with the same strips:
//   - the mix (what the buses are like by design);
//   - a snapshot: pick one in the toolbar and the faders show what it adds to each bus (0 dB = it leaves the
//     bus alone), with a low-pass below them. Audition blends it in while you edit.
//
// What is on screen is what is heard, before it is saved (AudioEngine::setMixerOverride). Ctrl+S writes
// Mixer.json; undo, redo, the unsaved marker and the question before changes are lost come from AssetDocument,
// like in the Audio Designer.
#include <filesystem>
#include <string>
#include <vector>

#include "me/audio/AudioEngine.h"
#include "me/audio/AudioEvent.h"
#include "me/editor/AssetDocument.h"

namespace me::editor {
class EditorContext;

class AudioMixerWindow {
public:
    AudioMixerWindow();
    std::function<void()> onRecover;  // unsaved changes come back after a crash: show the window
    void drawWindow(EditorContext& context, bool& open);
    // Mixer.json changed on disk: taken unless there are unsaved changes here.
    void filesChanged(EditorContext& context);
    // The mixer as it is on screen (loaded on first use).
    const audio::MixerDesc& mixer(EditorContext& context);
    std::vector<std::string> busNames(EditorContext& context);
    // Detaching: the engine goes back to the file.
    void close();

private:
    void load(EditorContext& context);
    void edited(const char* step = nullptr);  // an edit: heard at once, one undo step
    void drawToolbar(EditorContext& context);
    void drawStrip(EditorContext& context, int bus, const audio::BusInfo* live, float height);  // bus -1 = Master
    bool drawEffects(std::vector<audio::EffectElement>& chain, const std::string& busName, bool allowSidechain);
    bool drawSends(audio::BusDesc& bus);
    audio::SnapshotBus* snapshotBus(const std::string& bus, bool create);

    AssetDocument doc_;
    std::filesystem::path file_;
    audio::MixerDesc mixer_;
    std::vector<std::pair<std::string, std::string>> sounds_;  // the project's sounds (audioui::soundChoices)
    bool loaded_ = false;
    bool live_ = false;      // the engine plays mixer_ (not the file)
    int snapshot_ = -1;      // -1: the mix; else the snapshot being edited
    bool audition_ = false;
    float auditionIntensity_ = 1.0f;
    std::string auditioned_;
    std::string newName_;
    std::string renameFrom_;
    int removeBus_ = -1;
};

}  // namespace me::editor
