using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>What a player wants of HDR output (<see cref="DisplaySettings.ApplyHdr"/>). Brightness is in nits (cd/m²);
/// 0 follows the display.</summary>
/// <param name="Enabled">HDR where the display has it; the ordinary picture where it does not.</param>
/// <param name="PaperWhite">How bright a white sheet of paper in the scene is: the brightness of the whole picture.
/// 0: the system's white for ordinary windows.</param>
/// <param name="Peak">How bright the brightest highlights (the sun, lamps, sparks) get. 0: what the display reports.</param>
/// <param name="UiBrightness">The brightness of the UI's white. 0: as <paramref name="PaperWhite"/>.</param>
public readonly record struct HdrChoice(bool Enabled, float PaperWhite = 0f, float Peak = 0f, float UiBrightness = 0f);

/// <summary>HDR output as it is now (<see cref="DisplaySettings.Hdr"/>). Brightness is in nits.</summary>
/// <param name="IsAvailable">The display the window is on, the system and the graphics API have HDR. It changes when the
/// window moves to another monitor or HDR is turned on in the system.</param>
/// <param name="IsActive">The game is shown in HDR.</param>
/// <param name="Reason">Why it is not available, or not active though asked for (English); empty otherwise.</param>
/// <param name="PaperWhite">What the picture is drawn for: white in the scene.</param>
/// <param name="Peak">What the picture is drawn for: the brightest highlights.</param>
/// <param name="UiBrightness">What the picture is drawn for: the UI's white.</param>
/// <param name="DisplayWhite">The system's white for ordinary windows on this display.</param>
/// <param name="DisplayPeak">The brightest the display reports; 0 when unknown.</param>
public readonly record struct HdrStatus(bool IsAvailable, bool IsActive, string Reason, float PaperWhite, float Peak, float UiBrightness,
                                        float DisplayWhite, float DisplayPeak);

public static partial class DisplaySettings
{
    /// <summary>The prefs key of HDR output: true / false.</summary>
    public const string HdrKey = "display.hdr";
    /// <summary>The prefs key of the paper white in nits (0: follow the display).</summary>
    public const string HdrPaperWhiteKey = "display.hdrPaperWhite";
    /// <summary>The prefs key of the peak brightness in nits (0: follow the display).</summary>
    public const string HdrPeakKey = "display.hdrPeak";
    /// <summary>The prefs key of the UI's brightness in nits (0: as paper white).</summary>
    public const string HdrUiKey = "display.hdrUi";

    [DllImport("me.rendering", EntryPoint = "meDisplayHdrStatus")]
    private static extern unsafe int NativeHdrStatus(float* out7, byte* reason, int max);

    [DllImport("me.rendering", EntryPoint = "meDisplayHdrChoice")]
    private static extern unsafe int NativeHdrChoice(float* out4);

    [DllImport("me.rendering", EntryPoint = "meDisplaySetHdr")]
    private static extern int NativeSetHdr(int enabled, float paperWhite, float peak, float ui);

    [DllImport("me.rendering", EntryPoint = "meDisplayHdrPattern")]
    private static extern void NativeHdrPattern(float x, float y, float width, float height);

    /// <summary>HDR output now: whether this display has it, whether the game uses it and with what brightness. Everything
    /// off without a game window (the editor's play mode, the server).</summary>
    public static unsafe HdrStatus Hdr
    {
        get
        {
            float* v = stackalloc float[7];
            byte* reason = stackalloc byte[512];
            int length = NativeHdrStatus(v, reason, 512);
            if (length < 0) return new HdrStatus(false, false, "no game window here (editor play mode or server)", 0, 0, 0, 0, 0);
            return new HdrStatus(v[0] != 0, v[1] != 0, Encoding.UTF8.GetString(reason, length), v[2], v[3], v[4], v[5], v[6]);
        }
    }

    /// <summary>
    /// What HDR output is asked for: at start the player's stored choice, else Project Settings → Player. Setting it takes
    /// effect with the next frame and is not stored: for the sliders of a settings menu while the player moves them
    /// (<see cref="ApplyHdr"/> stores the result). Asking for HDR where there is none is fine: the picture stays an
    /// ordinary one, and turns to HDR when the window gets to a display that has it.
    /// </summary>
    public static unsafe HdrChoice HdrChoice
    {
        get
        {
            float* v = stackalloc float[4];
            return NativeHdrChoice(v) == 0 ? default : new HdrChoice(v[0] != 0, v[1], v[2], v[3]);
        }
        set => _ = NativeSetHdr(value.Enabled ? 1 : 0, value.PaperWhite, value.Peak, value.UiBrightness);
    }

    /// <summary>Sets <see cref="HdrChoice"/> and stores it in the prefs (saved at once) for the next start. False when there
    /// is no game window (the editor's play mode, the server): the choice is only stored.</summary>
    /// <param name="prefs">The client's prefs (<c>Prefs</c> in a client system).</param>
    /// <param name="choice">HDR on or off and its brightness.</param>
    /// <example>
    /// <code>
    /// // Settings → Graphics: the HDR switch is there where the display has HDR
    /// hdrRow.Visible = DisplaySettings.Hdr.IsAvailable;
    /// DisplaySettings.ApplyHdr(Prefs, new HdrChoice(true, PaperWhite: 200, Peak: 800));
    /// </code>
    /// </example>
    public static bool ApplyHdr(Prefs prefs, HdrChoice choice)
    {
        StoreHdr(prefs, choice);
        return NativeSetHdr(choice.Enabled ? 1 : 0, choice.PaperWhite, choice.Peak, choice.UiBrightness) != 0;
    }

    /// <summary>Writes the choice into the prefs only (<see cref="ApplyHdr"/> does this too).</summary>
    /// <param name="prefs">The client's prefs.</param>
    /// <param name="choice">HDR on or off and its brightness.</param>
    public static void StoreHdr(Prefs prefs, HdrChoice choice)
    {
        prefs.Set(HdrKey, choice.Enabled);
        prefs.Set(HdrPaperWhiteKey, Nits(choice.PaperWhite));
        prefs.Set(HdrPeakKey, Nits(choice.Peak));
        prefs.Set(HdrUiKey, Nits(choice.UiBrightness));
        prefs.Save();
    }

    /// <summary>The player's stored HDR choice, or null when there is none (the game follows Project Settings → Player).</summary>
    /// <param name="prefs">The client's prefs.</param>
    public static HdrChoice? LoadHdr(Prefs prefs)
    {
        if (!prefs.TryGet(HdrKey, out bool enabled)) return null;
        float Read(string key) => prefs.TryGet(key, out float nits) ? Nits(nits) : 0f;
        return new HdrChoice(enabled, Read(HdrPaperWhiteKey), Read(HdrPeakKey), Read(HdrUiKey));
    }

    /// <summary>
    /// Shows a test picture for setting <see cref="HdrChoice.Peak"/> over a part of the window: a field as bright as the
    /// signal can say, with a square of the set peak in its middle. The player raises the peak until the square cannot be
    /// seen any more: that is where the display stops getting brighter. It stays until <see cref="HideHdrCalibration"/>;
    /// nothing is shown while HDR is not active, nor in a browser.
    /// </summary>
    /// <param name="x">Left edge, in parts of the window's width (0..1).</param>
    /// <param name="y">Upper edge, in parts of the window's height (0..1).</param>
    /// <param name="width">Width, in parts of the window's width.</param>
    /// <param name="height">Height, in parts of the window's height.</param>
    public static void ShowHdrCalibration(float x, float y, float width, float height) => NativeHdrPattern(x, y, width, height);

    /// <summary>Takes the test picture away.</summary>
    public static void HideHdrCalibration() => NativeHdrPattern(0, 0, 0, 0);

    private static float Nits(float value) => float.IsFinite(value) && value > 0f ? value : 0f;
}
