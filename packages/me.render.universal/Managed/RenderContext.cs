using System.Numerics;

namespace MultiEngine.Rendering;

/// <summary>A texture of the frame being built (the camera's, or one a feature created). Only valid in the frame it came from.</summary>
public readonly struct TextureHandle : IEquatable<TextureHandle>
{
    internal readonly uint Id;
    internal TextureHandle(uint id) => Id = id;

    /// <summary>No texture (e.g. DrawRenderers without a depth target).</summary>
    public static TextureHandle None => new(uint.MaxValue);
    /// <summary>True for an actual texture.</summary>
    public bool IsValid => Id != uint.MaxValue;

    /// <inheritdoc/>
    public bool Equals(TextureHandle other) => Id == other.Id;
    /// <inheritdoc/>
    public override bool Equals(object? obj) => obj is TextureHandle t && Equals(t);
    /// <inheritdoc/>
    public override int GetHashCode() => (int)Id;
    /// <summary>Same texture.</summary>
    /// <param name="a">One.</param>
    /// <param name="b">The other.</param>
    /// <returns>True if equal.</returns>
    public static bool operator ==(TextureHandle a, TextureHandle b) => a.Id == b.Id;
    /// <summary>Different textures.</summary>
    /// <param name="a">One.</param>
    /// <param name="b">The other.</param>
    /// <returns>True if different.</returns>
    public static bool operator !=(TextureHandle a, TextureHandle b) => a.Id != b.Id;
}

/// <summary>What <see cref="RenderContext.DrawRenderers"/> draws and how.</summary>
public struct DrawRenderersSettings
{
    /// <summary>Opaque, transparent or all objects.</summary>
    public RenderQueue Queue;
    /// <summary>Rendering layers of the objects (Model.Layers bits); all by default.</summary>
    public uint LayerMask;
    /// <summary>Draw them with this material instead of their own (null = their own).</summary>
    public Material? OverrideMaterial;
    /// <summary>Color target; None = the camera image.</summary>
    public TextureHandle Color;
    /// <summary>Depth target; None = the camera depth (unless <see cref="NoDepth"/>).</summary>
    public TextureHandle Depth;
    /// <summary>Draw without a depth target.</summary>
    public bool NoDepth;
    /// <summary>Depth comparison; null = the material's.</summary>
    public DepthTest? DepthTest;
    /// <summary>Write depth; null = the material's.</summary>
    public bool? DepthWrite;
    /// <summary>Faces; null = the material's.</summary>
    public CullMode? Cull;

    /// <summary>Objects of a queue, every layer, their own materials, into the camera targets.</summary>
    /// <param name="queue">Which objects.</param>
    public DrawRenderersSettings(RenderQueue queue)
    {
        Queue = queue;
        LayerMask = uint.MaxValue;
        Color = TextureHandle.None;
        Depth = TextureHandle.None;
    }
}

/// <summary>
/// The frame being built, as a renderer feature sees it (<see cref="RendererFeature.Record"/>).
/// Methods add passes to the frame's render graph; the GPU work happens later, in C++.
/// </summary>
public readonly unsafe struct RenderContext
{
    private readonly void* _ctx;
    internal RenderContext(void* ctx) => _ctx = ctx;

    /// <summary>The renderer (to create materials).</summary>
    public Renderer Renderer => new((nint)Native.meRenderContextRenderer(_ctx));
    /// <summary>Where in the frame this runs.</summary>
    public InjectionPoint InjectionPoint => (InjectionPoint)Native.meRenderInjectionPoint(_ctx);

    /// <summary>The camera image so far (8-bit RGBA).</summary>
    public TextureHandle CameraColor => new(Native.meRenderCameraColor(_ctx));
    /// <summary>The camera depth (0 = near, 1 = far).</summary>
    public TextureHandle CameraDepth => new(Native.meRenderCameraDepth(_ctx));
    /// <summary>Makes another texture the camera image (e.g. post-processing that renders into a new texture). The last one is copied to the screen at the end.</summary>
    /// <param name="color">The new camera image.</param>
    public void SetCameraColor(TextureHandle color) => Native.meRenderSetCameraColor(_ctx, color.Id);

    /// <summary>Width of the camera image in pixels.</summary>
    public int Width { get { uint w, h; Native.meRenderSize(_ctx, uint.MaxValue, &w, &h); return (int)w; } }
    /// <summary>Height of the camera image in pixels.</summary>
    public int Height { get { uint w, h; Native.meRenderSize(_ctx, uint.MaxValue, &w, &h); return (int)h; } }

    /// <summary>The camera of this frame.</summary>
    /// <param name="view">World to view matrix.</param>
    /// <param name="projection">View to clip matrix the camera depth is drawn with (Vulkan; depth is 1 at the near plane and 0 at the far plane).</param>
    /// <param name="position">Camera position.</param>
    /// <param name="time">Seconds (shader Time).</param>
    public void GetCamera(out Matrix4x4 view, out Matrix4x4 projection, out Vector3 position, out float time)
    {
        float* v = stackalloc float[16];
        float* p = stackalloc float[16];
        float* pos = stackalloc float[3];
        float* t = stackalloc float[2];
        Native.meRenderCamera(_ctx, v, p, pos, t);
        // engine matrices are column-major; System.Numerics uses rows of the transposed convention
        view = new Matrix4x4(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11], v[12], v[13], v[14], v[15]);
        projection = new Matrix4x4(p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12], p[13], p[14], p[15]);
        position = new Vector3(pos[0], pos[1], pos[2]);
        time = t[0];
    }

    /// <summary>A temporary texture for this frame (its memory is shared with others once it is no longer used).</summary>
    /// <param name="name">Shown in the Frame Debugger.</param>
    /// <param name="width">Width in pixels.</param>
    /// <param name="height">Height in pixels.</param>
    /// <param name="format">Pixel format.</param>
    /// <returns>The texture.</returns>
    public TextureHandle CreateTexture(string name, int width, int height, TextureFormat format = TextureFormat.RGBA8)
    {
        using var n = new NativeText(name);
        return new(Native.meRenderCreateTexture(_ctx, n.Ptr, (uint)Math.Max(width, 1), (uint)Math.Max(height, 1), (int)format));
    }

    /// <summary>Draws objects of the scene again (filtered by queue and layers, optionally with another material).</summary>
    /// <param name="passName">Shown in the Frame Debugger.</param>
    /// <param name="settings">What and how.</param>
    public void DrawRenderers(string passName, in DrawRenderersSettings settings)
    {
        using var n = new NativeText(passName);
        var s = new Native.DrawRenderers
        {
            Queue = (int)settings.Queue,
            LayerMask = settings.LayerMask,
            OverrideMaterial = settings.OverrideMaterial?.Handle ?? uint.MaxValue,
            Color = settings.Color.Id,
            Depth = settings.Depth.Id,
            NoDepth = settings.NoDepth ? 1 : 0,
            DepthTest = settings.DepthTest.HasValue ? (int)settings.DepthTest.Value : -1,
            DepthWrite = settings.DepthWrite.HasValue ? (settings.DepthWrite.Value ? 1 : 0) : -1,
            Cull = settings.Cull.HasValue ? (int)settings.Cull.Value : -1,
        };
        Native.meRenderDrawRenderers(_ctx, n.Ptr, &s);
    }

    /// <summary>
    /// A full-screen material (a Full Screen shader graph or a built-in effect) into <paramref name="destination"/>;
    /// it reads <paramref name="source"/> as Blit Source and the camera depth as Scene Depth. Source and destination may be the same.
    /// </summary>
    /// <param name="passName">Shown in the Frame Debugger.</param>
    /// <param name="material">A full-screen material.</param>
    /// <param name="source">What it reads.</param>
    /// <param name="destination">Where it draws.</param>
    public void FullScreen(string passName, Material material, TextureHandle source, TextureHandle destination)
    {
        using var n = new NativeText(passName);
        Native.meRenderFullScreen(_ctx, n.Ptr, material.Handle, source.Id, destination.Id);
    }

    /// <summary>Copies a texture into another (scaled when the sizes differ).</summary>
    /// <param name="passName">Shown in the Frame Debugger.</param>
    /// <param name="source">From.</param>
    /// <param name="destination">To.</param>
    public void Blit(string passName, TextureHandle source, TextureHandle destination)
    {
        using var n = new NativeText(passName);
        Native.meRenderBlit(_ctx, n.Ptr, source.Id, destination.Id);
    }

    /// <summary>
    /// A group of passes: every pass added until the returned scope is disposed belongs to it. The Frame Debugger shows it as a
    /// node of its tree, the profiler's GPU track as a span over its passes. Groups nest; every feature already has a group named
    /// after its entry.
    /// </summary>
    /// <example><code>
    /// using (ctx.Group("Outline"))
    /// {
    ///     ctx.DrawRenderers("Outline Mask", mask);
    ///     ctx.FullScreen("Outline Blur", blur, maskTexture, ctx.CameraColor);
    /// }
    /// </code></example>
    /// <param name="name">Shown in the Frame Debugger and the profiler.</param>
    /// <returns>The scope; dispose it (using) to close the group.</returns>
    public GroupScope Group(string name)
    {
        using var n = new NativeText(name);
        Native.meRenderBeginGroup(_ctx, n.Ptr);
        return new GroupScope(_ctx);
    }

    /// <summary>A group of passes opened by <see cref="Group"/>; closed when disposed.</summary>
    public readonly struct GroupScope : IDisposable
    {
        private readonly void* _ctx;
        internal GroupScope(void* ctx) => _ctx = ctx;
        /// <summary>Closes the group.</summary>
        public void Dispose()
        {
            if (_ctx != null) Native.meRenderEndGroup(_ctx);
        }
    }
}

/// <summary>The renderer a feature instance belongs to: creates materials for it.</summary>
public readonly unsafe struct Renderer
{
    internal readonly nint Handle;
    internal Renderer(nint handle) => Handle = handle;

    /// <summary>A material of the feature's own with the shader and values of a .mat / .shadergraph (change it with SetFloat / SetColor).</summary>
    /// <param name="materialOrShaderGraph">The asset (a setting of type AssetRef).</param>
    /// <returns>The material, or null if the asset cannot be loaded.</returns>
    public Material? CreateMaterial(AssetRef materialOrShaderGraph)
    {
        uint m = Native.meRenderMaterialCreate((void*)Handle, materialOrShaderGraph.Id);
        return m == 0 && materialOrShaderGraph.Id != 0 ? null : new Material(Handle, m);
    }

    /// <summary>A built-in full-screen effect as a material of the feature's own (property _Intensity).</summary>
    /// <param name="effect">Which effect.</param>
    /// <returns>The material.</returns>
    public Material CreateEffect(BuiltinEffect effect) => new(Handle, Native.meRenderBuiltinEffect((void*)Handle, (int)effect));
}

/// <summary>A material created by a renderer feature (<see cref="Renderer.CreateMaterial"/>). Freed with the feature.</summary>
public sealed unsafe class Material
{
    internal readonly nint Renderer;
    internal uint Handle;

    internal Material(nint renderer, uint handle)
    {
        Renderer = renderer;
        Handle = handle;
        FeatureHost.Track(this);
    }

    /// <summary>True for a Full Screen shader graph or a built-in effect (usable with <see cref="RenderContext.FullScreen"/>).</summary>
    public bool IsFullScreen => Native.meRenderMaterialIsFullScreen((void*)Renderer, Handle) != 0;

    /// <summary>Sets a Float property (by its reference name, e.g. "_Intensity").</summary>
    /// <param name="reference">The property's reference.</param>
    /// <param name="value">The value.</param>
    public void SetFloat(string reference, float value) => Set(reference, value, 0, 0, 0);
    /// <summary>Sets a Vector property.</summary>
    /// <param name="reference">The property's reference.</param>
    /// <param name="value">The value.</param>
    public void SetVector(string reference, Vector4 value) => Set(reference, value.X, value.Y, value.Z, value.W);
    /// <summary>Sets a Color property (sRGB 0..1, like the material inspector).</summary>
    /// <param name="reference">The property's reference.</param>
    /// <param name="color">RGBA.</param>
    public void SetColor(string reference, Vector4 color) => Set(reference, color.X, color.Y, color.Z, color.W);

    private void Set(string reference, float x, float y, float z, float w)
    {
        if (Handle == 0) return;
        using var r = new NativeText(reference);
        Native.meRenderMaterialSet((void*)Renderer, Handle, r.Ptr, x, y, z, w);
    }

    /// <summary>Frees the material now, e.g. before creating another one when a setting changed. Materials are freed with their feature anyway.</summary>
    public void Destroy() => Release();

    internal void Release()
    {
        if (Handle != 0) Native.meRenderMaterialDestroy((void*)Renderer, Handle);
        Handle = 0;
    }
}
