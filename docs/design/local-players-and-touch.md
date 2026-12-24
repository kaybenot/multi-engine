# Local players, several gamepads and touch

Roadmap item 5 ("Cameras and input, stage 2"), the input half and what split screen still lacked: several gamepads on
one client (one per local player of a split screen), touch screens, the game's UI per part of the screen, and render
texture cameras that do not draw every frame. The camera half (render textures, viewports) is
[render-targets.md](render-targets.md).

## 1. The problem (checked in the code)

- `InputCollector` (me.graphics) kept **one** `SDL_Gamepad`: the one used last took over, so two players' gamepads
  fought over one set of fields (`InputState::gamepadButtons`, `gamepadAxes`). C# actions (`InputAction.Update`) read
  those fields; there was no notion of a local player.
- SDL's finger events were ignored. SDL turns the first finger into mouse events by default, so the UI already reacted
  to taps, but games could not read several fingers, and bindings had no touch controls.
- Split screen (PR #20) drew every part, but the game's UI (me.ui) was drawn once over the whole screen for the active
  camera, and menu navigation took every gamepad.
- Every render texture camera drew every frame with the game's quality: the main cost item in render-targets.md §5.

## 2. Decisions

1. **Gamepad slots in `InputState`.** `InputState::gamepads[4]` (buttons, edges, axes, connected, type, device id).
   A gamepad takes the lowest free slot when it connects and keeps it until it disconnects; a fifth waits for a free
   slot. Slot = local player is the convention of consoles and keeps "who is player 2" stable when another gamepad
   is unplugged. The old single fields stay and become **all gamepads together** (`mergeGamepads`: buttons OR-ed, the
   axis pushed farthest), so one-player games, the UI and existing C# code read any gamepad as before. Considered:
   "the last used gamepad" as before (rejected: two players' presses would switch the device every frame).
2. **`Input.Player(i)` is an `Input` of its own** (C#). Each frame it gets a copy of the client's `NativeInput` with the
   single gamepad fields replaced by its slot's (`Input.CopyForPlayer`) and, unless it has `KeyboardAndMouse` (player
   0), the keyboard, mouse and touches cleared. Action evaluation is unchanged: the bindings read the copy. Each player
   has its own maps (holds, taps, enabled maps) because they are separate objects. Considered: a player index on every
   binding (`<Gamepad1>/South`): rejected, it doubles the bindings a game has to make and the editor has to show.
3. **Network.** All local players share the client's connection; only the client's own `Input` streams `Network`
   actions. A game with two characters per client sends each player's moves itself (RPCs or its input stream). One
   connection per local player needs a second `ClientHost` in the same window: that came later, as `LocalPlayers`
   ([split-screen-online.md](split-screen-online.md)), next to this way and not instead of it.
4. **Touch as a device with a primary touch.** `InputState::touches[10]` in touch order with phase bits (down, began,
   ended, moved); an ended touch stays one frame. Bindings get `Touch/Press`, `Touch/Position` and `Touch/Delta` for
   the primary touch (the first finger), which is what action-based games need (tap, drag to look); multi-finger
   gestures read `Input.Touches`. SDL keeps turning the first finger into the mouse, so the UI needs nothing new.
   Only direct touch screens count (`SDL_TOUCH_DEVICE_DIRECT`): a touchpad's fingers are the mouse.
5. **UI per part of the screen.** `UiDocument::camera` (an entity) puts a document in that camera's part:
   `ViewOverlay::cameras` lists the cameras on the screen and their parts, and `uiDocumentParts` picks the parts of a
   document (UiSplitScreen.h). A screen-space document is laid out in its part like on a whole screen; world-space
   documents without a camera are drawn through every part's camera when only parts draw. `UiDocument::player` routes
   menu navigation: `UiNavigation` reads the keyboard and every gamepad (player -1), or one slot (player i; the
   keyboard is player 0's), and takes what a menu used out of that player's slot and the single fields.
6. **Render texture cameras on a schedule.** `Camera::renderInterval` (1 every frame, N every Nth frame, 0 only on
   request) and `Camera::renderRequest` (a counter: `Camera.RequestRender()` adds one). `cameraRenderDue` spreads
   cameras with the same interval over frames by entity id. A skipped camera keeps its render target (and the texture
   its picture); a camera that skipped frames draws with a cut (no TAA blend with a stale history). Considered: a time
   interval in seconds (rejected: frames are what the cost is counted in, and a frame interval never draws twice in
   one frame); a cheaper quality level per camera (left for later; done since, see
   [render-targets.md](render-targets.md) §6).

## 3. Layout

- `InputState` grew from 2240 to 2716 bytes (gamepads 4 × 48, touches 10 × 28, count); `NativeInput`, `NativeGamepad`
  and `NativeTouch` mirror it, checked by `engine_tests` and `Engine.Managed.Tests`.
- `Camera` grew by two `uint32_t` (C++ and C#, same names); `UiDocument` by `camera` (an entity field, remapped when a
  prefab is placed) and `player` (default -1). Old scenes load with the defaults.

## 4. Stages and progress

1. Input: gamepad slots, touches, `InputCollector`, controls table (`Touch/*`), the editor's Input Actions list and
   Listen. **Done.**
2. C#: `Input.Player(i)`, `GamepadSlot`, `KeyboardAndMouse`, `Input.Gamepad(i)`, `GamepadState`, `Input.Touches`,
   `Touch`, touch bindings. **Done** (tests: `Engine.Managed.Tests` "local players", "touch").
3. UI: `UiDocument.Camera` / `Player`, `Ui.ForPlayer`, drawing per part, navigation per player. **Done** (tests:
   `ui_tests` UiSplitScreenTests).
4. Render texture cameras: `RenderInterval`, `RequestRender`. **Done** (tests: `render_tests` CPU part).

Not verified by hand yet: real gamepads and a touch screen with SDL (the work was done without a desktop); the editor's
Game view maps touches through `InputCollector::setTouchArea`.

## 5. Open questions

- ~~One network connection per local player (online split screen with separate accounts).~~ Done:
  [split-screen-online.md](split-screen-online.md).
- Mouse look on a touch screen: SDL's synthesized mouse moves the mouse delta with the primary touch, so a game that
  binds `Mouse/Delta` to looking also looks while a finger drags. Games that support touch bind `Touch/Delta` and can
  ignore mouse bindings while `Input.Touches` is not empty; an engine switch (`SDL_HINT_TOUCH_MOUSE_EVENTS`) may follow.
- ~~On-screen controls (a virtual stick and buttons as UI elements) for phone-style games.~~ Done: section 6.
- ~~Rumble per slot.~~ Done: section 7. Gamepad lights are still open.

## 6. Controls on the screen

A `Joystick` element and a `Button` with an `action` (package me.ui) play an input action while a finger holds them.

1. **They play actions, not a device.** Considered: a virtual gamepad (Unity's on-screen controls write to a control path such as `Gamepad/LeftStick`). Rejected: a game bound only to keys would need gamepad bindings first, a virtual gamepad would show gamepad prompts, navigate menus and take a slot from a real one. The document names the action (`Player/Move`), `UiWorld` writes the held ones into `InputState::onScreen` every frame and `InputAction` takes them like one more binding, so holds, taps, `Network` actions and disabled maps work.
2. **Names travel as hashes** (`inputActionHash`, FNV-1a of `Map/Action` or `Action`), so their length has no limit. The list has room for every finger `InputState` holds plus the mouse: only controls in use are in it.
3. **Whose finger is it** (`UiTouches`, UiTouch.h, tested without a world). Decided where the finger comes down and kept until it is lifted: a control's (any number at once), other UI's (the first finger on each document is its pointer; [game-ui-stage5.md](game-ui-stage5.md)), or the game's. The game's `Input.Touches` lists only its own fingers, so its primary touch is the first finger beside the UI: `Touch/Delta` looks around while the other thumb is on the stick. Before this the UI's fingers were in the list.
4. **The pointer is no longer always the first finger.** SDL moves the mouse with the first finger only, so with a thumb on the stick no other button of the UI could be pressed. While fingers are on the screen the documents' pointer comes from the touches, and the mouse is hidden from the game when its finger is the UI's.
5. **The mouse plays them too**, through the documents' usual pointer: for trying them in the editor and for the tools of AI assistants.
6. **`UiFlags.TouchOnly`** hides a document unless the player used the touch screen last (`InputState::lastDevice`: keys, mouse buttons and the wheel, gamepad buttons and a stick pushed half way, a finger; mouse movement does not count). A browser on a phone starts with touch.
7. **Players.** A control plays its document's `UiDocument::player`; -1 plays whoever has the touch screen.

## 7. Rumble

1. **The game says every frame how strong each motor runs** (`InputState::Gamepad::rumble`, cleared by `endFrame`), next to `cursorMode` the second thing that goes from the game to the window. Nothing has to be stopped: when a game ends, a client leaves or the scripts stop, nobody asks and the motors rest. `InputCollector::applyRumble` passes it to SDL when it changes and refreshes it, with a one-second limit, so a game that hangs does not rumble on. Considered: a call per rumble through the C# interface (rejected: every way a game can end would need to stop it).
2. **C# keeps the running rumbles** (`Input.Rumble(low, high, seconds)`); each motor takes the strongest. One that covers an older one replaces it, so calling it every frame does not pile them up.
3. **Which gamepad.** `Input.Player(i)`: the player's slot. `Input` itself: the gamepad used last, and none while the player uses another device, so a gamepad lying on the desk stays quiet. `Input.Gamepad(slot)`: that one.
4. **Several clients on one screen** (`LocalPlayers`): each player's code rumbles the gamepad it sees; `LocalPlayers::endFrame` puts them on the window's slots.
