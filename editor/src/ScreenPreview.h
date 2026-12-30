#pragma once
// The start screen and the loading screen of the game, small, as a build shows them: Project Settings > Player. The same
// code draws both (render::StartScreen, render::drawLoadingPicture) with a loading that is only played.
#include <nlohmann/json_fwd.hpp>

#include "me/render/StartScreen.h"
#include "me/runtime/LoadingScreen.h"
#include "me/runtime/ProjectSettings.h"

namespace me {
class PackageSet;
}
namespace me::render {
class SceneRenderer;
}

namespace me::editor {

class ScreenPreview {
public:
    // The picture with its controls, `width` wide. Starts over when the settings change what is seen.
    void draw(const PlayerSettings& settings, float width, const PackageSet& packages, render::SceneRenderer& renderer);

private:
    void restart(const PlayerSettings& settings);
    void play(const PlayerSettings& settings, float dt);

    bool loading_ = false;  // the loading screen instead of the start screen
    size_t shown_ = 0;      // hash of the settings it plays
    float time_ = 0.0f;     // s since it started
    float quiet_ = 0.0f;    // s since the game is seen
    uint64_t hold_ = 0;     // what "loads"
    LoadingScreen screen_;
    render::StartScreen start_;  // (after screen_: it lets it go first)
};

}  // namespace me::editor
