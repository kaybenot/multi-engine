using System;
using System.Numerics;
using MultiEngine;

namespace Samples.InteractionSandbox;

// Interaction Sandbox - the client: what a player sees.
//
// The contact of a blow or an arrow stops both parties elastically (Presentation.HitStop) until the result comes:
// the judging player has it at once (its client predicts it), a watcher a little later; nobody sees a result change.
// Arrows are drawn as small boxes where Projectiles.All says they are shown. The log says what happened, and whether
// this client predicted it. Try it with a bad network: Play settings > Simulated network (per client), or the
// net_simulate tool of the editor's MCP server; the Interaction Debugger window (Window > Network) shows every
// resolution, who judged it and when it saw the contact.
public sealed class SandboxClient : ClientSystem
{
    const int MaxArrows = 32;
    readonly EntityId[] _arrows = new EntityId[MaxArrows];
    readonly ProjectileView[] _views = new ProjectileView[MaxArrows];

    [Handler]
    void OnContact(in InteractionContact c)
    {
        Span<EntityId> parties = stackalloc EntityId[] { c.Source, c.Target };
        Presentation.HitStop(parties, 50, 220, c.Id);  // at least 50 ms, until the result, at most 220 ms
    }

    [Handler]
    void OnPredicted(in InteractionPredicted p) =>
        Log.Info($"[sandbox] {Name(p.Type)} on {p.Target}: {Outcomes.Name(p.Outcome)} (predicted at once)");

    [Handler]
    void OnResolved(in InteractionResolved r)
    {
        if (r.Predicted != 0 && r.Corrected == 0) return;  // the prediction was right: already said
        Log.Info($"[sandbox] {Name(r.Type)} on {r.Target}: {Outcomes.Name(r.Outcome)}{(r.Corrected != 0 ? " (corrected)" : "")}");
    }

    public override void OnTick(float dt)
    {
        int n = Math.Min(Projectiles.All(_views), MaxArrows);
        for (int i = 0; i < MaxArrows; i++)
        {
            bool shown = i < n && _views[i].Ended == 0;
            if (!shown)
            {
                if (World.IsAlive(_arrows[i])) World.Destroy(_arrows[i]);
                _arrows[i] = EntityId.None;
                continue;
            }
            if (!World.IsAlive(_arrows[i]))
            {
                _arrows[i] = World.Create();
                World.Add(_arrows[i], new Transform { Rotation = Quaternion.Identity, Scale = new Vector3(0.08f, 0.08f, 0.6f) });
                World.Add(_arrows[i], new Model { Tint = new Color32(250, 250, 250), Layers = 1 });
            }
            ref var t = ref World.Get<Transform>(_arrows[i]);
            t.Position = _views[i].Position;
            var v = _views[i].Velocity;
            if (v.LengthSquared() > 1e-4f) t.LookAt(t.Position + v);  // along its flight
        }
    }

    static string Name(uint type) => type == InteractionTypes.Arrow ? "arrow" : "blow";
}
