using System.Runtime.InteropServices;

namespace MultiEngine.Rendering;

/// <summary>
/// Texture streaming (Project Settings &gt; Rendering): the sharp levels of textures are loaded in the background only for
/// what is near or large on the screen, within a limit of memory. This class tells how it goes, as of the last frame that was
/// drawn. Client only; on the dedicated server everything counts as sharp.
/// </summary>
/// <example>
/// <code>
/// // after moving the player to another place: the curtain stays until the textures around are sharp
/// if (TextureStreaming.IsSharp) curtain.Open();
/// </code>
/// </example>
public static class TextureStreaming
{
    [DllImport("me.rendering", EntryPoint = "meRenderingTextureStreaming")]
    private static extern long Native(int which);

    /// <summary>True when the project streams textures. Off: they are loaded whole, and <see cref="IsSharp"/> only waits for that.</summary>
    public static bool Active => Native(0) != 0;

    /// <summary>
    /// True when everything around the camera has the textures it needs, as far as the memory limit allows. False from a cut
    /// of the camera on (a new map, a jump of more than 50 m) until the textures of the new place are there. The world must be
    /// drawn for that, behind a picture that covers it if need be. While the player walks around it can be false for moments.
    /// </summary>
    public static bool IsSharp => Native(1) != 0;

    /// <summary>How many textures are getting sharper now.</summary>
    public static int Waiting => (int)Native(2);

    /// <summary>Bytes textures take on the graphics card.</summary>
    public static long MemoryBytes => Native(3);

    /// <summary>The most they may take, in bytes (0: no limit): the quality level's, or <see cref="GraphicsSettings.TextureMemoryMB"/>.</summary>
    public static long MemoryLimitBytes => Native(4);

    /// <summary>
    /// Bytes they would take if there was no limit. More than <see cref="MemoryLimitBytes"/>: textures are less sharp than the
    /// screen could show.
    /// </summary>
    public static long WantedBytes => Native(5);
}
