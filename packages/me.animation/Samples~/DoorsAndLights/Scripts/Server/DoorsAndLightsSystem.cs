using System.Numerics;
using MultiEngine;

namespace Samples.DoorsAndLights;

// Doors and Lights - a sample of package me.animation: clips made in the editor's Animation window (no 3D
// program), animating fields of components instead of bones.
//
// DoorOpen.clip and DoorClose.clip (double-click one: the Animation window opens it) turn a door's hinge
// (its own Transform) and brighten or dim the lamp hanging on it. The lamp is a part of the door's tree
// (an Attachment) that the clips name by its AnimationTarget id, so the same clip plays on every door. At
// the end of each clip a gameplay event ("Opened" / "Closed") arrives here, on the server.
//
// Who computes what: the hinge's rotation and the lamp's intensity are replicated fields, so both the
// server and every client compute them from the clip - nothing is sent while a door moves. SignSwing.clip
// swings a sign; its track is set to "clients only" (a cosmetic motion the server does not even compute).
//
// Press Play: three doors open and close in turn; the console shows the events.
public sealed class DoorsAndLightsSystem : ServerSystem
{
    // the ids in the .clip.meta files: assets are referenced by id, so moving the files breaks nothing
    static readonly AssetRef s_open = new(0xd00a5a1e00000001);
    static readonly AssetRef s_close = new(0xd00a5a1e00000002);
    static readonly AssetRef s_swing = new(0xd00a5a1e00000003);
    // the id the clips' lamp track names (the Animation window gives a part a random one; here it is fixed)
    const ulong LampTarget = 0x1a3700000000d001;

    float _timer;
    int _next;

    public override void OnStart()
    {
        foreach (var e in World.Query<AnimationTarget>())
            if (World.Get<AnimationTarget>(e).Id == LampTarget) return;  // already created (the world outlives a hot reload)

        var floor = World.Create();
        World.Add(floor, new Transform { Position = new Vector3(0, -0.1f, 0), Scale = new Vector3(12, 0.2f, 6) });
        World.Add(floor, new Model { Tint = 0xFF3A3530 });

        for (int i = 0; i < 3; i++)
        {
            float x = (i - 1) * 3.5f;
            // the hinge: what the clip turns; the leaf and the lamp hang on it
            var hinge = World.Create();
            World.Add(hinge, new Transform { Position = new Vector3(x - 0.5f, 0, 0) });
            var leaf = World.Create();
            World.Add(leaf, new Transform { Scale = new Vector3(1, 2, 0.1f) });
            World.Add(leaf, new Model { Tint = 0xFF2D5C8A });
            World.Add(leaf, new Attachment(hinge, new Vector3(0.5f, 1, 0)));
            var lamp = World.Create();
            World.Add(lamp, new Transform());
            World.Add(lamp, new PointLight { Color = 0xFF7FC8FF, Intensity = 0, Range = 4, CastShadows = 0, ShadowStrength = 1 });
            World.Add(lamp, new Attachment(hinge, new Vector3(0.5f, 2.4f, 0.4f)));
            World.Add(lamp, new AnimationTarget { Id = LampTarget });   // the clips' lamp track drives this entity
            Animation.Play(hinge, s_close);  // closed: the clip's end holds the pose (it does not loop)

            // a sign above the door, swinging around its top
            var pivot = World.Create();
            World.Add(pivot, new Transform { Position = new Vector3(x, 3.2f, 0.3f) });
            var board = World.Create();
            World.Add(board, new Transform { Scale = new Vector3(0.9f, 0.4f, 0.05f) });
            World.Add(board, new Model { Tint = 0xFF8AB4C8 });
            World.Add(board, new Attachment(pivot, new Vector3(0, -0.35f, 0)));
            Animation.Play(pivot, s_swing, speed: 0.9f + 0.1f * i);
        }
        Log.Info($"[animation sample] 3 doors; opening takes {Animation.ClipLength(s_open):0.0} s, its event comes at {Animation.ClipEventTime(s_open, "Opened"):0.0} s");
    }

    public override void OnTick(float dt)
    {
        _timer += dt;
        if (_timer < 1.5f) return;
        _timer = 0;
        // the next door in turn: open it if it is closed, close it if it is open
        int i = 0;
        foreach (var hinge in World.Query<AnimationPlayer>())
        {
            ref var player = ref World.Get<AnimationPlayer>(hinge);
            if (player.Clips != s_open && player.Clips != s_close) continue;  // the signs, other animated entities
            if (i++ != _next) continue;
            Animation.Play(hinge, player.Clips == s_open ? s_close : s_open);
            break;
        }
        _next = (_next + 1) % 3;
    }

    // gameplay events of clips (the clip's event has "Gameplay (server)" ticked) come here
    [Handler]
    void OnAnimation(in AnimationEvent e)
    {
        if (e.Name == "Opened" || e.Name == "Closed") Log.Info($"[animation sample] door {e.Entity}: {e.Name} ({e.Clip})");
    }
}
