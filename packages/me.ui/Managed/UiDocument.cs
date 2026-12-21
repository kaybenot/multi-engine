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
    /// <summary>A render texture (a <c>.rendertexture</c>) the document draws into instead of the screen: a
    /// monitor, a terminal or a sign in the world. The document gets the texture's size in pixels. Show the
    /// texture with a material on the entity's Plane mesh and the pointer reaches the document where it hits
    /// the plane. None = the screen (or the world, with <see cref="UiFlags.WorldSpace"/>).</summary>
    [AssetType(AssetKind.RenderTexture)]
    public AssetRef TargetTexture;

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
        TargetTexture = AssetRef.None;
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
}
