using System.Numerics;

namespace MultiEngine;

/// <summary>How a <see cref="Camera"/> projects the world onto the screen.</summary>
public enum CameraProjection : uint
{
    /// <summary>Things farther away look smaller (3D games).</summary>
    Perspective = 0,
    /// <summary>No perspective: sizes do not change with distance (strategy, isometric, 2D).</summary>
    Orthographic = 1,
}

/// <summary>
/// A view of the world. Built into the engine (C++: me::Camera, same name and layout). The client
/// draws what its camera entity sees, from the entity's <see cref="Transform"/> (looking along its
/// forward axis, -Z): move the entity to move the view (follow the player, orbit, cutscenes).
/// </summary>
/// <remarks>
/// <para>Cameras are client-side: each player has their own. Put one in the scene as a ClientOnly
/// entity (Entity &gt; Camera in the editor) or create it in a client system; nothing about it is
/// replicated. With several cameras the one with the highest <see cref="Priority"/> draws
/// (<see cref="FindActive"/>), so switching cameras is changing priorities.</para>
/// </remarks>
/// <example>
/// <code>
/// // a client system: keep the camera behind the player
/// var camera = Camera.FindActive(World);
/// ref var view = ref World.Get&lt;Transform&gt;(camera);
/// view.Position = playerPosition + new Vector3(0, 6, 10);
/// view.LookAt(playerPosition + Vector3.UnitY);
/// </code>
/// </example>
[Component("MultiEngine.Camera")]
public partial struct Camera : IComponent
{
    /// <summary>Perspective or orthographic.</summary>
    public CameraProjection Projection;
    /// <summary>Perspective: the vertical field of view in degrees.</summary>
    public float FieldOfView;
    /// <summary>Orthographic: half of the view's height in meters.</summary>
    public float OrthographicSize;
    /// <summary>Nothing closer than this (meters) is drawn.</summary>
    public float NearClip;
    /// <summary>Nothing farther than this (meters) is drawn.</summary>
    public float FarClip;
    /// <summary>With several cameras the highest priority draws.</summary>
    public int Priority;
    /// <summary>Background color where no sky is drawn (sRGB, packed as 0xAABBGGRR).</summary>
    public Color32 ClearColor;
    /// <summary>Which <see cref="Volume"/> layers affect this camera (bit mask, all by default).</summary>
    public uint VolumeLayers;
    /// <summary>
    /// The entity (its <see cref="EntityId.Value"/>) whose position picks box and sphere volumes; 0 = the camera itself.
    /// Third-person games set the local player here so zones (caves, interiors, underwater) follow the character:
    /// <c>camera.VolumeTrigger = player.Value;</c>
    /// </summary>
    public uint VolumeTrigger;

    /// <summary>Perspective, 60° field of view, 0.1–2000 m, priority 0, a dark grey background.</summary>
    public Camera()
    {
        Projection = CameraProjection.Perspective;
        FieldOfView = 60.0f;
        OrthographicSize = 5.0f;
        NearClip = 0.1f;
        FarClip = 2000.0f;
        Priority = 0;
        ClearColor = 0xFF241F1C;
        VolumeLayers = 0xFFFFFFFF;
        VolumeTrigger = 0;
    }

    /// <summary>The camera that draws: the highest <see cref="Priority"/> (ties: the oldest entity), or <see cref="EntityId.None"/>.</summary>
    /// <param name="world">The client's world.</param>
    public static EntityId FindActive(World world)
    {
        EntityId best = EntityId.None;
        int bestPriority = int.MinValue;
        foreach (var e in world.Query<Camera>())
        {
            if (!world.Has<Transform>(e)) continue;
            int p = world.Get<Camera>(e).Priority;
            if (!best.IsValid || p > bestPriority || (p == bestPriority && e.Value < best.Value))
            {
                best = e;
                bestPriority = p;
            }
        }
        return best;
    }

    /// <summary>
    /// The ray through a point of the screen, e.g. to find what is under the cursor:
    /// <c>camera.ScreenPointToRay(cameraTransform, Input.MousePosition, Input.ViewSize, out var origin, out var direction)</c>.
    /// </summary>
    /// <param name="transform">The camera entity's transform.</param>
    /// <param name="screenPoint">Pixels from the top-left corner of the view.</param>
    /// <param name="viewSize">The view's size in pixels (<see cref="Input.ViewSize"/>).</param>
    /// <param name="origin">Where the ray starts (on the near plane).</param>
    /// <param name="direction">Its direction (length 1).</param>
    public readonly void ScreenPointToRay(in Transform transform, Vector2 screenPoint, Vector2 viewSize, out Vector3 origin, out Vector3 direction)
    {
        float aspect = viewSize.Y > 0 ? viewSize.X / viewSize.Y : 1;
        float u = viewSize.X > 0 ? screenPoint.X / viewSize.X * 2 - 1 : 0;   // -1 left .. 1 right
        float v = viewSize.Y > 0 ? 1 - screenPoint.Y / viewSize.Y * 2 : 0;   // -1 bottom .. 1 top
        Vector3 forward = transform.Forward, right = transform.Right, up = transform.Up;
        // the renderer's limits (cameraView in me.render.universal): what is drawn is what the ray goes through
        float near = MathF.Max(NearClip, 0.001f);
        if (Projection == CameraProjection.Orthographic)
        {
            float half = MathF.Max(OrthographicSize, 0.001f);
            origin = transform.Position + right * (u * half * aspect) + up * (v * half) + forward * near;
            direction = forward;
            return;
        }
        float tan = MathF.Tan(Math.Clamp(FieldOfView, 1f, 179f) * MathF.PI / 360f);
        direction = Vector3.Normalize(forward + right * (u * tan * aspect) + up * (v * tan));
        origin = transform.Position + direction * near;
    }
}
