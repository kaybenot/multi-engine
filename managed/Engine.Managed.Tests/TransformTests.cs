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

    private static void PlacesFarAway()
    {
        // half a millimeter at a time, 1000 km away, where a float has steps of 6 cm
        bool nowhere = true;
        var place = nowhere ? WorldPosition.Zero : new Transform { Position = new Vector3(1, 2, 3) }.Position;  // (a Vector3 on one side does not compile: CS0172)
        Check(place == Vector3.Zero && place.Length() == 0f, "WorldPosition.Zero");
        var start = WorldPosition.FromDoubles(1_000_000.25, 2, -3_000_000.125);
        var t = new Transform { Position = start };
        for (int i = 0; i < 2000; i++) t.Position += new Vector3(0.0005f, 0, -0.0005f);
        Check(Near(t.Position - start, new Vector3(1, 0, -1)), "small steps far away add up");
        Check(Near(WorldPosition.Distance(t.Position, start), MathF.Sqrt(2)), "Distance is exact");
        Check(Near(WorldPosition.Lerp(start, t.Position, 0.5f) - start, new Vector3(0.5f, 0, -0.5f)), "Lerp is exact");

        // it reads and assigns like a Vector3
        Vector3 rounded = t.Position;
        Check(rounded.X == (float)t.Position.ToDoubles().X, "a Vector3 of it is the nearest one");
        t.Position.X = 5;
        Check(t.Position.ToDoubles().X == 5.0, "writing X means exactly that X");
        t.Position = new Vector3(7, 8, 9);
        // what games write with a Vector3 compiles and means the same
        Vector3 other = new(1, 2, 3);
        Check(t.Position != Vector3.Zero && Vector3.Zero != t.Position && !(t.Position == other), "compares with a Vector3");
        Check(2f * t.Position == new Vector3(14, 16, 18) && t.Position * other == new Vector3(7, 16, 27) && t.Position / 2f == new Vector3(3.5f, 4, 4.5f), "scales");
        Check(Vector3.Dot(t.Position, Vector3.UnitY) == 8 && (other - t.Position) == new Vector3(-6, -6, -6) && t.Position + other == new Vector3(8, 10, 12), "mixes");
        Check(-t.Position == new Vector3(-7, -8, -9) && t.Position.Equals(new Vector3(7, 8, 9)) && (true ? t.Position : other) == new Vector3(7, 8, 9), "negates, chooses");
        Check(t.Position == new Vector3(7, 8, 9) && t.Position.ToDoubles() == (7.0, 8.0, 9.0), "a Vector3 assigns");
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
