# Tools along a curve

What is done along a [Spline](api:Spline): models placed every few meters, a model bent to the curve, and entities that move along it. The curve is an ordinary one from **Entity > Spline**, that of a road, or one made in code ([scripting](scripting.md)).

| Component | What it does | For |
|---|---|---|
| [SplineObjects](api:SplineObjects) | places a model every `Spacing` meters | posts, lamps, trees by a road, sleepers, fences |
| [SplineMesh](api:SplineMesh) | repeats a model and bends it to the curve | rails, guard rails, pipes, walls, bridges |
| [SplineFollow](api:SplineFollow) | moves its entity along the curve | platforms, trains, patrols, cameras |

In the editor: select a curve and choose **Entity > Along a Curve**. Without a selected curve a new one is made. The component names the entity with the curve in `Spline`, so a road can carry its lamps, both guard rails and a line of trees, each on an entity of its own. Without one it uses the curve of its own entity.

Placed and bent models are no entities. The server and every client work them out from the same few numbers, so a thousand posts cost the network nothing, and when the curve is moved they all follow.

**Who sees them.** Without a mark, an entity reaches a player only when they are near its position, which is not enough for a road a kilometer long. So the menu marks objects and bent models `Static`: every client loads them from the scene. Their curve must be `Static` then as well; the inspector says so and has a button. In code, where nothing can be `Static`, give both entities `AlwaysRelevant`.

## Usage example

A row of blocks along a curve, and a platform that goes along it and back:

```csharp
// Scripts/Server/TrackSystem.cs
using System.Numerics;
using MultiEngine;

namespace MyGame;

public sealed class TrackSystem : ServerSystem
{
    public override void OnStart()
    {
        var way = Splines.Create([new(0, 1, 0), new(12, 2, -8), new(25, 1, 0)]);
        World.Add(way, new AlwaysRelevant());

        // a cube every two meters
        var blocks = World.Create();
        World.Add(blocks, new Transform());
        World.Add(blocks, new AlwaysRelevant());
        World.Add(blocks, new SplineObjects { Spline = way, Mesh = BuiltinAssets.Cube, Spacing = 2, Align = SplineAlign.Along });

        // there and back in 10 seconds each, slowly at the ends
        var platform = World.Create();
        World.Add(platform, new Transform());
        World.Add(platform, new Model { Mesh = BuiltinAssets.Cube });
        World.Add(platform, new Collider { Shape = ColliderShape.Box, Size = Vector3.One });
        World.Add(platform, new RigidBody { Motion = BodyMotion.Kinematic });
        World.Add(platform, new SplineFollow { Spline = way, Duration = 10, Progress = Curve.Smooth((0, 0), (1, 1)), Mode = SplineFollowMode.PingPong });
    }
}
```

## Objects

- **Where.** `Spacing` is measured along the curve. It is changed a little so that the last object stands at the end of the curve; with `SplineToolFlags.KeepSpacing` it stays exact and the rest stays empty. `Start` and `End` leave meters empty, `Offset` moves everything to the right, up or back.
- **Turned.** `Upright` (the default) looks where the curve goes and stands straight, `Along` leans with it uphill and in its banks, `Keep` only uses `Rotation`.
- **Variety.** `ScaleMin` to `ScaleMax`, `RandomAlong`, `RandomAside` and `RandomYaw`. Another `Seed` gives another set; the same one always gives the same.
- **Collision.** A box or a capsule in each object. **Size From the Model** in the inspector measures it.

Objects keep to the curve, not to the ground: for posts by a road use the road's own curve, which lies on it.

## Bent models

A model bends where it has vertices. A plank with corners only at its ends stays straight between them, so give a long piece a few cuts along its length, or make it short. `Axis` says which way the model is long (Z or X), `Length` how many meters a piece takes (0: as many as the model has), and pieces are fitted to the curve unless `KeepSpacing` is set. `Offset` and `Scale` work across the curve. Materials and the simplified copies for the distance are those of the model.

`Collision = Box` puts boxes of `CollisionSize` along the curve, short where it bends and long where it is straight. Bodies and characters walk on them, and so do agents of the navigation mesh.

## Baked light

Objects and bent models shade and reflect light in a [bake](package:me.lightbaking) when the entity with their component is **Static**. Leave the marker off when the curve moves.

## Followers

- `Speed` in m/s (negative: backwards), or `Duration` in seconds from one end to the other. With a duration, `Progress` is a [Curve](api:Curve) of how far along it is (0 to 1) at which part of the time (0 to 1): draw it in the inspector for a train that brakes before the station.
- `Mode`: stop at the end, start again, or there and back. On a closed curve `Loop` goes round.
- `Run = Server` moves it for everybody. Give a platform a kinematic `RigidBody` and what stands on it rides along. `Run = Clients` lets every client move its own and sends nothing: cameras, birds, traffic in the distance.
- `Time` goes on by itself. Set it to put the entity somewhere, set `Paused` to 1 to stop it. `Time` is not sent, so a client that joins later starts its `Clients` followers from 0.
- `LookAt` keeps the entity turned to another one.

A camera that flies along a curve in 8 seconds and keeps a castle in view (in a client system):

```csharp
World.Add(camera, new SplineFollow
{
    Spline = way, Duration = 8, Progress = Curve.Smooth((0, 0), (1, 1)),
    Mode = SplineFollowMode.Once, Run = SplineFollowRun.Clients, LookAt = castle,
});
```

A follower needs the curve of another entity: its own would move with it. Do not send a client's follower along a curve that the server moves: the client sees that curve a little later than the server does.
