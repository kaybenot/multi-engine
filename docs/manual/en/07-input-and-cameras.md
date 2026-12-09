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

For what is not an action: `Input.MousePosition` (pixels from the view's top-left corner, e.g. for pointing), `Input.ViewSize`, `Input.IsDown(Key.F3)` (developer shortcuts), `Input.IsDown(GamepadButton.Start)`, `Input.GamepadConnected`. Without window focus everything reads as zero.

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

## Editor: the Scene and Game views

- **Scene** always has the editor's camera (right mouse button + WASD/QE to fly), in play mode too. It shows the world chosen in the Hierarchy (the server or client N): select entities there, move them with the gizmo and look at their components. Play mode changes are gone after Stop.
  The grid at height 0 (lines every 1 m and every 10 m, the X axis red, Z blue) never covers surfaces lying in its plane (a built-in Plane, the bottom of a cube, terrain at height 0) and does not show under objects; objects crossing y = 0 cut it where they cross. Its lines fade where a cell is only a few pixels wide (far away, or looking along the plane), so they never turn into moiré.
- **Game** shows what the player sees: a client's camera (pick the client in the view's toolbar when there are several) drawn by the game's rules, without the grid and editor overlays, in a chosen aspect ratio (free, 16:9, 16:10, 4:3, 21:9). In play mode it is the player's window: click into it so the keyboard, mouse and gamepad go to that client, Shift+Esc gives them back to the editor ([The cursor](#the-cursor)). Outside play mode it shows the scene's camera, so you can frame the shot before playing.

Both views are tabs next to each other; drag one tab beside the other to see both at once (e.g. play in the Game view and select things in the Scene view). Only what is visible is rendered.
