#pragma once
// The game's own loading screen (docs/design/loading-screens.md): a .meui document over the picture, drawn by the process
// and not by a client's world, which ends when a menu becomes a game. The documents live in a small world of their own.
//
// The document reads variables: $progress (0..1), $busy (nobody knows how long), $step (what happens now), $note (why the first
// launch takes longer, "" otherwise), $map (the map
// being loaded, "" for none), and what game code set (LoadingScreen.SetVar). Its show and hide animations play; its buttons
// do nothing.
#include <map>
#include <memory>

#include "me/assets/AssetDatabase.h"
#include "me/render/LoadingPicture.h"
#include "me/world/ComponentRegistry.h"

namespace me {
class World;
}

namespace me::ui {

class UiWorld;

class UiLoadingScreens {
public:
    UiLoadingScreens();
    ~UiLoadingScreens();

    // False: the document is missing or cannot be read (said once in the log); the caller draws something else.
    bool draw(const render::LoadingPicture& picture);
    // Reads the document now: the screen comes up with it.
    void prepare(AssetId document);
    void clear();

private:
    // A picture on the screen: people who wait on their own parts have one each.
    struct Place {
        std::unique_ptr<World> world;
        std::unique_ptr<UiWorld> ui;
        uint32_t entity = 0;
        AssetId document = 0;
    };
    Place& place(int32_t index, AssetId document);

    std::unique_ptr<ComponentRegistry> registry_;
    std::map<int32_t, Place> places_;  // by LoadingPicture::place
};

}  // namespace me::ui
