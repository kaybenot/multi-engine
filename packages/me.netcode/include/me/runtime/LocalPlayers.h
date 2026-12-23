#pragma once
// The people who play on one screen of a game client (docs/design/split-screen-online.md). Each of them has a client of
// their own (ClientHost: a connection, an account, a world, game code), so a split screen plays online like that many
// game clients do. This is who they are, which devices each one plays with and which part of the screen each one sees;
// the clients belong to the session (GameSession, the editor's PlaySession).
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "me/core/Input.h"
#include "me/replication/Auth.h"

namespace me {

// How the screen is divided when a player has no part of their own (LocalPlayer::customView). The numbers are C#'s
// SplitScreenLayout.
enum class SplitScreenLayout : int32_t {
    SideBySide = 0,  // two players next to each other; more: a grid that is at least as wide as it is high
    Stacked = 1,     // two players above each other; more: a grid that is at least as high as it is wide
};

// A part of the screen, 0..1 from the top-left corner. Without width or height nothing of that player is drawn.
struct ScreenPart {
    float x = 0.0f, y = 0.0f, width = 1.0f, height = 1.0f;
    bool empty() const { return !(width > 0.0f && height > 0.0f); }
    bool full() const { return x <= 0.0f && y <= 0.0f && width >= 1.0f && height >= 1.0f; }
    bool operator==(const ScreenPart&) const = default;
};

// The part of player `position` (0..count - 1) of `count` in a layout: rows of equal height, the players of a row
// share its width (three side by side: two above, one below over the whole width).
ScreenPart splitScreenPart(SplitScreenLayout layout, size_t position, size_t count);

struct LocalPlayer {
    // Values of `gamepad` besides a slot of InputState::gamepads.
    static constexpr int32_t kEveryGamepad = -1;  // every gamepad no other local player has (player 0's default)
    static constexpr int32_t kNoGamepad = -2;

    // 0 is the first player, whose client was there first and starts and leaves games. A player added later has the
    // lowest free number and keeps it when others leave: it names their prefs and stored sign-in.
    int32_t number = 0;
    int32_t gamepad = kEveryGamepad;
    bool keyboardAndMouse = true;  // the keyboard, the mouse and the touch screen
    bool customView = false;       // `view` instead of the layout's part
    ScreenPart view;
    bool leaving = false;          // removed; the session lets the client go before the next frame

    // What the player's client reads (ClientHost::setInput) while there are several: their devices, the pointer in
    // their part of the screen.
    InputState input{};

private:
    friend class LocalPlayers;
    // What the game's UI took from the player while it is held (it clears the held bits): hidden until it goes up, as
    // in the one state a single player's client reads.
    std::vector<uint8_t> hiddenKeys_;
    uint32_t hiddenMouse_ = 0;
};

class LocalPlayers {
public:
    LocalPlayers();  // the first player

    // Players in the game or about to enter it (not the ones that leave), by number.
    size_t count() const;
    const std::vector<std::unique_ptr<LocalPlayer>>& all() const { return players_; }  // also the ones that leave
    LocalPlayer* find(int32_t number);              // null: no such player (or they leave)
    const LocalPlayer* find(int32_t number) const;

    // Another player. gamepad kEveryGamepad: picks one (pickGamepad), since only player 0 has every free gamepad.
    LocalPlayer& add(int32_t gamepad, bool keyboardAndMouse);
    // Takes a player out (not player 0: false). They stay in all() with `leaving` until erase().
    bool remove(int32_t number);
    void erase(int32_t number);
    // The gamepad of a player who did not name one: the second free connected one, since the first is probably the
    // first player's, or the only one. kNoGamepad when none is free.
    int32_t pickGamepad() const;
    bool gamepadTaken(int32_t slot) const;  // another player than 0 has it

    SplitScreenLayout layout() const { return layout_; }
    void setLayout(SplitScreenLayout layout) { layout_ = layout; }
    ScreenPart view(int32_t number) const;  // where that player's picture goes now

    // The devices of the window (or the editor's Game view), read by the only player directly and shared out while there
    // are several. Null: no input.
    void setDevices(InputState* devices) { devices_ = devices; }
    InputState* devices() const { return devices_; }
    // What a player's client reads this frame (ClientHost::setInput).
    InputState* inputOf(LocalPlayer& player) { return !devices_ ? nullptr : shared() ? &player.input : devices_; }
    // Around the clients' update: every player's devices, then what their code asked of the window (cursor, text input).
    void beginFrame();
    void endFrame();

private:
    bool shared() const { return players_.size() > 1; }
    void share(LocalPlayer& player);
    int32_t slotFor(const LocalPlayer& player, int32_t slot) const;

    std::vector<std::unique_ptr<LocalPlayer>> players_;  // by number, player 0 first
    SplitScreenLayout layout_ = SplitScreenLayout::SideBySide;
    InputState* devices_ = nullptr;
    bool wasShared_ = false;
};

// ---- accounts without package me.auth
// A local game's server knows its players on this computer by their number: player 0 is "local", the others "local:2",
// "local:3", ... (localPlayerAccount), the same every time, so a saved game finds them again.
inline constexpr const char* kLocalPlayerProvider = "local-player";
// The credential of a player other than 0 (their number as text), taken only from connections in memory.
std::unique_ptr<ICredentialSource> localPlayerCredentials(int32_t number);

}  // namespace me
