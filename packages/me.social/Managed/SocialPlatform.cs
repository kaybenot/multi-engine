namespace MultiEngine.Social;

/// <summary>What a platform shows about this player (<see cref="SocialPlatform.Update"/>). Two equal ones look the same to friends.</summary>
public sealed record SocialStatus
{
    /// <summary>What the game set (never null).</summary>
    public PresenceInfo Info { get; init; } = new();
    /// <summary>What the time counts from when the game did not say: the start of the game.</summary>
    public DateTimeOffset Started { get; init; }
    /// <summary>What friends join with (<see cref="Session.Connect"/>); null: nobody can join.</summary>
    public string? JoinAddress { get; init; }
    /// <summary>The same for everybody in one game (made from the address, does not tell it); null without an address.</summary>
    public string? PartyId { get; init; }
    /// <summary>How many play together; 0: not known.</summary>
    public int PartySize { get; init; }
    /// <summary>How many can; 0: not known, or no limit.</summary>
    public int PartyMax { get; init; }
}

/// <summary>
/// A platform that shows the game's status and lets friends join (me.steam, me.discord). A package or a game adds one by
/// deriving from this class: the engine makes one instance and calls it on the first player's client. Everything it takes
/// from the platform goes to <see cref="Joining.Raise"/> and <see cref="Ask"/>.
/// </summary>
/// <remarks>A platform that is not on the player's computer must cost nothing and stop nothing: say so once in the log.</remarks>
public abstract class SocialPlatform
{
    /// <summary>A short name for the log and <see cref="JoinRequest.Platform"/> ("discord").</summary>
    public abstract string Id { get; }

    /// <summary>The first player's client starts. Called again whenever a new client starts (after a game was left): starting twice must do no harm.</summary>
    public virtual void Start() { }

    /// <summary>Every frame of that client.</summary>
    /// <param name="status">What to show; null: nothing (the player turned it off).</param>
    /// <param name="changed">It is not what the last call had.</param>
    public abstract void Update(SocialStatus? status, bool changed);

    /// <summary>The client ends (another one may follow, or the game closes): write what is not written yet.</summary>
    public virtual void Flush() { }

    /// <summary>Lets go of the platform: play mode ended, or the code is loaded again.</summary>
    public virtual void Stop() { }

    /// <summary>It can open a window for inviting friends now.</summary>
    public virtual bool CanInvite => false;

    /// <summary>Opens that window.</summary>
    /// <returns>True when it opened.</returns>
    public virtual bool Invite() => false;

    /// <summary>Someone asks to be let into this player's game (<see cref="Joining.Asks"/>). May be called from any thread.</summary>
    /// <param name="ask">Who, and what to do with the answer.</param>
    protected static void Ask(JoinAsk ask) => SocialHub.Instance.Ask(ask);
}
