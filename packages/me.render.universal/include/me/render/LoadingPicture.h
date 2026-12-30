#pragma once
// Drawing a loading screen (me/runtime/LoadingScreen.h, docs/design/loading-screens.md): the game's own document through
// the package that knows how (LoadingScreenHooks: me.ui), else the engine's, with the
// game's pictures and colors (ScreenLook). render::ClientFrame calls it.
#include <string>

#include "me/packages/Package.h"
#include "me/runtime/LoadingScreen.h"

struct ImDrawList;
struct ImFont;

namespace me::render {

class SceneRenderer;

struct LoadingPicture {
    const LoadingScreen* screen = nullptr;
    std::string step;                   // what happens now, in the player's language ("@key": not translated yet)
    std::string note;                   // a line below the bar ("" none)
    ImDrawList* draw = nullptr;
    float x = 0.0f, y = 0.0f;           // where it goes (ImGui coordinates)
    float width = 0.0f, height = 0.0f;
    SceneRenderer* renderer = nullptr;  // images (by asset id)
    float dt = 0.0f;                    // seconds since the last frame
    int32_t place = 0;                  // which of several pictures of this frame: each keeps its animations (< 0: not a player's)
    bool preview = false;               // a small preview in the editor: everything keeps its proportions
    uint64_t document = 0;              // the game's document; 0 = the screen's, LoadingScreen::document()
};

// A package whose runtime object also derives from this draws the game's document (LoadingPicture::document).
class LoadingScreenHooks {
public:
    virtual ~LoadingScreenHooks() = default;
    // False: it cannot (no such document): the next package, then the plain picture.
    virtual bool drawLoadingScreen(const LoadingPicture& /*picture*/) { return false; }
    // Once a frame: the documents that may be needed soon are read before a screen comes up.
    virtual void prepareLoadingScreen(uint64_t /*document*/) {}
    // A text of the game ("@loading.city") in the player's language; false: not known here.
    virtual bool loadingText(const std::string& /*text*/, std::string& /*out*/) { return false; }
    // A font asset for the engine's captions; null: not known here.
    virtual ImFont* loadingFont(uint64_t /*font*/) { return nullptr; }
};

// packages: may be null. Draws nothing when LoadingScreenSettings::builtIn is off.
void drawLoadingPicture(const PackageSet* packages, LoadingPicture picture);
// The engine's own steps ("Models") in the system's language (English or Polish); other texts as they are.
std::string loadingStepText(const std::string& step);
// The same with the game's own words for the engine's steps, and texts of the game ("@loading.city") as its packages
// translate them.
std::string loadingStepText(const PackageSet* packages, const std::string& step, const ScreenTextLook& look);
// The line below the bar (`note`: the engine's, "" none) in the game's own words.
std::string loadingNoteText(const PackageSet* packages, const std::string& note, const ScreenTextLook& look);
// Why the first launch takes longer: the line below the bar while its shaders are prepared.
std::string firstLaunchNote();
bool systemPolish();

}  // namespace me::render
