using System;
using System.Numerics;
using MultiEngine;

namespace Samples.EndlessDigging;

// Endless Digging - the client: walking, a camera over the shoulder, and the shovel where it looks.
public sealed class DiggingClient : ClientSystem
{
    float _yaw, _wait;

    public override void OnTick(float dt)
    {
        var move = Input.Action("Player/Move").Vector;  // X right, Y forward
        var hero = Net.OwnCharacter;
        var forward = new Vector3(-MathF.Sin(_yaw), 0, -MathF.Cos(_yaw));
        Net.SetMoveIntent(new Vector3(-forward.Z, 0, forward.X) * move.X + forward * move.Y, Input.Action("Player/Jump").IsPressed);
        _yaw -= move.X * dt * 1.5f;

        var camera = Camera.FindActive(World);
        if (!camera.IsValid || !hero.IsValid || !Net.TryGetInterpolated(hero, out Transform me)) return;
        ref var view = ref World.Get<Transform>(camera);
        var eye = me.Position - forward * 4.5f + new Vector3(0, 3.4f, 0);
        eye.Y = MathF.Max(eye.Y, Terrain.SampleHeight(eye, eye.Y - 1) + 0.5f);  // not into a hillside
        view.Position = eye;
        view.LookAt(me.Position + forward * 3.5f);

        _wait -= dt;
        bool dig = Input.IsDown(MouseButton.Left), putBack = Input.IsDown(MouseButton.Right);
        if (_wait > 0 || !(dig || putBack)) return;
        _wait = 0.13f;
        if (Terrain.Raycast(eye, me.Position + forward * 3.5f - eye, 60, out var point, out _)) Net.Send(new Dig(point, putBack));
    }
}
