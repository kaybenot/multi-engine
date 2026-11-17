using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>The graphics API a client draws with (<see cref="Graphics.Backend"/>).</summary>
public enum GraphicsBackend
{
    /// <summary>No graphics device: the dedicated server, or before the client's window exists.</summary>
    None = 0,
    /// <summary>Vulkan (1.1 or newer).</summary>
    Vulkan = 1,
    /// <summary>WebGPU (through Dawn: Direct3D 12 / 11, Vulkan, Metal).</summary>
    WebGPU = 2,
}

/// <summary>What the renderer can do on this device (<see cref="Graphics.Tier"/>).</summary>
public enum GraphicsTier
{
    /// <summary>Everything the renderer has (Vulkan 1.3, or 1.2 with its extensions).</summary>
    Full = 0,
    /// <summary>
    /// Older or more limited devices (Vulkan 1.1, WebGPU): the same scenes and materials, with the
    /// expensive effects simplified - clouds and water at low quality, volumetric fog coarser, no
    /// ambient occlusion (GTAO) or screen-space reflections, at most 2 shadow cascades.
    /// </summary>
    Compat = 1,
}

/// <summary>The graphics device of this client: which API and renderer tier it uses, and why.</summary>
public static class Graphics
{
    [DllImport("me.rendering", EntryPoint = "meRenderingGraphicsBackend")]
    private static extern int NativeBackend();

    [DllImport("me.rendering", EntryPoint = "meRenderingGraphicsTier")]
    private static extern int NativeTier();

    [DllImport("me.rendering", EntryPoint = "meRenderingGraphicsText")]
    private static extern unsafe int NativeText(int which, byte* output, int size);

    /// <summary>The graphics API the client draws with (<see cref="GraphicsBackend.None"/> on the dedicated server).</summary>
    public static GraphicsBackend Backend => (GraphicsBackend)NativeBackend();

    /// <summary>
    /// The renderer tier: <see cref="GraphicsTier.Full"/> or <see cref="GraphicsTier.Compat"/>. A game can use it
    /// to offer fewer graphics options on Compat devices (the renderer limits them there anyway).
    /// </summary>
    public static GraphicsTier Tier => (GraphicsTier)NativeTier();

    /// <summary>Why this tier: e.g. "Compat requested (--tier=compat)" or what the device lacks for Full.</summary>
    public static string TierReason => Text(0);

    /// <summary>
    /// Why this API and adapter: what asked for it (the project, the player's setting, <c>--rhi</c>) and what
    /// was tried before it, e.g. "fallback: Vulkan: no Vulkan driver on this computer".
    /// </summary>
    public static string BackendReason => Text(3);

    /// <summary>The graphics card (e.g. "NVIDIA GeForce RTX 3070").</summary>
    public static string Adapter => Text(1);

    /// <summary>The API version the device runs (e.g. "Vulkan 1.3.0").</summary>
    public static string ApiVersion => Text(2);

    private static unsafe string Text(int which)
    {
        int length = NativeText(which, null, 0);
        if (length <= 0) return "";
        byte[] bytes = new byte[length + 1];
        fixed (byte* p = bytes) NativeText(which, p, bytes.Length);
        return Encoding.UTF8.GetString(bytes, 0, length);
    }
}
