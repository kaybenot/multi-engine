using MultiEngine.Steamworks;

namespace MultiEngine;

/// <summary>
/// The game's achievements on Steam, by the API names given on the partner site. Every call does nothing and returns false
/// without Steam or for a name Steam does not know, so a game needs no checks around them.
/// </summary>
/// <example>
/// <code>
/// [Handler]
/// void OnBossDied(in BossDied e) =&gt; SteamAchievements.Unlock("FIRST_BOSS");
/// </code>
/// </example>
public static unsafe class SteamAchievements
{
    /// <summary>Gives the player an achievement; Steam shows it once. Unlocking again costs nothing.</summary>
    /// <param name="name">Its API name.</param>
    /// <returns>True when the player has it now.</returns>
    public static bool Unlock(string name)
    {
        if (IsUnlocked(name)) return true;
        if (!Call("SetAchievement", name)) return false;
        SteamStats.Changed(soon: true);
        return true;
    }

    /// <summary>The player has the achievement.</summary>
    /// <param name="name">Its API name.</param>
    public static bool IsUnlocked(string name)
    {
        if (!SteamNative.Find("SteamUserStats", "GetAchievement", out var self, out var f)) return false;
        byte unlocked = 0;
        fixed (byte* text = SteamNative.Utf8(name))
            return ((delegate* unmanaged[Cdecl]<IntPtr, byte*, byte*, byte>)f)(self, text, &unlocked) != 0 && unlocked != 0;
    }

    /// <summary>Shows how far the player is ("7 of 10"), a note in the corner; it unlocks nothing. Only for steps worth a note.</summary>
    /// <param name="name">Its API name.</param>
    /// <param name="current">How many.</param>
    /// <param name="needed">Of how many.</param>
    /// <returns>False without Steam, or when the player has it already.</returns>
    public static bool ShowProgress(string name, uint current, uint needed)
    {
        if (current >= needed || !SteamNative.Find("SteamUserStats", "IndicateAchievementProgress", out var self, out var f)) return false;
        fixed (byte* text = SteamNative.Utf8(name)) return ((delegate* unmanaged[Cdecl]<IntPtr, byte*, uint, uint, byte>)f)(self, text, current, needed) != 0;
    }

    /// <summary>Takes an achievement away again (for testing).</summary>
    /// <param name="name">Its API name.</param>
    /// <returns>False without Steam or for an unknown name.</returns>
    public static bool Clear(string name)
    {
        if (!Call("ClearAchievement", name)) return false;
        SteamStats.Changed(soon: true);
        return true;
    }

    private static bool Call(string method, string name)
    {
        if (!SteamNative.Find("SteamUserStats", method, out var self, out var f)) return false;
        fixed (byte* text = SteamNative.Utf8(name)) return ((delegate* unmanaged[Cdecl]<IntPtr, byte*, byte>)f)(self, text) != 0;
    }
}

/// <summary>
/// The player's statistics on Steam (kills, meters walked), by the API names given on the partner site; achievements can
/// follow from them there. Set them as often as you like: they are written to Steam once a minute and when the game ends.
/// </summary>
/// <example>
/// <code>
/// SteamStats.Add("kills", 1);
/// SteamStats.Set("best_time", 73.5f);
/// </code>
/// </example>
public static unsafe class SteamStats
{
    private const double Between = 60;  // seconds between two writes; Valve asks for minutes, not frames

    private static bool s_changed, s_soon;
    private static double s_last = double.NegativeInfinity;

    /// <summary>A whole-number statistic; <paramref name="fallback"/> without Steam or for an unknown name.</summary>
    /// <param name="name">Its API name.</param>
    /// <param name="fallback">The default.</param>
    public static int Get(string name, int fallback = 0)
    {
        if (!SteamNative.Find("SteamUserStats", "GetStatInt32", out var self, out var f)) return fallback;
        int value = 0;
        fixed (byte* text = SteamNative.Utf8(name)) return ((delegate* unmanaged[Cdecl]<IntPtr, byte*, int*, byte>)f)(self, text, &value) != 0 ? value : fallback;
    }

    /// <summary>A statistic with decimals; <paramref name="fallback"/> without Steam or for an unknown name.</summary>
    /// <param name="name">Its API name.</param>
    /// <param name="fallback">The default.</param>
    public static float Get(string name, float fallback)
    {
        if (!SteamNative.Find("SteamUserStats", "GetStatFloat", out var self, out var f)) return fallback;
        float value = 0;
        fixed (byte* text = SteamNative.Utf8(name)) return ((delegate* unmanaged[Cdecl]<IntPtr, byte*, float*, byte>)f)(self, text, &value) != 0 ? value : fallback;
    }

    /// <summary>Sets a whole-number statistic.</summary>
    /// <param name="name">Its API name.</param>
    /// <param name="value">The value.</param>
    /// <returns>False without Steam, or when Steam has no such statistic of whole numbers.</returns>
    public static bool Set(string name, int value)
    {
        if (!SteamNative.Find("SteamUserStats", "SetStatInt32", out var self, out var f)) return false;
        fixed (byte* text = SteamNative.Utf8(name))
            if (((delegate* unmanaged[Cdecl]<IntPtr, byte*, int, byte>)f)(self, text, value) == 0) return false;
        Changed(soon: false);
        return true;
    }

    /// <summary>Sets a statistic with decimals.</summary>
    /// <param name="name">Its API name.</param>
    /// <param name="value">The value.</param>
    /// <returns>False without Steam, or when Steam has no such statistic with decimals.</returns>
    public static bool Set(string name, float value)
    {
        if (!SteamNative.Find("SteamUserStats", "SetStatFloat", out var self, out var f)) return false;
        fixed (byte* text = SteamNative.Utf8(name))
            if (((delegate* unmanaged[Cdecl]<IntPtr, byte*, float, byte>)f)(self, text, value) == 0) return false;
        Changed(soon: false);
        return true;
    }

    /// <summary>Adds to a whole-number statistic.</summary>
    /// <param name="name">Its API name.</param>
    /// <param name="amount">How much.</param>
    /// <returns>As <see cref="Set(string, int)"/>.</returns>
    public static bool Add(string name, int amount) => Set(name, Get(name) + amount);

    internal static void Changed(bool soon)
    {
        s_changed = true;
        s_soon |= soon;
    }

    /// <summary>Writes what changed: achievements at once, statistics once a minute, everything when the game ends.</summary>
    internal static void Store(double time, bool now = false)
    {
        if (!s_changed || !(now || s_soon || time - s_last >= Between)) return;
        if (!SteamNative.Find("SteamUserStats", "StoreStats", out var self, out var f)) return;
        s_changed = s_soon = false;
        s_last = time;
        if (((delegate* unmanaged[Cdecl]<IntPtr, byte>)f)(self) == 0) s_changed = true;  // tried again with the next round
    }
}
