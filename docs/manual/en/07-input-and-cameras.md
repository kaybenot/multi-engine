# Input and cameras

Controls and the camera belong to the game, not to the engine. The engine provides two things: **input actions** (what the player does and which keys do it) and **cameras as entities** (what the player sees). Client systems combine them into the controls of a particular game.

## Input actions

An action is a named thing the player does: `Jump`, `Move`, `Look`. **Bindings** connect it to keys, mouse buttons, sticks and gamepad buttons. Game code only asks about actions, so changing a key needs no code change, and players can pick their own keys.

Actions live in `ProjectSettings/Input.json` and are edited in **Window → General → Input Actions** (also: Project Settings → Input):

| Column | What is there |
|---|---|
| **Action Maps** | groups of actions switched on and off together, e.g. `Player` (walking around) and `UI` (menus) |
| **Actions** | the map's actions with their bindings below them. Right-click an action: add a binding, a composite, a binding with a modifier, duplicate, delete |
| **Properties** | of the selected action (name, type, interaction) or binding (control, scale) |

Pick a control from the list (keyboard, mouse, gamepad, with search) or press **Listen** and then the key, button or stick. Changes are saved by themselves and apply at once, also to a running play mode.

### Action types

| Type | Value | Example |
|---|---|---|
| `Button` | pressed or not | jump, attack, interact |
| `Axis` | one number | zoom, throttle |
| `Vector2` | two numbers (X right, Y up) | moving, looking around |

When several bindings are active at once, the strongest wins (a stick pushed halfway loses to a held `W`).

### Composites

| Composite | Parts | For |
|---|---|---|
| **Up/Down/Left/Right** (`2DVector`) | `up`, `down`, `left`, `right` | WASD or the arrows as a `Vector2`; length 1 on diagonals |
| **Negative/Positive** (`1DAxis`) | `negative`, `positive` | two keys as one axis, e.g. `-` / `=` for zoom |
| **With modifier** (`Modifier`) | `modifier`, `binding` | the binding only counts while the modifier is held: right mouse button + mouse movement, Shift + click |

Every binding of an `Axis` or `Vector2` action has a **scale** (X, Y). A negative scale inverts the axis. Mouse movement is in pixels per frame, so it usually gets a small scale (e.g. 0.005 for radians), while sticks give -1..1 (with the dead zone from the settings).

### Interactions (`Button` actions)

| Interaction | `Triggered` is `true`... |
|---|---|
| **Press** (default) | in the frame it is pressed |
| **Release** | in the frame it is let go |
| **Hold** | once, after it has been held for *Hold time*; `HoldProgress` shows the progress 0..1 |
| **Tap** | when it is let go within *Max tap time* |
| **Multi tap** | on the last of *Taps* quick taps (2 = double tap) |

Whatever the interaction, `IsPressed`, `WasPressed` and `WasReleased` tell what the button does.

### Reading actions in code

```csharp
public sealed class PlayerControls : ClientSystem
{
    public override void OnTick(float dt)
    {
        Vector2 move = Input.Action("Move").Vector;        // WASD, arrows or the left stick
        if (Input.Action("Jump").Triggered) { /* ... */ }  // Space or South (A / Cross)

        var use = Input.Action("Interact");                // Hold 0.5 s
        if (use.HoldProgress > 0) ShowProgress(use.HoldProgress);
        if (use.Triggered) Net.Send(new UseObject(target));
    }
}
```

The engine evaluates every action **once per frame, before the first client system runs**, so every system sees the same values in that frame. There are no input callbacks or input events to subscribe to: a system reads the state of its actions in `OnTick`. That is on purpose:

- moving and looking are continuous values, not events (an event every frame, or state rebuilt from events, means more code and more bugs),
- buttons have "this frame" members anyway (`Triggered`, `WasPressed`), so one-off actions are just as simple,
- one fixed moment of evaluation gives a deterministic order and no allocations.

Input exists only on clients. The server gets what the client makes of it: `Net.SetMoveIntent` (predicted movement) or RPC messages.

`Input.Action("Player/Jump")` picks the map when two maps have an action of the same name. An unknown name logs one error and gives an action that is never pressed. `Input.Map("Player").Enabled = false` switches a map off (e.g. while chat has the keyboard).

### Players' own keys

```csharp
var jump = Input.Action("Jump");
// a "press a new key" menu:
if (Input.PressedControl is { } control) jump.SetBinding(0, control);   // e.g. "Keyboard/E"
Input.Action("Move").SetBinding(0, "Keyboard/I", part: "up");           // a part of a composite
jump.ResetBinding(0);       // as in Project Settings
Input.ResetBindings();      // everything
```

The changes are kept in the client's `Prefs` (key `input.bindings`), so they survive a restart. `Bindings[i].DisplayName` gives text for menus (`Space`, `W/S/A/D`).

### Devices directly

For what is not an action: `Input.MousePosition` (pixels from the view's top-left corner, e.g. for pointing), `Input.ViewSize`, `Input.IsDown(Key.F3)` (developer shortcuts), `Input.IsDown(GamepadButton.Start)`, `Input.GamepadConnected`, `Input.Gamepad(i)` (one gamepad: buttons, sticks, triggers, `Type` for button prompts) and `Input.Touches`. Without window focus everything reads as zero.

### Several gamepads: local players

Every connected gamepad gets a **slot** (0..15): the lowest free one when it connects, kept until it disconnects. `Input` itself reads every device at once, so any gamepad plays a one-player game. For several players at one screen (split screen), `Input.Player(i)` is local player `i`'s own input: the same actions, read only from that player's devices.

| | reads |
|---|---|
| `Input` | every device: the keyboard, mouse, touch screen and all gamepads together |
| `Input.Player(0)` | gamepad slot 0, the keyboard, mouse and touch screen |
| `Input.Player(1)`..`(15)` | its gamepad slot only |

```csharp
// Scripts/Client/CoopInputSystem.cs: each local player moves with their own gamepad
public sealed class CoopInputSystem : ClientSystem
{
    public override void OnTick(float dt)
    {
        for (int p = 0; p < 2; p++)
        {
            var input = Input.Player(p);
            Vector2 move = input.Action("Move").Vector;
            if (input.Action("Jump").Triggered) Jump(p);
            Move(p, move, dt);
        }
    }
}
```

Each player's actions keep their own state (holds, taps) and their own enabled maps. `GamepadSlot` changes which gamepad a player reads ("press Start to join": `if (Input.Gamepad(2).WasPressed(GamepadButton.Start)) Input.Player(1).GamepadSlot = 2;`), `KeyboardAndMouse` gives the keyboard and mouse to another player. A player's input starts reading in the frame after the first `Input.Player(i)` call. Simulated input (the editor's tools for AI assistants) plays player 0. All local players of `Input.Player(i)` share one client and one network connection: what each player's character does goes to the server through the game's own RPCs or input stream. When each person on the screen should have an account and a connection of their own, use [LocalPlayers](single-and-multiplayer.md#several-people-on-one-screen) instead: then `Input` in each player's copy of the game's code is that player's already.

### Touch screens

`Input.Touches` lists the fingers on a touch screen in the order they touched it: `Id` (the same while the finger stays down), `Phase` (`Began`, `Moved`, `Stationary`, `Ended` for one frame after it left), `Position` and `Delta` in pixels like the mouse, and `Pressure`. The first finger is the **primary touch**, which bindings read as `Touch/Press` (a button: tap, hold and multi-tap work), `Touch/Position` and `Touch/Delta` (+Y up, like `Mouse/Delta`). The primary touch also moves and clicks the mouse, so the game's UI and mouse bindings work on a touch screen without changes. Fingers on the game's UI are not in the list: the first finger beside it is the primary touch. A laptop's touchpad is not a touch screen: it moves the mouse.

```csharp
foreach (var touch in Input.Touches)
    if (touch.Phase == TouchPhase.Began) Ping(touch.Position);
```

**Sticks and buttons on the screen** are elements of the game's UI: a `Joystick`, or a `Button` with an *Input action*, plays an action of the project, so game code stays the same ([Touch controls](package:me.ui)). To look around with the other thumb, bind `Touch/Delta` to `Look`.

`Input.LastDevice` is what the player used last (keyboard and mouse, a gamepad, the touch screen), for button prompts; `Input.LastGamepad` is the slot of the gamepad used last.

### Rumble

`Input.Rumble(low, high, seconds)` shakes the player's gamepad: `low` is the heavy motor (a deep shake), `high` the light one (a fine buzz), both 0..1.

```csharp
if (hit) Input.Rumble(0.8f, 0.3f, 0.25f);
if (driving) Input.Rumble(0.1f + 0.3f * speed, 0, 0.1f);   // every frame: a rumble that changes
```

| | rumbles |
|---|---|
| `Input.Rumble` | the gamepad used last; nothing while the player plays with the keyboard, mouse or touch screen |
| `Input.Player(i).Rumble` | local player `i`'s gamepad |
| `Input.Gamepad(slot).Rumble` | that gamepad |

Rumbles run at the same time and each motor takes the strongest. `RumbleTriggers(left, right, seconds)` uses the motors in the triggers of Xbox gamepads (One and later); `HasRumble` and `HasTriggerRumble` of `Input.Gamepad(slot)` tell what a gamepad has. `float.PositiveInfinity` seconds runs until `StopRumble()`. `Input.RumbleScale` (1; 0 = off) is for the options menu: keep the player's choice in `Prefs`. The motors stop when the window loses focus and when the game ends.

### The cursor

`Input.CursorMode` says what the cursor does while the game has the keyboard and mouse (`Input.HasFocus`):

| `CursorMode` | The cursor |
|---|---|
| `Free` (default) | visible, can leave the view: menus, an inventory |
| `Locked` | hidden and held in place, the mouse only gives `Input.MouseDelta` (mouse look); the game's UI gets no pointer. When the lock ends the cursor comes back in the middle of the view |
| `Confined` | visible, but it cannot leave the view (edge scrolling, a windowed game next to a second screen) |

Set it when the game's state changes (a menu opens: `Free`; back to the game: `Locked`); the value is kept. `Input.CursorLocked = true / false` is the short form for `Locked` / `Free`. Without focus (the window in the background) the cursor is always free and the game reads no input; the mode comes back with the focus.

In the editor the Game view is that window. While it has the input, every key goes to the game only (Tab, arrows and Alt do not move around the editor) and a locked cursor cannot hover or click other panels. **Shift+Esc** gives the keyboard and mouse back to the editor; so does switching to another application or a click on another panel (with a free cursor). A click into the view takes them again. The play mode keys keep working while the game has the input: F5 / Ctrl+P stop, F6 / Ctrl+Shift+P pause (a paused game lets go of the input).

### Simulated input (tests, AI assistants)

An action can also be "pressed" without a device: the MCP tool `play_input` (and the `inputs` list of `play_run`) presses, holds and releases actions or sets an axis value for a chosen client of play mode. In C++ it is `ClientHost::simulateAction("Player/Jump", 1, 0, seconds)`. The value is merged with the devices (the stronger wins), works without window focus, and interactions (hold, tap) count as for a key. Game code does not need to know about it.

The simulated mouse and keyboard (`play_pointer`, `ui_interact`, `build_client_ui`, `build_client_input`; in C++ `ClientHost::queueSimulated`) replace the device's values once a frame, at the start of the client's update and before the UI takes its input. What the UI uses is hidden from the game just as for a real mouse: a click on a button, or on anything under a Modal document (a pause menu), never reaches the game's actions.

## Cameras

A camera is an entity with a [Camera](api:Camera) and a [Transform](api:Transform). The client draws what the camera with the highest `Priority` sees, looking along the entity's forward axis (-Z). Without a camera the screen is black with *No camera*.

| Field | Meaning |
|---|---|
| `Projection` | perspective or orthographic (strategy, isometric, 2D) |
| `FieldOfView` | vertical field of view in degrees (perspective) |
| `OrthographicSize` | half of the view's height in meters (orthographic) |
| `NearClip`, `FarClip` | the range of distances that is drawn |
| `Priority` | with several cameras the highest draws; changing priorities switches cameras |
| `ClearColor` | the background |
| `ViewportX`, `ViewportY`, `ViewportWidth`, `ViewportHeight` | the part of the screen it draws, 0..1 from the top-left corner (0, 0, 1, 1: the whole screen); see [split screen](#split-screen-and-picture-in-picture) |
| `TargetTexture` | a render texture it draws into instead of the screen; see [render textures](#render-textures-mirrors-monitors-minimaps) |
| `Effects`, `RenderScale` | what it draws of what the game's quality level allows, and at which resolution; see [cheaper cameras](#cheaper-cameras) |

### The camera is client-side

Every player has their own camera and the server needs none. That is why a camera in a scene has the **ClientOnly** component: the server does not create such an entity, and every client creates its own copy when it starts (with a local id) and moves it freely. Nothing about it goes over the network. **Entity → Camera** in the editor creates an entity with `Camera` and `ClientOnly`, placed where the Scene view looks from. `ClientOnly` is useful for other client-only things too: decoration, effects, UI anchors.

Client code can also create a camera (`World.Create()` + `World.Add(e, new Camera())`): entities created by a client are always local.

### A camera that follows the player

A client system moves the camera. Keep the camera's state (angle, distance) in a component on the camera entity, not in fields of the system:

```csharp
[Component]
public partial struct OrbitCamera : IComponent   // Scripts/Client: client only, nothing is replicated
{
    public float Yaw, Pitch, Distance;
    public OrbitCamera() { Pitch = -0.4f; Distance = 12; }
}

public sealed class CameraSystem : ClientSystem
{
    public override void OnTick(float dt)
    {
        var camera = Camera.FindActive(World);
        if (!camera.IsValid || !World.Has<OrbitCamera>(camera)) return;
        ref var orbit = ref World.Get<OrbitCamera>(camera);
        Vector2 look = Input.Action("Look").Vector;     // e.g. right mouse button + mouse movement, scale 0.005
        orbit.Yaw -= look.X;
        orbit.Pitch = Math.Clamp(orbit.Pitch + look.Y, -1.4f, 0.2f);

        var player = MyCharacter();                     // the entity this client controls
        if (!player.IsValid) return;
        Net.TryGetInterpolated(player, out var target, out _);
        target.Y += 1.5f;
        var forward = new Vector3(-MathF.Sin(orbit.Yaw) * MathF.Cos(orbit.Pitch), MathF.Sin(orbit.Pitch),
                                  -MathF.Cos(orbit.Yaw) * MathF.Cos(orbit.Pitch));
        ref var view = ref World.Get<Transform>(camera);
        view.Position = target - forward * orbit.Distance;
        view.LookAt(target);
    }
}
```

Moving relative to the camera: the camera's `Transform.Forward` / `Transform.Right`, or its `Yaw`. The cursor as a ray into the world: `camera.ScreenPointToRay(transform, Input.MousePosition, Input.ViewSize, out origin, out direction)`; the whole chain up to a unit's destination on the navigation mesh: [From a click to a point in the world](click-to-world.md).

### Render textures: mirrors, monitors, minimaps

A camera can draw into a texture instead of the screen. **Create → Render Texture** in the Project window makes a `.rendertexture` asset (its inspector sets the size in pixels and has **Create a Camera That Draws Into It**). Set it as a camera's **Target Texture**, then use the texture like any other:

- in a **material** (a texture slot of a `.mat` or a shader graph property): a monitor showing a security camera, a mirror, a portal;
- in a **UI image** (UI Builder → Image): a minimap from an orthographic camera above the player.

Such a camera draws before the screen, so the screen shows this frame's picture. A material that the same camera sees (a mirror that sees itself) shows the picture of the frame before. It never takes the screen: it is never `Camera.FindActive`, the audio listener or the centre of map streaming, whatever its priority. Each one costs a whole extra view (shadows, post-processing), so keep render textures small, their number low, and their cameras [cheap](#cheaper-cameras).

**How often it draws** is the camera's **Render Interval** (`RenderInterval`): 1 (the default) every frame, 3 every third frame (a security monitor at 20 fps costs a third), 0 only when game code calls `RequestRender()` (a minimap redrawn when something on it changed). The texture keeps its last picture in between. Cameras with the same interval take turns, so four monitors at interval 4 draw one a frame.

```csharp
ref var minimap = ref World.Get<Camera>(minimapCamera);
minimap.RenderInterval = 0;     // only on request
minimap.RequestRender();        // draws in the next frame
```

#### Cheaper cameras

Every camera draws with the game's quality level (Project Settings → Rendering → Quality, `GraphicsSettings.QualityLevel`). A mirror or a monitor rarely needs all of it, so a camera can leave parts out. The camera's inspector has a **Quality** list with ready-made levels, and **Effects** below it to choose one by one:

| Quality | In code | What it draws |
|---|---|---|
| Full (the default) | `CameraEffects.All` | everything the game's quality level has |
| Medium | `CameraEffects.Medium` | objects, lights, sky, the sun's shadows, volumetric clouds, post-processing |
| Low | `CameraEffects.Low` | objects, lights without shadows, sky |

Medium and Low smooth edges with FXAA in place of the level's TAA or MSAA. **Render Scale** (`RenderScale`) multiplies the level's render scale: 0.5 draws half the pixels in each direction and scales the picture up. A camera never turns on what the player's quality level has off, so on a weak machine the player's settings still hold for every camera.

```csharp
ref var monitor = ref World.Get<Camera>(monitorCamera);
monitor.Effects = CameraEffects.Low | CameraEffects.PostProcessing;   // a level plus what this picture needs
monitor.RenderScale = 0.5f;
```

The sun's shadows usually save the most. All cameras share one set of shadow maps, so a second camera with sun shadows also makes the player's camera redraw all of its own every frame. This works for every camera, also for parts of a split screen. A texture that does not draw every frame (`RenderInterval` other than 1) uses FXAA in place of TAA by itself: TAA needs the frame before.

```csharp
// Scripts/Client/MinimapSystem.cs: an orthographic camera that follows the player from above
public sealed class MinimapSystem : ClientSystem
{
    EntityId camera;

    public override void OnStart()
    {
        camera = World.Create();
        World.Add(camera, new Transform());
        World.Add(camera, new Camera
        {
            Projection = CameraProjection.Orthographic,
            OrthographicSize = 40,
            TargetTexture = Assets.Find("Assets/Textures/Minimap.rendertexture"),  // the texture a UI image shows
        });
    }

    public override void OnTick(float dt)
    {
        var player = Camera.FindActive(World);  // the screen's camera: the minimap camera is never it
        if (!player.IsValid) return;
        ref var view = ref World.Get<Transform>(camera);
        view.Position = World.Get<Transform>(player).Position + new Vector3(0, 100, 0);
        view.LookAt(view.Position - Vector3.UnitY);  // straight down
    }
}
```

### Split screen and picture in picture

There are two ways to put several people on one screen. [LocalPlayers](single-and-multiplayer.md#several-people-on-one-screen) gives each of them a client of their own (a connection, an account, a world) and divides the screen by itself: a game written for one player works as it is, online too. The cameras below share one client and one world: cheaper, and the right tool for picture in picture or a game where all local players are one team at one server connection, but the game's code handles every player itself.

A camera's **viewport** is the part of the screen it draws (`SetViewport(x, y, width, height)`, 0..1 from the top-left corner). The screen shows the highest-priority camera that fills the whole screen, and over it every camera with a smaller viewport, lower priority first:

- **split screen**: one camera per local player, each with its part (`SetViewport(0, 0, 0.5f, 1)` and `SetViewport(0.5f, 0, 0.5f, 1)`); without a full-screen camera the rest of the screen is black;
- **picture in picture**: a full-screen camera and a small one over it (a rear-view mirror, a camera following a rocket).

Each camera keeps its own field of view and gets the aspect ratio of its part of the screen. `ScreenPointToRay` takes a point of the whole screen for every camera and goes through it as that camera shows it.

**Each player's input and UI.** `Input.Player(i)` reads local player `i`'s gamepad (see [several gamepads](#several-gamepads-local-players)). A UI document with a **camera** (`UiDocument.Camera`, *Screen Part Of* in the inspector) is laid out in that camera's part as if it were the whole screen, so one HUD document serves every player; its **player** (`UiDocument.Player`) gives its menu navigation to that player's gamepad (player 0 also with the keyboard). `Ui.ForPlayer(document, player, camera)` sets both. World-space documents without a camera (name plates) are seen through every player's camera. A document whose camera does not draw (a player who has not joined) is not shown.

```csharp
// Scripts/Client/SplitScreenSystem.cs: two local players, left and right half
public sealed class SplitScreenSystem : ClientSystem
{
    public override void OnStart()
    {
        for (int i = 0; i < 2; i++)
        {
            var camera = World.Create();
            World.Add(camera, new Transform { Position = new Vector3(i * 4 - 2, 3, 8) });
            var c = new Camera();
            c.SetViewport(i * 0.5f, 0, 0.5f, 1);
            World.Add(camera, c);
            // the player's HUD in their half, navigated by their gamepad
            Ui.ForPlayer(Ui.Open(UiDocuments.Hud.Asset, flags: UiFlags.PassThrough), i, camera);
        }
    }

    public override void OnTick(float dt)
    {
        for (int i = 0; i < 2; i++)
            Move(i, Input.Player(i).Action("Move").Vector, dt);
    }
}
```

## Editor: the Scene and Game views

- **Scene** always has the editor's camera (right mouse button + WASD/QE to fly), in play mode too. It shows the world chosen in the Hierarchy (the server or client N): select entities there, move them with the gizmo and look at their components. Play mode changes are gone after Stop.
  The grid at height 0 (lines every 1 m and every 10 m, the X axis red, Z blue) never covers surfaces lying in its plane (a built-in Plane, the bottom of a cube, terrain at height 0) and does not show under objects; objects crossing y = 0 cut it where they cross. Its lines fade where a cell is only a few pixels wide (far away, or looking along the plane), so they never turn into moiré.
- **Game** shows what the player sees: a client's camera (pick the client in the view's toolbar when there are several) drawn by the game's rules, without the grid and editor overlays, in a chosen aspect ratio (free, 16:9, 16:10, 4:3, 21:9). In play mode it is the player's window: click into it so the keyboard, mouse and gamepad go to that client, Shift+Esc gives them back to the editor ([The cursor](#the-cursor)). Outside play mode it shows the scene's camera, so you can frame the shot before playing.

Both views are tabs next to each other; drag one tab beside the other to see both at once (e.g. play in the Game view and select things in the Scene view). Only what is visible is rendered.
