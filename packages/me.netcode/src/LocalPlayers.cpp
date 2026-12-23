#include "me/runtime/LocalPlayers.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace me {

ScreenPart splitScreenPart(SplitScreenLayout layout, size_t position, size_t count) {
    if (count <= 1 || position >= count) return {};
    // the longer side of the grid, then as many rows (columns) as it takes
    size_t major = static_cast<size_t>(std::ceil(std::sqrt(static_cast<double>(count))));
    while (major * major < count) ++major;
    const size_t minor = (count + major - 1) / major;
    const size_t columns = layout == SplitScreenLayout::SideBySide ? major : minor;
    const size_t rows = (count + columns - 1) / columns;
    const size_t row = position / columns;
    const size_t inRow = std::min(columns, count - row * columns);
    // edges, not sizes: neighbours end up on the same pixel
    const float left = static_cast<float>(position % columns) / static_cast<float>(inRow);
    const float right = static_cast<float>(position % columns + 1) / static_cast<float>(inRow);
    const float top = static_cast<float>(row) / static_cast<float>(rows);
    const float bottom = static_cast<float>(row + 1) / static_cast<float>(rows);
    return {left, top, right - left, bottom - top};
}

LocalPlayers::LocalPlayers() { players_.push_back(std::make_unique<LocalPlayer>()); }

size_t LocalPlayers::count() const {
    return static_cast<size_t>(std::count_if(players_.begin(), players_.end(), [](const auto& p) { return !p->leaving; }));
}

const LocalPlayer* LocalPlayers::find(int32_t number) const {
    for (const auto& p : players_)
        if (p->number == number && !p->leaving) return p.get();
    return nullptr;
}

LocalPlayer* LocalPlayers::find(int32_t number) { return const_cast<LocalPlayer*>(std::as_const(*this).find(number)); }

bool LocalPlayers::gamepadTaken(int32_t slot) const {
    return std::any_of(players_.begin(), players_.end(), [&](const auto& p) { return p->number != 0 && !p->leaving && p->gamepad == slot; });
}

int32_t LocalPlayers::pickGamepad() const {
    int32_t first = LocalPlayer::kNoGamepad;
    if (!devices_) return first;
    for (int32_t slot = 0; slot < InputState::kMaxGamepads; ++slot) {
        if (!devices_->gamepads[slot].connected || gamepadTaken(slot)) continue;
        if (players_.front()->gamepad == slot) continue;
        // the first player named a gamepad (or plays without one): the first other one is free
        if (first != LocalPlayer::kNoGamepad || players_.front()->gamepad != LocalPlayer::kEveryGamepad) return slot;
        first = slot;
    }
    return first;
}

LocalPlayer& LocalPlayers::add(int32_t gamepad, bool keyboardAndMouse) {
    auto player = std::make_unique<LocalPlayer>();
    // (a player who leaves still has their number: their client goes before the next frame)
    int32_t number = 0;
    auto at = players_.begin();
    for (; at != players_.end() && (*at)->number == number; ++at) ++number;
    player->number = number;
    player->gamepad = gamepad == LocalPlayer::kEveryGamepad ? pickGamepad() : gamepad;
    player->keyboardAndMouse = keyboardAndMouse;
    return **players_.insert(at, std::move(player));
}

bool LocalPlayers::remove(int32_t number) {
    LocalPlayer* player = number > 0 ? find(number) : nullptr;
    if (!player) return false;
    player->leaving = true;
    return true;
}

void LocalPlayers::erase(int32_t number) {
    if (number > 0) std::erase_if(players_, [&](const auto& p) { return p->number == number; });
}

ScreenPart LocalPlayers::view(int32_t number) const {
    const LocalPlayer* player = find(number);
    if (!player) return {0.0f, 0.0f, 0.0f, 0.0f};
    if (player->customView) return player->view;
    // the layout divides the screen between the players without a part of their own
    size_t position = 0, automatic = 0;
    for (const auto& p : players_) {
        if (p->leaving || p->customView) continue;
        if (p->number < number) ++position;
        ++automatic;
    }
    return splitScreenPart(layout_, position, automatic);
}

// The slot a player's code sees gamepad `slot` of the window in, or -1 when it is not theirs.
int32_t LocalPlayers::slotFor(const LocalPlayer& player, int32_t slot) const {
    if (slot < 0 || slot >= InputState::kMaxGamepads) return -1;
    if (player.gamepad == LocalPlayer::kEveryGamepad) return gamepadTaken(slot) ? -1 : slot;
    if (player.gamepad != slot) return -1;
    return player.number == 0 ? slot : 0;
}

void LocalPlayers::share(LocalPlayer& player) {
    const InputState& from = *devices_;
    InputState& to = player.input;
    const int32_t cursorMode = to.cursorMode, textInput = to.textInput, lastDevice = to.lastDevice, lastGamepad = to.lastGamepad;
    to = from;
    to.cursorMode = cursorMode;  // the player's own wishes: endFrame puts them together
    to.textInput = textInput;

    // The player's gamepads. Others see one of theirs as slot 0: their code reads it as the only gamepad there is.
    for (InputState::Gamepad& g : to.gamepads) g = {};
    for (int32_t slot = 0; slot < InputState::kMaxGamepads; ++slot)
        if (const int32_t own = slotFor(player, slot); own >= 0) to.gamepads[own] = from.gamepads[slot];
    to.gamepadPressed = to.gamepadReleased = 0;  // (mergeGamepads adds to them)
    to.mergeGamepads();
    // What they used last: another player's gamepad does not count.
    const int32_t slot = slotFor(player, from.lastGamepad);
    if (from.lastDevice == kDeviceGamepad ? slot < 0 : !player.keyboardAndMouse) {
        to.lastDevice = player.keyboardAndMouse ? lastDevice : kDeviceGamepad;
        to.lastGamepad = lastGamepad;
    } else {
        to.lastGamepad = slot >= 0 ? slot : lastGamepad;
    }

    if (!player.keyboardAndMouse) {
        std::fill(std::begin(to.keys), std::end(to.keys), uint8_t{0});
        std::fill(std::begin(to.pressed), std::end(to.pressed), uint8_t{0});
        std::fill(std::begin(to.released), std::end(to.released), uint8_t{0});
        to.mouseDeltaX = to.mouseDeltaY = to.wheel = to.wheelX = 0.0f;
        to.mouseButtons = to.mousePressed = to.mouseReleased = 0;
        to.text[0] = 0;
        to.textLength = to.repeatedCount = 0;
        to.touchCount = 0;
    }
    player.hiddenKeys_.resize(InputState::kKeyCount);
    for (int k = 0; k < InputState::kKeyCount; ++k) {
        player.hiddenKeys_[k] = player.hiddenKeys_[k] && to.keys[k] && !to.pressed[k];
        if (player.hiddenKeys_[k]) to.keys[k] = 0;
    }
    player.hiddenMouse_ &= to.mouseButtons & ~to.mousePressed;
    to.mouseButtons &= ~player.hiddenMouse_;

    // the pointer and the touches in the player's part of the screen
    const ScreenPart part = view(player.number);
    const float left = part.x * from.viewWidth, top = part.y * from.viewHeight;
    to.viewWidth = part.width * from.viewWidth;
    to.viewHeight = part.height * from.viewHeight;
    to.mouseX = player.keyboardAndMouse ? from.mouseX - left : -1.0f;  // (outside: no hover without a mouse)
    to.mouseY = player.keyboardAndMouse ? from.mouseY - top : -1.0f;
    for (uint32_t i = 0; i < to.touchCount && i < InputState::kMaxTouches; ++i) {
        to.touches[i].x -= left;
        to.touches[i].y -= top;
    }
}

void LocalPlayers::beginFrame() {
    if (!devices_) return;
    if (shared() != wasShared_) {
        LocalPlayer& first = *players_.front();
        if (shared()) {  // the first player goes on with what their code asked of the window
            first.input.clear();
            first.input.cursorMode = devices_->cursorMode;
            first.input.textInput = devices_->textInput;
        } else {
            devices_->cursorMode = first.input.cursorMode;
            devices_->textInput = first.input.textInput;
        }
        wasShared_ = shared();
    }
    if (shared())
        for (const auto& player : players_) share(*player);
}

void LocalPlayers::endFrame() {
    if (!devices_ || !wasShared_) return;
    int32_t cursorMode = kCursorFree;
    int32_t textInput = 0;
    for (const auto& player : players_) {
        InputState& in = player->input;
        if (player->leaving) continue;
        for (int32_t slot = 0; slot < InputState::kMaxGamepads; ++slot)  // their code rumbles their gamepads
            if (const int32_t own = slotFor(*player, slot); own >= 0)
                for (uint32_t m = 0; m < kRumbleMotorCount; ++m)
                    devices_->gamepads[slot].rumble[m] = std::max(devices_->gamepads[slot].rumble[m], in.gamepads[own].rumble[m]);
        if (!player->keyboardAndMouse) continue;
        if (!in.simulatedDevices) {  // held on the devices, but no longer in the player's state: their UI took it
            player->hiddenMouse_ |= devices_->mouseButtons & ~in.mouseButtons;
            for (int k = 0; k < InputState::kKeyCount; ++k)
                if (devices_->keys[k] && !in.keys[k]) player->hiddenKeys_[static_cast<size_t>(k)] = 1;
        }
        // The window's cursor and keyboard are one: the first player with them who asks for something decides.
        if (cursorMode == kCursorFree) cursorMode = in.cursorMode;
        if (in.textInput) textInput = 1;
    }
    devices_->cursorMode = cursorMode;
    devices_->textInput = textInput;
}

namespace {
class LocalPlayerCredentials final : public ICredentialSource {
public:
    explicit LocalPlayerCredentials(int32_t number) : text_(std::to_string(number)) {}
    State poll(std::string& provider, std::vector<uint8_t>& credential) override {
        provider = kLocalPlayerProvider;
        credential.assign(text_.begin(), text_.end());
        return State::Ready;
    }

private:
    std::string text_;
};
}  // namespace

std::unique_ptr<ICredentialSource> localPlayerCredentials(int32_t number) { return std::make_unique<LocalPlayerCredentials>(number); }

}  // namespace me
