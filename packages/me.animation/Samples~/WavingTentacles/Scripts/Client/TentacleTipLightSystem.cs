using System.Collections.Generic;
using System.Numerics;
using MultiEngine;

namespace Samples.WavingTentacles;

// Bones on the client: a small glowing light that rides on the tip of every tentacle. It is a
// client-local entity (never replicated), moved each frame to where Animation.TryGetBone says the
// last bone ("Bone5") is in the pose this client shows. The same pattern attaches a sword to a hand
// or a camera to a head.
public sealed class TentacleTipLightSystem : ClientSystem
{
    static readonly AssetRef s_tentacle = new(0x7e47ac1e5a0f1a01);  // Tentacle.gltf
    readonly Dictionary<EntityId, EntityId> _lights = new();

    readonly List<EntityId> _gone = new();

    public override void OnTick(float dt)
    {
        // tentacles that left this client's view take their light with them
        _gone.Clear();
        foreach (var (tentacle, light) in _lights)
            if (!World.IsAlive(tentacle)) _gone.Add(tentacle);
        foreach (var tentacle in _gone)
        {
            if (World.IsAlive(_lights[tentacle])) World.Destroy(_lights[tentacle]);
            _lights.Remove(tentacle);
        }

        foreach (var tentacle in World.Query<AnimationPlayer>())
        {
            if (!World.TryGet<Model>(tentacle, out var model) || model.Mesh != s_tentacle) continue;  // only the sample's tentacles
            if (!_lights.TryGetValue(tentacle, out var light) || !World.IsAlive(light))
            {
                light = World.Create();
                World.Add(light, new Transform { Scale = new Vector3(0.08f) });
                World.Add(light, new Model { Tint = 0xFF66E0FF, Flags = Model.FlagNoShadowCasting });
                World.Add(light, new PointLight { Color = 0xFF66E0FF, Intensity = 1.9e6f /* lumens */, Range = 2.5f });
                _lights[tentacle] = light;
            }
            if (Animation.TryGetBone(tentacle, "Bone5", out var position, out var rotation))
            {
                ref var t = ref World.Get<Transform>(light);
                // a little beyond the bone's origin, along the bone (its local +Y)
                t.Position = position + Vector3.Transform(new Vector3(0, 0.35f, 0), rotation);
            }
        }
    }
}
