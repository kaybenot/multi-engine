// The game's UI on a split screen: which part of the screen a document is in, and menu navigation per local player
// (each player's gamepad navigates their own menu; the keyboard is player 0's).
#include <vector>

#include "me/core/Input.h"
#include "me/testing/Check.h"
#include "me/ui/UiSplitScreen.h"

using namespace me;
using namespace me::ui;

namespace {

void testDocumentParts() {
    std::vector<int> out;
    // nothing draws (a menu before the game, the editor's preview): the whole view
    uiDocumentParts(0, false, {}, out);
    CHECK(out.size() == 1 && out[0] == -1);
    uiDocumentParts(7, false, {}, out);
    CHECK(out.size() == 1 && out[0] == -1);
    // two halves, no full-screen camera
    const UiScreenPart halves[] = {{10, 0.0f, 0.0f, 0.5f, 1.0f}, {11, 0.5f, 0.0f, 0.5f, 1.0f}};
    uiDocumentParts(11, false, halves, out);
    CHECK(out.size() == 1 && out[0] == 1);  // player 2's HUD in the right half
    uiDocumentParts(12, false, halves, out);
    CHECK(out.empty());  // its camera does not draw (a player not yet joined): not shown
    uiDocumentParts(0, false, halves, out);
    CHECK(out.size() == 1 && out[0] == -1);  // a screen-wide menu stays screen-wide
    uiDocumentParts(0, true, halves, out);
    CHECK(out.size() == 2 && out[0] == 0 && out[1] == 1);  // name plates: seen through each player's camera
    // a full-screen camera with a picture in picture: plates through the screen's camera only
    const UiScreenPart pip[] = {{10, 0.0f, 0.0f, 1.0f, 1.0f}, {11, 0.7f, 0.05f, 0.25f, 0.25f}};
    uiDocumentParts(0, true, pip, out);
    CHECK(out.size() == 1 && out[0] == -1);
    uiDocumentParts(11, true, pip, out);
    CHECK(out.size() == 1 && out[0] == 1);
}

void testNavigationPerPlayer() {
    InputState in;
    in.clear();
    in.focused = 1;
    UiNavigation nav;
    // gamepad slot 1 presses down: player 1's menu moves, player 0's does not; a menu of any player does
    in.gamepads[1].connected = 1;
    in.gamepads[1].buttons = in.gamepads[1].pressed = 1u << kGamepadDpadDown;
    in.mergeGamepads();
    nav.read(in, 1 / 60.0f, true);
    CHECK(nav.forPlayer(1).down && !nav.forPlayer(0).down && nav.forPlayer(-1).down && !nav.forPlayer(2).any());
    nav.used(1);  // player 1's menu took it
    CHECK(!nav.forPlayer(1).down && !nav.forPlayer(-1).down);
    nav.apply(in);
    CHECK((in.gamepads[1].pressed & (1u << kGamepadDpadDown)) == 0 && (in.gamepadPressed & (1u << kGamepadDpadDown)) == 0);
    in.endFrame();

    // the keyboard navigates player 0's menus and menus of any player, never another player's
    in.pressed[82] = 1;  // up arrow
    nav.read(in, 1 / 60.0f, true);
    CHECK(nav.forPlayer(0).up && nav.forPlayer(-1).up && !nav.forPlayer(1).up);
    nav.used(0);
    nav.apply(in);
    CHECK(in.pressed[82] == 0);  // the game does not see it
    in.endFrame();

    // a menu of any player that used the gamepads: no gamepad's presses reach the game
    in.gamepads[0].connected = 1;
    in.gamepads[0].pressed = in.gamepads[0].buttons = 1u << kGamepadSouth;
    in.gamepads[1].buttons = 0;
    in.mergeGamepads();
    nav.read(in, 1 / 60.0f, true);
    CHECK(nav.forPlayer(-1).submit && nav.forPlayer(0).submit && !nav.forPlayer(1).submit);
    nav.used(-1);
    CHECK(!nav.forPlayer(0).submit);
    nav.apply(in);
    CHECK(in.gamepads[0].pressed == 0 && in.gamepadPressed == 0);
    in.endFrame();

    // a player's stick crossing half way is one step, and repeats while held
    in.gamepads[0].buttons = 0;
    in.gamepads[2].connected = 1;
    in.gamepads[2].axes[kGamepadLeftX] = 0.9f;
    in.mergeGamepads();
    nav.read(in, 0.1f, true);
    CHECK(nav.forPlayer(2).right && !nav.forPlayer(0).right);
    nav.read(in, 0.1f, true);
    CHECK(!nav.forPlayer(2).right);  // held: no repeat yet
    nav.read(in, 0.25f, true);
    CHECK(nav.forPlayer(2).right);  // after 0.4 s it repeats
    // without focus nothing navigates
    in.gamepads[3].connected = 1;
    in.gamepads[3].pressed = 1u << kGamepadEast;
    nav.read(in, 0.1f, false);
    CHECK(!nav.forPlayer(3).any());
}

}  // namespace

void runSplitScreenTests() {
    testDocumentParts();
    testNavigationPerPlayer();
}
