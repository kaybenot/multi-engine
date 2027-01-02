using System.Collections.Generic;
using System.Globalization;
using System.Runtime.InteropServices;

namespace MultiEngine;

/// <summary>How the game's window covers the screen (<see cref="DisplaySettings"/>).</summary>
public enum WindowMode
{
    /// <summary>A window with a frame, of its own size (<see cref="DisplaySettings.Apply"/>'s resolution, less when the display has no room for it and its frame).</summary>
    Windowed = 0,
    /// <summary>Without a frame over the whole display, at the desktop's resolution: switching to other programs is instant.</summary>
    Borderless = 1,
    /// <summary>Exclusive full screen: the display switches to the chosen resolution.</summary>
    Fullscreen = 2,
}

/// <summary>A size in pixels, with the display's refresh rate at it when it comes from <see cref="DisplaySettings.Resolutions"/>.</summary>
/// <param name="Width">Pixels across.</param>
/// <param name="Height">Pixels down.</param>
/// <param name="RefreshRate">Hz (the highest the display offers at this size); 0 when unknown.</param>
public readonly record struct Resolution(int Width, int Height, float RefreshRate = 0f)
{
    /// <summary>"1920x1080": the form <see cref="DisplaySettings"/> stores in the prefs.</summary>
    public override string ToString() => Width.ToString(CultureInfo.InvariantCulture) + "x" + Height.ToString(CultureInfo.InvariantCulture);

    /// <summary>Reads "1920x1080" (320x200 .. 16384x16384); false otherwise.</summary>
    /// <param name="text">The text.</param>
    /// <param name="resolution">The size (no refresh rate).</param>
    public static bool TryParse(string? text, out Resolution resolution)
    {
        resolution = default;
        if (string.IsNullOrWhiteSpace(text)) return false;
        int x = text.IndexOfAny(['x', 'X']);
        if (x <= 0) return false;
        if (!int.TryParse(text.AsSpan(0, x).Trim(), NumberStyles.None, CultureInfo.InvariantCulture, out int w)) return false;
        if (!int.TryParse(text.AsSpan(x + 1).Trim(), NumberStyles.None, CultureInfo.InvariantCulture, out int h)) return false;
        if (w < 320 || h < 200 || w > 16384 || h > 16384) return false;
        resolution = new Resolution(w, h);
        return true;
    }
}

/// <summary>The window's mode, size and vertical sync: what the game client shows (<see cref="DisplaySettings.Current"/>)
/// or what the player chose (<see cref="DisplaySettings.Load"/>).</summary>
/// <param name="Mode">Windowed, borderless or exclusive full screen.</param>
/// <param name="Resolution">Windowed: the window's size; Fullscreen: the display's resolution; Borderless: the desktop's.</param>
/// <param name="VSync">Frames wait for the display (no tearing; at most its refresh rate).</param>
public readonly record struct DisplayChoice(WindowMode Mode, Resolution Resolution, bool VSync);

/// <summary>
/// The game window's display settings a game offers its players (Settings → Graphics): window mode, resolution and
/// V-Sync, changed while the game runs. <see cref="Apply"/> changes the window before the next frame and stores the
/// choice in the client's prefs, which the game client reads at its next start before the window opens (like
/// <see cref="GraphicsSettings.ApiPrefsKey"/>); without a choice the window follows Project Settings → Player
/// (window size, Fullscreen = borderless, V-Sync). In the editor's play mode and on the dedicated server there is
/// no game window: <see cref="IsAvailable"/> is false and <see cref="Apply"/> only stores the choice.
/// The frame rate limit is separate (<see cref="FrameRateLimit"/>, <see cref="ApplyFrameRateLimit"/>) and works in
/// the editor's play mode too.
/// </summary>
/// <example>
/// <code>
/// // Settings → Graphics: fill the menu, then apply what the player picked
/// var choice = DisplaySettings.Current;
/// foreach (var r in DisplaySettings.Resolutions) resolutionNames.Add($"{r.Width} × {r.Height}");
/// DisplaySettings.Apply(Prefs, new DisplayChoice(WindowMode.Fullscreen, new Resolution(1920, 1080), VSync: true));
/// </code>
/// </example>
public static partial class DisplaySettings
{
    /// <summary>The prefs key of the window mode: "windowed", "borderless" or "fullscreen".</summary>
    public const string WindowModeKey = "display.windowMode";
    /// <summary>The prefs key of the resolution: "1920x1080" (pixels).</summary>
    public const string ResolutionKey = "display.resolution";
    /// <summary>The prefs key of V-Sync: true / false.</summary>
    public const string VSyncKey = "display.vsync";
    /// <summary>The prefs key of the frame rate limit: frames per second, 0 = no limit.</summary>
    public const string FrameRateLimitKey = "display.frameRateLimit";

    [DllImport("me.rendering", EntryPoint = "meDisplayState")]
    private static extern unsafe int NativeState(int* out4);

    [DllImport("me.rendering", EntryPoint = "meDisplayResolutions")]
    private static extern unsafe int NativeResolutions(int* output, int max);

    [DllImport("me.rendering", EntryPoint = "meDisplayApply")]
    private static extern int NativeApply(int mode, int width, int height, int vsync);

    [DllImport("me.rendering", EntryPoint = "meFrameRateLimit")]
    private static extern int NativeFrameRateLimit();

    [DllImport("me.rendering", EntryPoint = "meSetFrameRateLimit")]
    private static extern void NativeSetFrameRateLimit(int fps);

    /// <summary>
    /// The most frames per second the game draws; 0 (or less) = no limit. Set it any time, from the next frame on: a
    /// lower one in a menu or while the window is in the background, say. It is not stored: a player's choice goes
    /// through <see cref="ApplyFrameRateLimit"/>. At start it is the player's stored choice, else Project Settings →
    /// Player → Frame rate limit. With V-Sync on, the lower of the limit and the display's refresh rate holds.
    /// Works in the game client and in the editor's play mode; a dedicated server ignores it.
    /// </summary>
    public static int FrameRateLimit
    {
        get => NativeFrameRateLimit();
        set => NativeSetFrameRateLimit(value);
    }

    /// <summary>Sets <see cref="FrameRateLimit"/> and stores it in the prefs (saved at once) for the next start: the
    /// frame rate limit in a game's settings menu.</summary>
    /// <param name="prefs">The client's prefs (<c>Prefs</c> in a client system).</param>
    /// <param name="framesPerSecond">The limit; 0 = no limit, whatever the project's setting is.</param>
    public static void ApplyFrameRateLimit(Prefs prefs, int framesPerSecond)
    {
        framesPerSecond = System.Math.Max(framesPerSecond, 0);
        prefs.Set(FrameRateLimitKey, framesPerSecond);
        prefs.Save();
        FrameRateLimit = framesPerSecond;
    }

    /// <summary>The player's stored frame rate limit (0 = no limit), or null when there is none (the game follows
    /// Project Settings → Player).</summary>
    /// <param name="prefs">The client's prefs.</param>
    public static int? LoadFrameRateLimit(Prefs prefs) =>
        prefs.TryGet(FrameRateLimitKey, out int fps) && fps >= 0 ? fps : null;

    /// <summary>True in the game client, which has a window to change; false in the editor's play mode and on the server.</summary>
    public static unsafe bool IsAvailable
    {
        get
        {
            int* state = stackalloc int[4];
            return NativeState(state) != 0;
        }
    }

    /// <summary>What the window shows now (after an <see cref="Apply"/> in this frame: what it will show); null without a game window.</summary>
    public static unsafe DisplayChoice? Current
    {
        get
        {
            int* s = stackalloc int[4];
            if (NativeState(s) == 0) return null;
            return new DisplayChoice((WindowMode)s[0], new Resolution(s[1], s[2]), s[3] != 0);
        }
    }

    /// <summary>The resolutions the window's display offers, largest first (one per size, with its highest refresh
    /// rate); empty without a game window. Offer them for <see cref="WindowMode.Fullscreen"/>; a window may have any size that fits on the display.</summary>
    public static unsafe IReadOnlyList<Resolution> Resolutions
    {
        get
        {
            int count = NativeResolutions(null, 0);
            if (count <= 0) return [];
            var data = new int[count * 3];
            fixed (int* p = data) count = System.Math.Min(count, NativeResolutions(p, count));
            var list = new List<Resolution>(count);
            for (int i = 0; i < count; i++) list.Add(new Resolution(data[i * 3], data[i * 3 + 1], data[i * 3 + 2] / 1000f));
            return list;
        }
    }

    /// <summary>
    /// Changes the window (before the next frame) and stores the choice in the prefs (saved at once) for the next
    /// start. True when the window changes; false when there is none (editor's play mode, server: the choice is
    /// only stored). A resolution the display does not offer in Fullscreen becomes the closest larger one.
    /// </summary>
    /// <param name="prefs">The client's prefs (<c>Prefs</c> in a client system).</param>
    /// <param name="choice">Mode, resolution (Borderless ignores it) and V-Sync.</param>
    public static bool Apply(Prefs prefs, DisplayChoice choice)
    {
        Store(prefs, choice);
        var r = choice.Resolution;
        bool applied = NativeApply((int)choice.Mode, r.Width, r.Height, choice.VSync ? 1 : 0) != 0;
        if (!applied) Log.Info($"DisplaySettings: no game window here (editor play mode or server): {Describe(choice)} stored for the game client");
        return applied;
    }

    /// <summary>Stores a choice in the prefs (saved at once) without changing the window: the game client uses it at its next start.</summary>
    /// <param name="prefs">The client's prefs.</param>
    /// <param name="choice">Mode, resolution and V-Sync.</param>
    public static void Store(Prefs prefs, DisplayChoice choice)
    {
        prefs.Set(WindowModeKey, ModeName(choice.Mode));
        if (choice.Resolution.Width > 0 && choice.Resolution.Height > 0) prefs.Set(ResolutionKey, choice.Resolution.ToString());
        prefs.Set(VSyncKey, choice.VSync);
        prefs.Save();
    }

    /// <summary>The player's stored choice, or null when there is none (the window follows Project Settings → Player).
    /// Keys that are missing or wrong take <paramref name="fallback"/>'s values.</summary>
    /// <param name="prefs">The client's prefs.</param>
    /// <param name="fallback">Values for missing keys (e.g. <see cref="Current"/>).</param>
    public static DisplayChoice? Load(Prefs prefs, DisplayChoice fallback = default)
    {
        bool any = false;
        var mode = fallback.Mode;
        if (prefs.TryGet(WindowModeKey, out string? m) && ParseMode(m) is { } parsed) { mode = parsed; any = true; }
        var resolution = fallback.Resolution;
        if (prefs.TryGet(ResolutionKey, out string? r) && Resolution.TryParse(r, out var size)) { resolution = size; any = true; }
        bool vsync = fallback.VSync;
        if (prefs.TryGet(VSyncKey, out bool v)) { vsync = v; any = true; }
        return any ? new DisplayChoice(mode, resolution, vsync) : null;
    }

    /// <summary>Forgets the player's choice, the frame rate limit and HDR too: the next start follows Project Settings → Player again.</summary>
    /// <param name="prefs">The client's prefs.</param>
    public static void Reset(Prefs prefs)
    {
        prefs.Delete(WindowModeKey);
        prefs.Delete(ResolutionKey);
        prefs.Delete(VSyncKey);
        prefs.Delete(FrameRateLimitKey);
        prefs.Delete(HdrKey);
        prefs.Delete(HdrPaperWhiteKey);
        prefs.Delete(HdrPeakKey);
        prefs.Delete(HdrUiKey);
        prefs.Save();
    }

    /// <summary>"windowed", "borderless" or "fullscreen" (the prefs' form).</summary>
    /// <param name="mode">The mode.</param>
    public static string ModeName(WindowMode mode) => mode switch
    {
        WindowMode.Borderless => "borderless",
        WindowMode.Fullscreen => "fullscreen",
        _ => "windowed",
    };

    /// <summary>The mode for its prefs' name; null for anything else.</summary>
    /// <param name="name">"windowed", "borderless" or "fullscreen".</param>
    public static WindowMode? ParseMode(string? name) => name switch
    {
        "windowed" => WindowMode.Windowed,
        "borderless" => WindowMode.Borderless,
        "fullscreen" => WindowMode.Fullscreen,
        _ => null,
    };

    private static string Describe(DisplayChoice c) => $"{ModeName(c.Mode)}, {c.Resolution}, V-Sync {(c.VSync ? "on" : "off")}";
}
