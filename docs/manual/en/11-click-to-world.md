# From a click to a point in the world

A strategy game sends a unit where the player clicked; an action game shows where a jump lands; a level editor puts an object under the cursor. The engine has no built-in "click to move", because every game does it differently. It has every link of the chain, which you put together in a few lines:

| Step | Where | API |
|---|---|---|
| 1. the cursor in pixels | client | `Input.MousePosition`, `Input.ViewSize` |
| 2. a ray from the camera | client | `camera.ScreenPointToRay(transform, point, size, out origin, out direction)` |
| 3. what is under the cursor | client | `Physics.Raycast` (colliders) or `Navigation.Raycast` (the navigation mesh, when clients have it) |
| 4. a request to the server | client → server | your own `[ServerRpc]` message |
| 5. check it, a point on the mesh | server | `Navigation.SamplePosition` |
| 6. move | server | `Navigation.SetDestination` (an agent) or `Navigation.FindPath` (only the path's corners) |

## 1–3. The client: what is under the cursor

```csharp
using System.Numerics;
using MultiEngine;

namespace MyGame;

/// <summary>Client → server: "go there". Only a request: the server checks the point.</summary>
[ServerRpc] public partial record MoveOrder(EntityId Unit, Vector3 Point);

public sealed class ClickToMoveSystem : ClientSystem
{
    public override void OnTick(float dt)
    {
        if (!Input.WasPressed(MouseButton.Left)) return;
        var camera = World.Query<Camera, Transform>().FirstOrDefault();
        if (!camera.IsValid) return;

        World.Get<Camera>(camera).ScreenPointToRay(World.Get<Transform>(camera), Input.MousePosition, Input.ViewSize,
                                                   out var origin, out var direction);
        if (!Physics.Raycast(origin, direction, 500f, out var hit)) return;   // the sky: nothing

        var unit = /* the player's selected unit */ EntityId.None;
        if (unit.IsValid) Net.Send(new MoveOrder(unit, hit.Point));
    }
}
```

- **Pixels.** `Input.MousePosition` counts from the view's top-left corner, `Input.ViewSize` is its size in the same pixels (in a build: the window times the pixel density; in the editor: the Game view's image, without the bars of a fixed aspect ratio). Without window focus both are zero.
- **The camera is an entity** (usually `ClientOnly`). `ScreenPointToRay` computes like the renderer: a vertical field of view, and for an orthographic projection half the view's height (`OrthographicSize`); the ray starts on the near plane and has length 1.
- **What the ray hits.** `Physics.Raycast` sees the colliders the client has: the static level (Static entities) and what is in its range. It is usually the best choice: it hits walls and roofs too, so the player cannot click "through" a building. `Navigation.Raycast` hits only the surface of the navigation mesh (where one can stand) and works on clients only with **Project Settings → Navigation → Navigation mesh on clients** (on streaming maps a client has only the tiles of the cells around its camera).

## 4–6. The server: check it and send

A message from a client is only a request: a client can send any point and any unit. The server checks that the unit is the player's and puts the point onto the mesh:

```csharp
using MultiEngine;

namespace MyGame;

public sealed class MoveOrderSystem : ServerSystem
{
    [Handler]
    void OnMoveOrder(Player from, MoveOrder order)
    {
        if (!World.IsAlive(order.Unit) || World.OwnerOf(order.Unit) != from) return;   // not their unit
        if (!World.Has<NavAgent>(order.Unit)) return;
        // the nearest point of the mesh within 2 m (a click on a wall, a roof's edge, water)
        if (!Navigation.SamplePosition(order.Point, 2f, out var onMesh)) return;
        Navigation.SetDestination(order.Unit, onMesh.Position);
    }
}
```

- `SamplePosition` looks 2 m around on the ground plane and twice as far vertically, so a click on a building's wall gives a point at its foot, not on the roof a few meters up.
- `SetDestination` is enough for agents (`NavAgent`). If a unit should go only where it can get to, check `Navigation.IsReachable(start, point)` first; an agent whose destination cannot be reached all the way walks as close as it can anyway (`NavStatus.Arrived` with the reason `Partial`).
- A player's character driven by input (`CharacterController` with prediction) is not an agent: the client and the server move it from input actions. For it the server (or a client with the mesh) computes `Navigation.FindPath(start, point, corners)`, and game code turns the direction to the next corner into movement input — like any other "autopilot".

## A path preview on the client

With the mesh on clients the same queries work on the client side, without asking the server — for a preview, not for decisions:

```csharp
Span<Vector3> corners = stackalloc Vector3[32];
int n = Navigation.FindPath(start, hit.Point, corners, out bool complete);
// draw a line through corners[0..n); complete == false: the destination cannot be reached all the way
```

The server computes its own path anyway: a client's mesh may differ (carving obstacles exist only on the server, for example).

## Pitfalls

- **A camera replicated from the server** (not `ClientOnly`) is drawn at an interpolated position, while `World.Get<Transform>` gives the last one received: the ray may be a fraction of a tick off what is on screen. Cameras are usually `ClientOnly`.
- **A client sees only the entities in its range** (interest management): `Physics.Raycast` does not hit moving entities far from the player, because the client does not have them. It always has the level (Static).
- **Without focus** (the window in the background, in the editor another window than Game) `Input.MousePosition` and the buttons read as zero: clicking into the Game view gives it the mouse.
