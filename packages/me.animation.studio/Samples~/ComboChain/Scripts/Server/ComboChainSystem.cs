using System.Numerics;
using MultiEngine;

namespace Samples.ComboChain;

// Combo Chain - a sample of package me.animation.studio: three punches made in Animation Studio that play as one
// combo.
//
// Mannequin.gltf uses "Mannequin Rig.rig" (the humanoid template: elbow and knee hinges, ball joints at the
// shoulders and hips), so dragging a hand in the Studio bends the arm within those limits. Jab.clip, Cross.clip and
// Hook.clip were posed that way: a guard pose at the start and the end, the punch in between.
//
// The clips are chained: Cross follows Jab and Hook follows Cross (the Follows section of the Studio's inspector).
// Each clip marks an exit pose (the orange marker on the timeline), where the next one takes over, and has an entry
// variant made from the clip before it ("Make entry"): when Cross starts right after Jab, the game adds a short
// correction that turns Jab's pose at its exit into Cross's first frame, so the hand-over is smooth and Cross still
// starts from its own guard pose when it plays on its own. Open any of them and switch the timeline to Sequence to
// see and play the whole combo.
//
// Each clip also has a "ComboNext" gameplay event at its exit pose: this system plays the next punch there, and the
// "Hit" events say when a punch lands. Press Play: the mannequin throws the combo, rests a second, and starts again.
public sealed class ComboChainSystem : ServerSystem
{
    static readonly AssetRef s_mannequin = new(0x5c0b1a2e00000001);
    static readonly AssetRef[] s_combo = { new(0x5c0b1a2e00000003), new(0x5c0b1a2e00000004), new(0x5c0b1a2e00000005) };  // Jab, Cross, Hook

    EntityId _fighter;
    int _step;
    float _rest = -1f;
    int _hits;

    public override void OnStart()
    {
        foreach (var e in World.Query<Model>())
            if (World.Get<Model>(e).Mesh == s_mannequin)
            {
                _fighter = e;  // already created (the world outlives a hot reload)
                return;
            }

        var floor = World.Create();
        World.Add(floor, new Transform { Position = new Vector3(0, -0.1f, 0), Scale = new Vector3(6, 0.2f, 6) });
        World.Add(floor, new Model { Tint = 0xFF3A3530 });

        // the mannequin faces +Z (glTF); the engine's forward is -Z: turned around to face the camera
        _fighter = World.Create();
        World.Add(_fighter, new Transform { Yaw = MathF.PI });
        World.Add(_fighter, new Model { Mesh = s_mannequin });
        PlayStep(0);
    }

    public override void OnTick(float dt)
    {
        if (_rest < 0f) return;
        _rest -= dt;
        if (_rest < 0f) PlayStep(0);
    }

    void PlayStep(int step)
    {
        _step = step;
        // played once and held at the end; the transition from the punch before uses that clip's entry variant
        Animation.Play(_fighter, s_combo[step], 0.2f, 1f, loop: false);
    }

    [Handler]
    void OnAnimation(in AnimationEvent e)
    {
        if (e.Entity != _fighter) return;
        if (e.Name == "Hit") Log.Info($"[combo sample] hit {++_hits} ({e.Clip})");
        if (e.Name != "ComboNext") return;
        if (_step + 1 < s_combo.Length) PlayStep(_step + 1);
        else _rest = 1f;  // the last punch: rest, then start again
    }
}
