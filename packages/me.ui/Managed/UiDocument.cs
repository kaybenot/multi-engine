using System.Numerics;

namespace MultiEngine;

/// <summary>
/// Shows a UI document (a <c>.meui</c> made in the UI Builder) on a client: a menu or HUD over the
/// screen, or a panel at the entity in the 3D world (name plates, health bars). Client-side like
/// cameras: put it on a ClientOnly entity (Entity &gt; UI in the editor does), or create one from client
/// code with <see cref="Ui.Open"/>. C++: me::UiDocument (packages/me.ui/include/me/ui/UiComponents.h),
/// same name and layout.
/// </summary>
[Component("MultiEngine.UiDocument")]
public partial struct UiDocument : IComponent
{
    /// <summary>The document to show (a .meui), e.g. <c>UiDocuments.MainMenu.Asset</c>.</summary>
    [AssetType(AssetKind.UiDocument)]
    public AssetRef Document;
    /// <summary>A combination of <see cref="UiFlags"/> (as a number): hidden, world space, modal, ...</summary>
    public uint Flags;
    /// <summary>Drawing order: higher on top (and first to get the mouse).</summary>
    public int Order;
    /// <summary>The entity whose components bindings read (<c>{Health.current}</c>); none = this entity
    /// (or the local player with <see cref="UiFlags.SourcePlayer"/>).</summary>
    public EntityId Source;
    /// <summary>World space: meters per document unit (0.01: a 200-unit plate is 2 m wide).</summary>
    public float WorldScale;
    /// <summary>World space: where the document's bottom center sits, from the entity's position.</summary>
    public Vector3 WorldOffset;
    /// <summary>World space: hidden farther than this from the camera (0 = always shown).</summary>
    public float MaxDistance;
    /// <summary>
    /// Split screen: the camera whose part of the screen the document is in (its viewport, <c>Camera.SetViewport</c>).
    /// A screen-space document is laid out in that part as if it were the whole screen (each player's HUD); a world-space
    /// one is seen through that camera only. None: the whole screen, and world-space documents show in every part.
    /// </summary>
    public EntityId Camera;
    /// <summary>
    /// The local player whose gamepad navigates the document (<see cref="Input.Player(int)"/>: gamepad slot
    /// <c>Player</c>; player 0 also with the keyboard). -1 (the default): any gamepad and the keyboard.
    /// </summary>
    public int Player;
    /// <summary>A render texture (a <c>.rendertexture</c>) the document draws into instead of the screen: a
    /// monitor, a terminal or a sign in the world. The document gets the texture's size in pixels. Show the
    /// texture with a material on any mesh (a plane, a curved monitor, a character's tablet) and the pointer reaches
    /// the document where it hits that mesh. None = the screen (or the world, with <see cref="UiFlags.WorldSpace"/>).</summary>
    [AssetType(AssetKind.RenderTexture)]
    public AssetRef TargetTexture;
    /// <summary>
    /// With a <see cref="TargetTexture"/>: how often the document draws into it. 1 (the default) = every frame, 4 = every
    /// fourth frame, 0 = only when game code calls <see cref="RequestRender"/> (a sign that rarely changes). The texture
    /// keeps its last picture in between; documents with the same interval take turns. While the pointer is on the
    /// document, or a text field in it has the keyboard, it draws every frame, so hovering and typing stay smooth.
    /// </summary>
    public uint RenderInterval;
    /// <summary>Counts <see cref="RequestRender"/> calls: every change draws the document's texture in the next frame.</summary>
    public uint RenderRequest;

    /// <summary>Nothing to show yet, on the screen, bindings read this entity.</summary>
    public UiDocument()
    {
        Document = default;
        Flags = 0;
        Order = 0;
        Source = default;
        WorldScale = 0.01f;
        WorldOffset = new Vector3(0f, 2f, 0f);
        MaxDistance = 50f;
        Camera = default;
        Player = -1;
        TargetTexture = AssetRef.None;
        RenderInterval = 1;
        RenderRequest = 0;
    }

    /// <summary>
    /// Draws the document into its <see cref="TargetTexture"/> in the next frame, whatever its <see cref="RenderInterval"/>:
    /// <c>World.Get&lt;UiDocument&gt;(sign).RequestRender();</c>
    /// </summary>
    public void RequestRender() => RenderRequest++;

    /// <summary>
    /// Puts the document in one local player's part of a split screen: laid out in <paramref name="camera"/>'s viewport and
    /// navigated by that player's gamepad. <c>World.Get&lt;UiDocument&gt;(hud).ForPlayer(1, secondCamera);</c>
    /// </summary>
    /// <param name="player">The local player (0..3), as in <see cref="Input.Player(int)"/>.</param>
    /// <param name="camera">The player's camera (its viewport is the player's part of the screen).</param>
    public void ForPlayer(int player, EntityId camera)
    {
        Player = player;
        Camera = camera;
    }
}

/// <summary>How a <see cref="UiDocument"/> is shown (its <see cref="UiDocument.Flags"/>).</summary>
[Flags]
public enum UiFlags : uint
{
    /// <summary>On the screen, shown, taking the mouse over its controls.</summary>
    None = 0,
    /// <summary>Not drawn, takes no input (<see cref="Ui.Hide"/>).</summary>
    Hidden = 1u << 0,
    /// <summary>At the entity in the 3D world instead of over the screen.</summary>
    WorldSpace = 1u << 1,
    /// <summary>World space: the same size at every distance.</summary>
    ConstantSize = 1u << 2,
    /// <summary>Bindings read the local player's entity (the one this client owns): HUDs.</summary>
    SourcePlayer = 1u << 3,
    /// <summary>Never takes the mouse from the game (HUDs that only show).</summary>
    PassThrough = 1u << 4,
    /// <summary>While shown, the game gets no mouse, keyboard or gamepad (pause menus).</summary>
    Modal = 1u << 5,
    /// <summary>Shown only while the player uses the touch screen (<see cref="Input.LastDevice"/>): on-screen sticks and
    /// buttons, which a keyboard, mouse or gamepad player does not need to see.</summary>
    TouchOnly = 1u << 6,
    /// <summary>With a <see cref="UiDocument.TargetTexture"/>: the mouse and fingers reach the document also where a wall or
    /// another object is in front of its screen. Without it only what the player sees can be pressed.</summary>
    ThroughObjects = 1u << 7,
}
