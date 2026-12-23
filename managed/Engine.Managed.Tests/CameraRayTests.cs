using System.Numerics;
using MultiEngine;

namespace MultiEngine.Tests;

// Camera.ScreenPointToRay: the ray through a pixel matches what the renderer projects there
// (package me.rendering; the start of click-to-world: cursor -> ray -> Physics / Navigation.Raycast).
internal static partial class Program
{
    private static void CameraScreenRay()
    {
        var camera = new Camera { FieldOfView = 60, NearClip = 0.1f };
        var t = new Transform { Position = new Vector3(3, 10, 7) };
        t.LookAt(new Vector3(3, 0, -5));
        var view = new Vector2(1600, 900);

        // the middle of the screen: the camera's forward axis, starting on the near plane
        camera.ScreenPointToRay(t, view * 0.5f, view, out var o, out var d);
        Check(Near(d, t.Forward) && Near(o, t.Position + t.Forward * 0.1f), "center of the screen = camera forward");

        // a corner: the vertical half angle is FOV / 2, the horizontal one follows the aspect ratio
        camera.ScreenPointToRay(t, new Vector2(1600, 0), view, out _, out d);  // top right
        float up = Vector3.Dot(d, t.Up), right = Vector3.Dot(d, t.Right), forward = Vector3.Dot(d, t.Forward);
        float tan = MathF.Tan(30f * MathF.PI / 180f);
        Check(Near(up / forward, tan) && Near(right / forward, tan * 16f / 9f), "corners follow the field of view and the aspect ratio");

        // projecting the hit point with the same view and perspective as the renderer lands on the pixel
        var target = t.Position + d * 25f;
        var viewMatrix = Matrix4x4.CreateLookAt(t.Position, t.Position + t.Forward, t.Up);
        var projection = Matrix4x4.CreatePerspectiveFieldOfView(60f * MathF.PI / 180f, 16f / 9f, 0.1f, 1000f);
        var clip = Vector4.Transform(Vector4.Transform(new Vector4(target, 1), viewMatrix), projection);
        float px = (clip.X / clip.W * 0.5f + 0.5f) * 1600f, py = (1 - (clip.Y / clip.W * 0.5f + 0.5f)) * 900f;
        Check(Near(px, 1600f, 0.05f) && Near(py, 0f, 0.05f), "the ray's points project back onto the pixel");

        // orthographic: parallel rays, offset by OrthographicSize (half height) * aspect
        var ortho = new Camera { Projection = CameraProjection.Orthographic, OrthographicSize = 5, NearClip = 0.1f };
        ortho.ScreenPointToRay(t, new Vector2(0, 450), view, out var oLeft, out var dLeft);  // left middle
        ortho.ScreenPointToRay(t, view * 0.5f, view, out var oCenter, out var dCenter);
        Check(Near(dLeft, t.Forward) && Near(dCenter, t.Forward) && Near(Vector3.Dot(oCenter - oLeft, t.Right), 5f * 16f / 9f), "orthographic rays are parallel");

        // the renderer's limits: a field of view of 0 is drawn as 1 degree, and so is the ray
        var narrow = new Camera { FieldOfView = 0, NearClip = 0 };
        narrow.ScreenPointToRay(t, new Vector2(800, 0), view, out var oNarrow, out d);
        float half = MathF.Atan(Vector3.Dot(d, t.Up) / Vector3.Dot(d, t.Forward)) * 180f / MathF.PI;
        Check(Near(half, 0.5f, 1e-3f) && Vector3.Distance(oNarrow, t.Position) > 0, "field of view and near plane clamped like the renderer");

        // split screen: a camera with the right half of the screen takes points of the whole screen; the middle of
        // its half is its forward axis, its own aspect ratio is half the screen's
        var rightHalf = new Camera { FieldOfView = 60, NearClip = 0.1f };
        rightHalf.SetViewport(0.5f, 0, 0.5f, 1);
        Check(!rightHalf.FillsScreen && camera.FillsScreen, "a viewport smaller than the screen");
        rightHalf.ScreenPointToRay(t, new Vector2(1200, 450), view, out _, out d);
        Check(Near(d, t.Forward), "the middle of the camera's part of the screen = its forward axis");
        rightHalf.ScreenPointToRay(t, new Vector2(1600, 0), view, out _, out d);  // its top right corner
        up = Vector3.Dot(d, t.Up);
        float rightward = Vector3.Dot(d, t.Right);
        forward = Vector3.Dot(d, t.Forward);
        Check(Near(up / forward, tan) && Near(rightward / forward, tan * 8f / 9f), "a viewport's corners follow its own aspect ratio");
        // a camera that draws into a render texture does not take the screen: its whole picture
        var monitor = new Camera { FieldOfView = 60, NearClip = 0.1f, TargetTexture = new AssetRef(42) };
        Check(!monitor.FillsScreen, "a camera with a target texture does not draw on the screen");
        Check(monitor.Effects == CameraEffects.All && monitor.RenderScale == 1, "a new camera draws everything the quality level has");
        Check((CameraEffects.All & CameraEffects.Medium) == CameraEffects.Medium && !CameraEffects.Medium.HasFlag(CameraEffects.LocalShadows) &&
              CameraEffects.Low == CameraEffects.None && (uint)CameraEffects.Medium == 193, "the camera's ready-made levels");
    }
}
