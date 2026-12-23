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
- On-screen controls (a virtual stick and buttons as UI elements) for phone-style games.
- Rumble and gamepad lights per slot.
