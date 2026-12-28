namespace MultiEngine;

/// <summary>
/// What a game says about itself to friends (<see cref="Presence.Set"/>): every platform package shows the parts it has a
/// place for (Discord all of them, Steam the texts and the party).
/// </summary>
/// <example>
/// <code>
/// Presence.Set(new PresenceInfo { Details = "Exploring the old mine", State = "In a party", Image = "mine" });
/// </code>
/// </example>
public sealed record PresenceInfo
{
    /// <summary>What the player does: the first line ("Exploring the old mine").</summary>
    public string? Details { get; init; }
    /// <summary>The second line ("In a party", "Level 12").</summary>
    public string? State { get; init; }
    /// <summary>How many play together. 0: worked out where the engine knows it (a game opened to friends).</summary>
    public int PartySize { get; init; }
    /// <summary>How many can play together. 0: worked out where the engine knows it (Project Settings → Network → Max friends).</summary>
    public int PartyMax { get; init; }
    /// <summary>What the time shown next to the status counts from (this level's start). Null: the start of the game.</summary>
    public DateTimeOffset? Since { get; init; }
    /// <summary>What the time counts down to (the end of a round); used instead of <see cref="Since"/>.</summary>
    public DateTimeOffset? Until { get; init; }
    /// <summary>False: no time next to the status.</summary>
    public bool ShowTime { get; init; } = true;
    /// <summary>The big picture (Discord: the name of an art asset of the application, or an https address). Null: the platform's own setting.</summary>
    public string? Image { get; init; }
    /// <summary>The text over the big picture.</summary>
    public string? ImageText { get; init; }
    /// <summary>The small picture in the corner of the big one (a class, a rank).</summary>
    public string? SmallImage { get; init; }
    /// <summary>The text over the small picture.</summary>
    public string? SmallImageText { get; init; }
}

/// <summary>
/// The status of the game on platforms such as Steam and Discord. Set it when something changes for the player (a new
/// place, a new mode); the platform packages (me.steam, me.discord) show it. Without them, or without Steam and Discord on
/// the player's computer, nothing happens.
/// </summary>
/// <remarks>
/// It stays until the next <see cref="Set"/> or <see cref="Clear"/>, also when the player goes from the menu into a game. A
/// game that never sets it is still shown as being played. Setting the same status again costs nothing, and platforms take
/// only a few changes a minute: the newest one wins. Use it from client systems.
/// </remarks>
/// <example>
/// <code>
/// [Handler]
/// void OnSession(in SessionChanged e) =&gt;
///     Presence.Set(e.Mode == SessionMode.None
///         ? new PresenceInfo { Details = "In the menu", ShowTime = false }
///         : new PresenceInfo { Details = "In the village" });
/// </code>
/// </example>
public static class Presence
{
    private static volatile PresenceInfo s_current = new();
    private static volatile bool s_enabled = true;

    /// <summary>What was set last.</summary>
    public static PresenceInfo Current => s_current;

    /// <summary>
    /// False: platforms show nothing and offer no Join button. For a switch in the game's own options (keep it in <c>Prefs</c>).
    /// </summary>
    public static bool Enabled { get => s_enabled; set => s_enabled = value; }

    /// <summary>Shows a status.</summary>
    /// <param name="info">All of it: what is left out is not shown any more.</param>
    public static void Set(PresenceInfo info)
    {
        ArgumentNullException.ThrowIfNull(info);
        s_current = info;
    }

    /// <summary>Back to only "playing this game".</summary>
    public static void Clear() => s_current = new PresenceInfo();
}
