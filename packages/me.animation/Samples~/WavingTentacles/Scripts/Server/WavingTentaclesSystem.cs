using System.Numerics;
using MultiEngine;

namespace Samples.WavingTentacles;

// Waving Tentacles - the sample of package me.animation.
//
// Tentacle.gltf is a skinned model (6 bones) with two clips, "Wave" and "Curl". Dropped into
// Assets, the editor imports its skeleton and clips (select it: Inspector > Animation lists them).
// A skinned model is drawn like any Model; an AnimationPlayer makes it move. The server only sets
// which clip plays (a few bytes that replicate); every client poses the models itself and the
// render pipeline deforms them on the GPU.
//
// Press Play: five tentacles in a ring. Every few seconds each one switches clip, cross-fading.
public sealed class WavingTentaclesSystem : ServerSystem
{
    // the id in Tentacle.gltf.meta: assets are referenced by id, so moving the file breaks nothing
    static readonly AssetRef s_tentacle = new(0x7e47ac1e5a0f1a01);
    static readonly string[] s_clips = { "Wave", "Curl" };
    float _timer;
    int _round;

    public override void OnStart()
    {
        foreach (var e in World.Query<AnimationPlayer>())
            if (IsTentacle(e)) return;  // already created (the world outlives a hot reload)

        var floor = World.Create();
        World.Add(floor, new Transform { Position = new Vector3(0, -0.2f, 0), Scale = new Vector3(8, 0.2f, 8) });
        World.Add(floor, new Model { Tint = 0xFF3A3530 });

        for (int i = 0; i < 5; i++)
        {
            float a = i * MathF.Tau / 5;
            var tentacle = World.Create();
            World.Add(tentacle, new Transform { Position = new Vector3(MathF.Cos(a) * 2.2f, 0, MathF.Sin(a) * 2.2f), Yaw = -a });
            World.Add(tentacle, new Model { Mesh = s_tentacle });
            // speeds differ a little, so the ring does not move in lockstep
            Animation.Play(tentacle, s_clips[i % 2], speed: 0.8f + 0.1f * i);
        }
        // the server never poses models, but it knows how long clips are (e.g. to time a hit)
        Log.Info($"[animation sample] 5 tentacles; Wave lasts {Animation.ClipLength(s_tentacle, "Wave"):0.0} s, Curl {Animation.ClipLength(s_tentacle, "Curl"):0.0} s");
    }

    // one of this sample's tentacles (and not some other animated model of the scene)
    public static bool IsTentacle(EntityId e) => CurrentWorld.World.TryGet<Model>(e, out var model) && model.Mesh == s_tentacle;

    public override void OnTick(float dt)
    {
        _timer += dt;
        if (_timer < 4f) return;
        _timer = 0;
        _round++;
        int i = 0;
        foreach (var tentacle in World.Query<AnimationPlayer>())
        {
            if (!IsTentacle(tentacle)) continue;  // other animated models in the scene are not ours
            // every round, a different half of the ring switches clip (0.5 s cross-fade)
            if ((i + _round) % 2 == 0)
            {
                string current = World.Get<AnimationPlayer>(tentacle).Clip;
                Animation.Play(tentacle, current == "Wave" ? "Curl" : "Wave", fade: 0.5f, speed: World.Get<AnimationPlayer>(tentacle).Speed);
            }
            i++;
        }
    }
}
