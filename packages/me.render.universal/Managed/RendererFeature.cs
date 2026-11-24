using System.Numerics;

namespace MultiEngine.Rendering;

/// <summary>When in the frame a renderer feature runs (the same points as the C++ pipeline).</summary>
public enum InjectionPoint
{
    /// <summary>First thing in the frame.</summary>
    BeforeRendering,
    /// <summary>Before the shadow maps are drawn.</summary>
    BeforeShadows,
    /// <summary>After the shadow maps.</summary>
    AfterShadows,
    /// <summary>Before the opaque objects (the camera targets are cleared by the first pass that draws into them).</summary>
    BeforeOpaque,
    /// <summary>After the opaque objects: the depth is complete for them (outlines, decals, x-ray).</summary>
    AfterOpaque,
    /// <summary>Before transparent objects.</summary>
    BeforeTransparent,
    /// <summary>After transparent objects.</summary>
    AfterTransparent,
    /// <summary>The image is complete: post-processing effects.</summary>
    BeforePostProcessing,
    /// <summary>After post-processing.</summary>
    AfterPostProcessing,
    /// <summary>Last thing in the frame.</summary>
    AfterRendering,
}

/// <summary>Which objects <see cref="RenderContext.DrawRenderers"/> draws.</summary>
public enum RenderQueue
{
    /// <summary>Opaque materials.</summary>
    Opaque,
    /// <summary>Transparent materials (back to front).</summary>
    Transparent,
    /// <summary>Both.</summary>
    All,
}

/// <summary>Depth comparison (same values as the Shader Graph's Depth test setting).</summary>
public enum DepthTest
{
    /// <summary>Drawn where nearer or equal (the default).</summary>
    LessEqual,
    /// <summary>Drawn where nearer.</summary>
    Less,
    /// <summary>Drawn where exactly as near.</summary>
    Equal,
    /// <summary>Drawn where farther or equal.</summary>
    GreaterEqual,
    /// <summary>Drawn where something is in front: objects seen through walls.</summary>
    Greater,
    /// <summary>Drawn where not equal.</summary>
    NotEqual,
    /// <summary>Always drawn, on top of everything.</summary>
    Always,
    /// <summary>Never drawn.</summary>
    Never,
}

/// <summary>Which faces are drawn (overrides the material's Render face).</summary>
public enum CullMode
{
    /// <summary>Front faces only.</summary>
    Back,
    /// <summary>Back faces only (e.g. inflated outlines).</summary>
    Front,
    /// <summary>Both sides.</summary>
    Off,
}

/// <summary>Pixel formats of textures a feature creates.</summary>
public enum TextureFormat
{
    /// <summary>8 bits per channel, like the camera image.</summary>
    RGBA8 = 37,
    /// <summary>One 8-bit channel (masks).</summary>
    R8 = 9,
    /// <summary>16-bit floats (HDR, bloom).</summary>
    RGBA16Float = 97,
    /// <summary>Two 16-bit floats.</summary>
    RG16Float = 83,
    /// <summary>One 32-bit float.</summary>
    R32Float = 100,
}

/// <summary>The engine's built-in full-screen effects (also in Full Screen Pass > Effect).</summary>
public enum BuiltinEffect
{
    /// <summary>Copies the source.</summary>
    Copy,
    /// <summary>Removes color (_Intensity 0..1).</summary>
    Grayscale,
    /// <summary>Negative image.</summary>
    Invert,
    /// <summary>Old photo tone.</summary>
    Sepia,
    /// <summary>Darker corners.</summary>
    Vignette,
}

/// <summary>
/// A renderer feature in C#: extra passes of the Universal Render Pipeline (post-processing,
/// outlines, objects seen through walls, ...). Public fields become its settings in Project
/// Settings > Rendering > Renderer Features, where it is added like the built-in ones.
/// Put the class in Scripts/Client (renderer features run where there is rendering: game clients
/// and the editor).
/// </summary>
/// <remarks>
/// <see cref="Record"/> runs once per frame and camera at the feature's injection point. It
/// describes passes (a few calls); the engine records the GPU commands in C++, so a C# feature is as
/// fast as a C++ one. Fields: float (<see cref="RangeAttribute"/> for a slider), int, bool, enums,
/// <see cref="Vector4"/> with <see cref="ColorAttribute"/>, <see cref="AssetRef"/> (a material),
/// uint with <see cref="LayerMaskAttribute"/>, string.
/// </remarks>
/// <example>
/// <code>
/// [RendererFeature("Damage Flash", InjectionPoint.BeforePostProcessing, Description = "Tints the screen red.")]
/// public sealed class DamageFlash : RendererFeature
/// {
///     [Range(0, 1)] public float Strength = 0.5f;
///     Material? _effect;
///
///     protected override void Create(Renderer renderer) =&gt; _effect = renderer.CreateEffect(BuiltinEffect.Sepia);
///     public override void Record(RenderContext ctx)
///     {
///         _effect!.SetFloat("_Intensity", Strength);
///         ctx.FullScreen("Damage Flash", _effect, ctx.CameraColor, ctx.CameraColor);
///     }
/// }
/// </code>
/// </example>
public abstract class RendererFeature
{
    /// <summary>The entry's name in Project Settings (use it to name passes).</summary>
    public string Name { get; internal set; } = "";

    /// <summary>Once before the first <see cref="Record"/>: create materials and other GPU objects.</summary>
    /// <param name="renderer">The renderer this instance belongs to (one instance per renderer: scene view, game, previews).</param>
    protected internal virtual void Create(Renderer renderer) { }

    /// <summary>The instance is no longer used (settings changed, scripts reloaded, the view closed). Materials created by it are freed automatically.</summary>
    protected internal virtual void Destroy() { }

    /// <summary>The settings changed (fields are already updated).</summary>
    protected internal virtual void OnSettingsChanged() { }

    /// <summary>Adds the feature's passes to this frame.</summary>
    /// <param name="ctx">The frame being built.</param>
    public abstract void Record(RenderContext ctx);

    /// <summary>
    /// The shader warm-up (under the loading screen, after <see cref="Create"/>): declare what <see cref="Record"/> draws with,
    /// so its pipelines are compiled before the first frame that shows the feature. Needed when the feature draws objects with
    /// another depth test, cull mode or material (<see cref="RenderContext.DrawRenderers"/>) or a full-screen material: each
    /// of those is a pipeline of its own, compiled the first time it is drawn (a stutter on a player's first run) unless it is
    /// declared here with the same settings.
    /// </summary>
    /// <param name="ctx">What to warm up.</param>
    /// <example>
    /// <code>
    /// public override void Prewarm(PrewarmContext ctx)
    /// {
    ///     ctx.DrawRenderers(new DrawRenderersSettings(RenderQueue.Opaque) { DepthTest = DepthTest.Greater, DepthWrite = false });
    ///     ctx.FullScreen(_effect!);
    /// }
    /// </code>
    /// </example>
    public virtual void Prewarm(PrewarmContext ctx) { }
}

/// <summary>
/// The shader warm-up as a renderer feature sees it (<see cref="RendererFeature.Prewarm"/>): the same calls as
/// <see cref="RenderContext"/>, with formats in place of the frame's textures. Each call makes the pipelines the
/// matching <see cref="RenderContext"/> call will use; they compile in the background.
/// </summary>
public readonly unsafe struct PrewarmContext
{
    private readonly void* _warm;
    internal PrewarmContext(void* warm) => _warm = warm;

    /// <summary>The renderer (to create materials).</summary>
    public Renderer Renderer => new((nint)Native.meRenderPrewarmRenderer(_warm));
    /// <summary>Where in the frame the feature runs.</summary>
    public InjectionPoint InjectionPoint => (InjectionPoint)Native.meRenderPrewarmInjectionPoint(_warm);

    /// <summary>
    /// <see cref="RenderContext.DrawRenderers"/> with these settings into the camera targets (the settings' textures are not read).
    /// With <see cref="DrawRenderersSettings.OverrideMaterial"/>: that material's pipeline; else every material of the queue gets
    /// the variant, the ones loaded now and the ones the warm-up loads later (a map's).
    /// </summary>
    /// <param name="settings">The settings <see cref="RendererFeature.Record"/> uses.</param>
    public void DrawRenderers(in DrawRenderersSettings settings) => DrawRenderers(settings, -1);

    /// <summary><see cref="RenderContext.DrawRenderers"/> into a color texture of the feature's own (and the camera depth unless <see cref="DrawRenderersSettings.NoDepth"/>).</summary>
    /// <param name="settings">The settings <see cref="RendererFeature.Record"/> uses.</param>
    /// <param name="color">The format of the color texture (<see cref="RenderContext.CreateTexture"/>).</param>
    public void DrawRenderers(in DrawRenderersSettings settings, TextureFormat color) => DrawRenderers(settings, (int)color);

    /// <summary><see cref="RenderContext.FullScreen"/> of a full-screen material into the camera image.</summary>
    /// <param name="material">A full-screen material.</param>
    public void FullScreen(Material material) => Native.meRenderPrewarmFullScreen(_warm, material.Handle, -1);

    /// <summary><see cref="RenderContext.FullScreen"/> of a full-screen material into a texture of the feature's own.</summary>
    /// <param name="material">A full-screen material.</param>
    /// <param name="destination">The format of the destination texture.</param>
    public void FullScreen(Material material, TextureFormat destination) => Native.meRenderPrewarmFullScreen(_warm, material.Handle, (int)destination);

    private void DrawRenderers(in DrawRenderersSettings settings, int color)
    {
        var s = new Native.DrawRenderers
        {
            Queue = (int)settings.Queue,
            LayerMask = settings.LayerMask,
            OverrideMaterial = settings.OverrideMaterial?.Handle ?? uint.MaxValue,
            Color = uint.MaxValue,
            Depth = uint.MaxValue,
            NoDepth = settings.NoDepth ? 1 : 0,
            DepthTest = settings.DepthTest.HasValue ? (int)settings.DepthTest.Value : -1,
            DepthWrite = settings.DepthWrite.HasValue ? (settings.DepthWrite.Value ? 1 : 0) : -1,
            Cull = settings.Cull.HasValue ? (int)settings.Cull.Value : -1,
        };
        Native.meRenderPrewarmDrawRenderers(_warm, &s, color);
    }
}

/// <summary>Display name, default injection point and description of a <see cref="RendererFeature"/> class.</summary>
[AttributeUsage(AttributeTargets.Class)]
public sealed class RendererFeatureAttribute : Attribute
{
    /// <summary>Shown in the Add Renderer Feature list.</summary>
    public string DisplayName { get; }
    /// <summary>Where it runs unless the entry says otherwise.</summary>
    public InjectionPoint Injection { get; }
    /// <summary>A sentence about what it does (tooltip).</summary>
    public string Description { get; set; } = "";

    /// <summary>Describes a feature class.</summary>
    /// <param name="displayName">Shown in the editor.</param>
    /// <param name="injection">Default injection point.</param>
    public RendererFeatureAttribute(string displayName, InjectionPoint injection = InjectionPoint.AfterOpaque)
    {
        DisplayName = displayName;
        Injection = injection;
    }
}

/// <summary>A float or int setting shown as a slider in this range.</summary>
[AttributeUsage(AttributeTargets.Field)]
public sealed class RangeAttribute : Attribute
{
    /// <summary>Lowest value of the slider.</summary>
    public float Min { get; }
    /// <summary>Highest value of the slider.</summary>
    public float Max { get; }

    /// <summary>A slider from <paramref name="min"/> to <paramref name="max"/>.</summary>
    /// <param name="min">Lowest value.</param>
    /// <param name="max">Highest value.</param>
    public RangeAttribute(float min, float max)
    {
        Min = min;
        Max = max;
    }
}

/// <summary>A <see cref="Vector4"/> setting edited as a color (RGBA, 0..1).</summary>
[AttributeUsage(AttributeTargets.Field)]
public sealed class ColorAttribute : Attribute { }

/// <summary>A uint setting edited as rendering layers (Model.Layers bits).</summary>
[AttributeUsage(AttributeTargets.Field)]
public sealed class LayerMaskAttribute : Attribute { }

/// <summary>Tooltip of a setting in the editor.</summary>
[AttributeUsage(AttributeTargets.Field)]
public sealed class TooltipAttribute : Attribute
{
    /// <summary>The text.</summary>
    public string Text { get; }

    /// <summary>A tooltip.</summary>
    /// <param name="text">The text.</param>
    public TooltipAttribute(string text) => Text = text;
}
