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
/// What a <see cref="Camera"/> draws besides the objects, their materials, the lights and the sky (<see cref="Camera.Effects"/>).
/// Leaving something out makes the camera cheaper: mirrors, monitors and minimaps rarely need everything the player's view has.
/// </summary>
/// <remarks>
/// A flag only allows an effect: what the game's quality level or the map has off stays off. Start from
/// <see cref="Medium"/> or <see cref="Low"/> and add what the picture needs:
/// <c>camera.Effects = CameraEffects.Low | CameraEffects.SunShadows;</c>
/// </remarks>
[Flags]
public enum CameraEffects : uint
{
    /// <summary>Only the objects with their materials, the lights without shadows and the sky.</summary>
    None = 0,
    /// <summary>Shadows of the main light, contact shadows included: usually the largest part of a camera's cost.</summary>
    SunShadows = 1 << 0,
    /// <summary>Shadows of point, spot and area lights.</summary>
    LocalShadows = 1 << 1,
    /// <summary>Ambient occlusion.</summary>
    AmbientOcclusion = 1 << 2,
    /// <summary>Screen-space global illumination.</summary>
    GlobalIllumination = 1 << 3,
    /// <summary>Screen-space reflections.</summary>
    Reflections = 1 << 4,
    /// <summary>Volumetric fog; without it the height fog is computed per pixel, with no light shafts.</summary>
    VolumetricFog = 1 << 5,
    /// <summary>Volumetric clouds; without them only the flat cloud layer.</summary>
    VolumetricClouds = 1 << 6,
    /// <summary>Bloom, color grading and lens effects. Exposure and tonemapping always run.</summary>
    PostProcessing = 1 << 7,
    /// <summary>Depth of field.</summary>
    DepthOfField = 1 << 8,
    /// <summary>Motion blur.</summary>
    MotionBlur = 1 << 9,
    /// <summary>The quality level's temporal or multisample anti-aliasing; without it FXAA, which costs far less, takes their place.</summary>
    AntiAliasing = 1 << 10,
    /// <summary>A cheap picture: objects, lights without shadows, sky, FXAA. The same as <see cref="None"/>.</summary>
    Low = None,
    /// <summary>A picture close to the player's for less: <see cref="Low"/> with the main light's shadows, clouds and post-processing.</summary>
    Medium = SunShadows | VolumetricClouds | PostProcessing,
    /// <summary>Everything the game's quality level has (the default), also effects added to the engine later.</summary>
    All = 0xFFFFFFFF,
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
/// <para>A camera with a <see cref="TargetTexture"/> draws into that render texture instead of the screen, before
/// the screen: materials and UI images that use the texture show its picture (mirrors, monitors of security cameras,
/// minimaps). It draws every frame unless <see cref="RenderInterval"/> says otherwise: every Nth frame, or only when
/// game code calls <see cref="RequestRender"/>. A camera with a smaller <see cref="SetViewport">viewport</see> draws only that
/// part of the screen, over the full-screen camera: two or four of them make split screen, a small one a
/// picture in picture.</para>
/// <para>Every camera draws with the game's quality level. <see cref="Effects"/> and <see cref="RenderScale"/> make one
/// cheaper than that: <c>camera.Effects = CameraEffects.Low;</c> for a monitor in the background.</para>
/// </remarks>
/// <example>
/// <code>
/// // a client system: keep the camera behind the player
/// var camera = Camera.FindActive(World);
/// ref var view = ref World.Get&lt;Transform&gt;(camera);
/// view.Position = playerPosition + new Vector3(0, 6, 10);
/// view.LookAt(playerPosition + Vector3.UnitY);
///
/// // split screen for two local players: the left and the right half
/// ref var left = ref World.Get&lt;Camera&gt;(playerOneCamera);
/// left.SetViewport(0, 0, 0.5f, 1);
/// ref var right = ref World.Get&lt;Camera&gt;(playerTwoCamera);
/// right.SetViewport(0.5f, 0, 0.5f, 1);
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
    /// <summary>Where on the screen the camera draws: the left edge of its viewport (0..1 of the screen's width, 0 = left).</summary>
    public float ViewportX;
    /// <summary>The top edge of the viewport (0..1 of the screen's height, 0 = top).</summary>
    public float ViewportY;
    /// <summary>The viewport's width (0..1 of the screen's width; 1 with <see cref="ViewportHeight"/> 1: the whole screen).</summary>
    public float ViewportWidth;
    /// <summary>The viewport's height (0..1 of the screen's height).</summary>
    public float ViewportHeight;
    /// <summary>
    /// A render texture (.rendertexture) the camera draws into instead of the screen; <see cref="AssetRef.None"/>:
    /// the screen. Use the texture in a material or a UI image to show the picture. Such a camera is never the
    /// active one (<see cref="FindActive"/>): it does not take the screen, the audio listener or map streaming.
    /// </summary>
    [AssetType(AssetKind.RenderTexture)] public AssetRef TargetTexture;
    /// <summary>
    /// With a <see cref="TargetTexture"/>: how often the camera draws into it. 1 (the default) = every frame, 3 = every
    /// third frame (a security monitor at 20 fps costs a third), 0 = only when game code calls <see cref="RequestRender"/>
    /// (a minimap redrawn when something on it changed). The texture keeps its last picture in between. Cameras with the
    /// same interval take turns, so four monitors at interval 4 draw one a frame.
    /// </summary>
    public uint RenderInterval;
    /// <summary>Counts <see cref="RequestRender"/> calls: every change draws the camera's texture in the next frame.</summary>
    public uint RenderRequest;
    /// <summary>
    /// What the camera draws of what the game's quality level allows; <see cref="CameraEffects.All"/> (the default): all of
    /// it. <see cref="CameraEffects.Medium"/> and <see cref="CameraEffects.Low"/> are ready-made cheaper levels for
    /// <see cref="TargetTexture"/> cameras and small parts of the screen.
    /// </summary>
    public CameraEffects Effects;
    /// <summary>
    /// Multiplies the quality level's render scale: 0.5 draws half the pixels in each direction and scales the picture up,
    /// 2 draws twice as many (sharper, four times the pixels). 1 is the default.
    /// </summary>
    public float RenderScale;

    /// <summary>Perspective, 60° field of view, 0.1–2000 m, priority 0, a dark grey background, the whole screen.</summary>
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
        ViewportX = 0;
        ViewportY = 0;
        ViewportWidth = 1;
        ViewportHeight = 1;
        TargetTexture = AssetRef.None;
        RenderInterval = 1;
        RenderRequest = 0;
        Effects = CameraEffects.All;
        RenderScale = 1;
    }

    /// <summary>
    /// Draws the camera's <see cref="TargetTexture"/> in the next frame, whatever its <see cref="RenderInterval"/>:
    /// <c>World.Get&lt;Camera&gt;(minimap).RequestRender();</c>
    /// </summary>
    public void RequestRender() => RenderRequest++;

    /// <summary>
    /// The part of the screen the camera draws, in 0..1 of the screen from its top-left corner:
    /// <c>SetViewport(0, 0, 0.5f, 1)</c> is the left half. The screen shows the highest-priority camera with the
    /// whole screen, and over it every camera with a smaller viewport, lower priority first.
    /// </summary>
    /// <param name="x">Left edge (0 = the screen's left).</param>
    /// <param name="y">Top edge (0 = the screen's top).</param>
    /// <param name="width">Width (1 = the screen's).</param>
    /// <param name="height">Height (1 = the screen's).</param>
    public void SetViewport(float x, float y, float width, float height)
    {
        ViewportX = x;
        ViewportY = y;
        ViewportWidth = width;
        ViewportHeight = height;
    }

    /// <summary>True when the camera draws on the whole screen (no <see cref="TargetTexture"/>, viewport 0, 0, 1, 1).</summary>
    public readonly bool FillsScreen =>
        !TargetTexture.IsValid && ViewportX <= 1e-4f && ViewportY <= 1e-4f && ViewportX + ViewportWidth >= 1 - 1e-4f && ViewportY + ViewportHeight >= 1 - 1e-4f;

    /// <summary>
    /// The camera that draws: the highest <see cref="Priority"/> (ties: the oldest entity) of the cameras that draw on
    /// the screen (not into a <see cref="TargetTexture"/>), or <see cref="EntityId.None"/>.
    /// </summary>
    /// <param name="world">The client's world.</param>
    public static EntityId FindActive(World world)
    {
        EntityId best = EntityId.None;
        int bestPriority = int.MinValue;
        foreach (var e in world.Query<Camera>())
        {
            if (!world.Has<Transform>(e)) continue;
            ref readonly var camera = ref world.Get<Camera>(e);
            if (camera.TargetTexture.IsValid) continue;  // draws into a texture, not on the screen
            int p = camera.Priority;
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
    /// A camera with a smaller viewport (split screen) takes the point on the whole screen too: the ray goes
    /// through it as that camera shows it (a point outside its part of the screen gives a ray outside its view).
    /// </summary>
    /// <param name="transform">The camera entity's transform.</param>
    /// <param name="screenPoint">Pixels from the top-left corner of the view.</param>
    /// <param name="viewSize">The view's size in pixels (<see cref="Input.ViewSize"/>).</param>
    /// <param name="origin">Where the ray starts (on the near plane).</param>
    /// <param name="direction">Its direction (length 1).</param>
    public readonly void ScreenPointToRay(in Transform transform, Vector2 screenPoint, Vector2 viewSize, out Vector3 origin, out Vector3 direction)
    {
        // the camera's part of the screen (the whole screen for most cameras), clamped like the renderer does
        float vx = Math.Clamp(ViewportX, 0f, 1f), vy = Math.Clamp(ViewportY, 0f, 1f);
        float vw = Math.Clamp(ViewportWidth, 0f, 1f - vx), vh = Math.Clamp(ViewportHeight, 0f, 1f - vy);
        if (TargetTexture.IsValid || vw <= 0 || vh <= 0) { vx = vy = 0; vw = vh = 1; }
        float aspect = viewSize.Y > 0 ? viewSize.X * vw / (viewSize.Y * vh) : 1;
        float u = viewSize.X > 0 ? (screenPoint.X / viewSize.X - vx) / vw * 2 - 1 : 0;   // -1 left .. 1 right
        float v = viewSize.Y > 0 ? 1 - (screenPoint.Y / viewSize.Y - vy) / vh * 2 : 0;   // -1 bottom .. 1 top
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
