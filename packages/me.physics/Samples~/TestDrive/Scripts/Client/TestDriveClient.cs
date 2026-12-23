using System;
using System.Numerics;
using MultiEngine;

namespace Samples.TestDrive;

// Test Drive - the client: the controls of the own car or character, and a camera behind it.
public sealed class TestDriveClient : ClientSystem
{
    float _yaw;

    public override void OnTick(float dt)
    {
        var move = Input.Action("Player/Move").Vector;                 // X right, Y forward
        bool space = Input.Action("Player/Jump").IsPressed;

        // whoever owns a vehicle drives it: these controls work here at once, the engine sends them to the server
        var followed = EntityId.None;
        foreach (var car in World.Query<Vehicle>())
        {
            if (!Net.IsMine(car)) continue;
            World.Get<Vehicle>(car).SetControls(throttle: move.Y, steer: move.X, handbrake: space ? 1 : 0);
            followed = car;
        }
        bool driving = followed.IsValid;
        if (Input.WasPressed(Key.E)) Net.Send(new UseCar(GetIn: !driving));
        if (!driving)
        {
            followed = Net.OwnCharacter;
            var forward = new Vector3(-MathF.Sin(_yaw), 0, -MathF.Cos(_yaw));
            Net.SetMoveIntent(new Vector3(-forward.Z, 0, forward.X) * move.X + forward * move.Y, space);
        }
        var camera = Camera.FindActive(World);
        if (!camera.IsValid || !followed.IsValid || !Net.TryGetInterpolated(followed, out Transform target)) return;

        if (driving)  // behind the car, a moment later than it turns
            _yaw += MathF.IEEERemainder(target.Yaw - _yaw, 2 * MathF.PI) * MathF.Min(1, dt * 4);
        else
            _yaw -= move.X * dt * 1.5f;
        var back = new Vector3(MathF.Sin(_yaw), 0, MathF.Cos(_yaw));
        ref var view = ref World.Get<Transform>(camera);
        view.Position = target.Position + back * (driving ? 7.5f : 5f) + new Vector3(0, driving ? 2.8f : 3f, 0);
        view.LookAt(target.Position + new Vector3(0, 1.2f, 0));
    }
}
