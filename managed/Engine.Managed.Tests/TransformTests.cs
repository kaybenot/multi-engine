using System.Numerics;
using MultiEngine;

namespace MultiEngine.Tests;

// Transform: the rotation is a quaternion, Yaw / Pitch / Roll / Forward / LookAt read and change it.
internal static partial class Program
{
    private static bool Near(float a, float b, float eps = 1e-4f) => MathF.Abs(a - b) < eps;
    private static bool Near(Vector3 a, Vector3 b, float eps = 1e-4f) => Vector3.Distance(a, b) < eps;

    private static void TransformRotation()
    {
        var t = new Transform();
        Check(t.Rotation == Quaternion.Identity && t.Scale == Vector3.One, "new Transform: no rotation, scale 1");
        Check(Near(t.Forward, -Vector3.UnitZ) && Near(t.Right, Vector3.UnitX) && Near(t.Up, Vector3.UnitY), "identity faces -Z");

        // angles round trip (the engine's order: yaw, then pitch, then roll)
        t.Rotation = Transform.FromYawPitchRoll(0.7f, -0.4f, 0.25f);
        Check(Near(t.Yaw, 0.7f) && Near(t.Pitch, -0.4f) && Near(t.Roll, 0.25f), "yaw / pitch / roll round trip");

        // a quarter turn of yaw faces -X, pitch looks up
        t = new Transform { Yaw = MathF.PI / 2 };
        Check(Near(t.Forward, -Vector3.UnitX), "yaw pi/2 faces -X");
        t.Pitch = 0.5f;
        Check(Near(t.Yaw, MathF.PI / 2) && Near(t.Pitch, 0.5f) && t.Forward.Y > 0.47f, "setting pitch keeps yaw, looks up");

        // yaw keeps growing (game code without wrapping): the same as the wrapped angle
        var a = new Transform();
        for (int i = 0; i < 100; i++) a.Yaw += 0.2f;
        float wrapped = MathF.IEEERemainder(20f, 2 * MathF.PI);
        Check(Near(a.Yaw, wrapped, 1e-3f), "yaw += x keeps turning past pi");

        // LookAt
        var cam = new Transform { Position = new Vector3(0, 5, 10) };
        cam.LookAt(Vector3.Zero);
        Check(Near(cam.Forward, Vector3.Normalize(-cam.Position)) && Near(cam.Roll, 0), "LookAt faces the target, no roll");
    }

    private static void AttachmentPlacement()
    {
        var parent = new Transform { Position = new Vector3(10, 0, 0), Yaw = MathF.PI / 2 };  // faces -X
        var child = new Transform { Position = new Vector3(9, 2, 0) };
        var a = Attachment.KeepingPlace(new EntityId(1), parent, child);
        Check(Near(a.LocalPosition, new Vector3(0, 2, -1)), "KeepingPlace: the offset in the parent's space");
        Check(Near(a.Place(parent, child).Position, child.Position), "Place puts it back where it was");
        parent.Position += new Vector3(0, 0, 5);
        parent.Yaw = 0;  // now faces -Z
        Check(Near(a.Place(parent, child).Position, new Vector3(10, 2, 4)), "it follows the parent's move and turn");
        Check(new Attachment().LocalRotation == Quaternion.Identity, "new Attachment: no rotation");
    }
}
