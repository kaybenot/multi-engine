using System.Numerics;
using MultiEngine;

namespace Samples.RetargetedMocap;

// Retargeted Mocap - a sample of package me.animation: motion capture (BVH) moved onto another skeleton,
// and an animator controller with layers.
//
// Walk.bvh is motion capture of a walk (a skeleton named like the CMU library's, in centimeters).
// Mannequin.gltf is a character with a skeleton named like Mixamo's, in another rest pose and with other
// proportions. Window > Animation > Retarget made Walk.clip from the first for the second (mode Humanoid:
// the bones found by name, the rest poses aligned, the hips scaled by the legs' length, the feet kept where
// the actor's were). Walk.retarget holds those settings: open it to redo or change it. Retargeting is
// offline: the game plays ordinary clips.
//
// Mannequin.animator plays Walk.clip on its base layer, waves the right arm on an "UpperBody" layer (an
// override layer masked to the upper body: the legs keep walking) and adds breathing on an additive layer.
//
// Press Play: one mannequin walks with the plain clip, the other through the controller; every few seconds
// the server turns the wave on or off with Animation.SetLayerWeight.
public sealed class RetargetedMocapSystem : ServerSystem
{
    static readonly AssetRef s_mannequin = new(0x3a2e0c4b00000001);
    static readonly AssetRef s_walk = new(0x3a2e0c4b00000003);
    static readonly AssetRef s_controller = new(0x3a2e0c4b00000006);

    float _timer;
    bool _waving = true;
    int _waves;

    public override void OnStart()
    {
        foreach (var e in World.Query<Model>())
            if (World.Get<Model>(e).Mesh == s_mannequin) return;  // already created (the world outlives a hot reload)

        var floor = World.Create();
        World.Add(floor, new Transform { Position = new Vector3(0, -0.1f, 0), Scale = new Vector3(8, 0.2f, 6) });
        World.Add(floor, new Model { Tint = 0xFF3A3530 });

        // the mannequin faces +Z (glTF); the engine's forward is -Z: turned around to face the camera
        var plain = World.Create();
        World.Add(plain, new Transform { Position = new Vector3(-1.2f, 0, 0), Yaw = MathF.PI });
        World.Add(plain, new Model { Mesh = s_mannequin });
        Animation.Play(plain, s_walk);  // the retargeted clip as it is

        var layered = World.Create();
        World.Add(layered, new Transform { Position = new Vector3(1.2f, 0, 0), Yaw = MathF.PI });
        World.Add(layered, new Model { Mesh = s_mannequin });
        Animation.UseController(layered, s_controller);  // walk + wave (upper body) + breathing (additive)

        Log.Info($"[animation sample] the retargeted walk lasts {Animation.ClipLength(s_walk):0.00} s");
    }

    public override void OnTick(float dt)
    {
        _timer += dt;
        if (_timer < 3f) return;
        _timer = 0;
        _waving = !_waving;
        foreach (var e in World.Query<Animator>())
            if (World.Get<Animator>(e).Controller == s_controller)
                Animation.SetLayerWeight(e, "UpperBody", _waving ? 1f : 0f);  // replicated: every client fades it the same way
    }

    // Wave.clip has a gameplay event at the top of each wave: it comes while the layer weighs more than 0
    [Handler]
    void OnAnimation(in AnimationEvent e)
    {
        if (e.Name == "WaveTop" && ++_waves % 4 == 1) Log.Info($"[animation sample] {_waves} waves so far");
    }
}
