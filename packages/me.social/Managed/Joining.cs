using MultiEngine.Social;

namespace MultiEngine;

/// <summary>
/// Friends joining this player's game, and this player joining theirs, through the platforms' own "Join game" and
/// invitations (me.steam, me.discord). It works without any code: a game that is open to friends
/// (<see cref="Session.OpenToNetwork"/>) or plays on a server offers Join, and a player who presses it is connected with
/// <see cref="Session.Connect"/>.
/// </summary>
/// <example>
/// Asking first, because the player would leave a game of their own:
/// <code>
/// [Handler]
/// void OnJoin(in JoinRequested e)
/// {
///     if (Session.Mode == SessionMode.None || Joining.Request is not { } request) return;   // from the menu: at once
///     request.Hold();
///     AskPlayer($"Leave this game and join {request.FriendName ?? "a friend"}?", yes: request.Accept, no: request.Dismiss);
/// }
/// </code>
/// </example>
public static class Joining
{
    /// <summary>Whether friends may join now. Turn it off where it makes no sense (a cutscene, a full party, a ranked match).</summary>
    public static bool Allowed { get; set; } = true;

    /// <summary>
    /// The address friends join with, when the game knows better than the engine (a lobby service of its own): anything
    /// <see cref="Session.Connect"/> takes. Null: the engine works it out.
    /// </summary>
    public static string? Address { get; set; }

    /// <summary>The address friends are given now; null when they cannot join (<see cref="Problem"/> says why).</summary>
    public static string? SharedAddress => SocialHub.Instance.Status?.JoinAddress;

    /// <summary>Why friends cannot join now, for the developer (English); null when they can.</summary>
    public static string? Problem => SocialHub.Instance.Problem;

    /// <summary>The game of a friend this player asked to join and has not been taken to yet (<see cref="JoinRequested"/>).</summary>
    public static JoinRequest? Request => SocialHub.Instance.Request;

    /// <summary>Friends who ask to be let into this player's game (<see cref="JoinAsked"/>), the oldest first.</summary>
    public static IReadOnlyList<JoinAsk> Asks => SocialHub.Instance.Asks;

    /// <summary>A platform can open its window for inviting friends now (for an "Invite friends" button).</summary>
    public static bool CanInvite => SocialHub.Instance.CanInvite;

    /// <summary>Opens the platform's window for inviting friends (the Steam overlay).</summary>
    /// <returns>False when no platform has one now, or friends cannot join.</returns>
    /// <example>
    /// <code>
    /// inviteButton.Visible = Joining.CanInvite;
    /// inviteButton.Clicked += () =&gt; Joining.Invite();
    /// </code>
    /// </example>
    public static bool Invite() => SocialHub.Instance.Invite();

    /// <summary>
    /// For platform packages and a game's own lobbies: this player asked to join a friend's game. The usual way follows
    /// (<see cref="JoinRequested"/>, then <see cref="Session.Connect"/>). May be called from any thread.
    /// </summary>
    /// <param name="request">Where, and who invited them.</param>
    public static void Raise(JoinRequest request) => SocialHub.Instance.Raise(request);
}

/// <summary>A friend's game this player asked to join, by a platform's Join button or an invitation.</summary>
public sealed class JoinRequest
{
    /// <summary>The address for <see cref="Session.Connect"/>.</summary>
    public required string Address { get; init; }
    /// <summary>Where it came from ("steam", "discord").</summary>
    public string Platform { get; init; } = "";
    /// <summary>The friend's name, when the platform said it.</summary>
    public string? FriendName { get; init; }
    /// <summary>The friend's id on the platform, when it said it.</summary>
    public string? FriendId { get; init; }

    internal enum Answer { Waiting, Held, Accepted, Dismissed }
    internal volatile Answer State;

    /// <summary>The game decides: nothing happens until <see cref="Accept"/> or <see cref="Dismiss"/> (without it the player joins in the next frame).</summary>
    public void Hold()
    {
        if (State == Answer.Waiting) State = Answer.Held;
    }

    /// <summary>Joins: the player leaves the game they are in (a local game with a slot is saved) and connects.</summary>
    public void Accept()
    {
        if (State != Answer.Dismissed) State = Answer.Accepted;
    }

    /// <summary>Forgets it.</summary>
    public void Dismiss()
    {
        if (State != Answer.Accepted) State = Answer.Dismissed;
    }
}

/// <summary>A friend who asks to be let into this player's game (Discord: "Ask to join").</summary>
public sealed class JoinAsk
{
    private readonly Action<bool> _answer;
    private int _answered;

    internal double Until;

    /// <summary>A request to join.</summary>
    /// <param name="platform">Where it came from ("discord").</param>
    /// <param name="userId">The asking player's id there.</param>
    /// <param name="userName">Their name.</param>
    /// <param name="answer">Called once, with the answer.</param>
    public JoinAsk(string platform, string userId, string userName, Action<bool> answer)
    {
        Platform = platform;
        UserId = userId;
        UserName = userName;
        _answer = answer;
    }

    /// <summary>Where it came from ("discord").</summary>
    public string Platform { get; }
    /// <summary>The asking player's id on the platform.</summary>
    public string UserId { get; }
    /// <summary>The asking player's name.</summary>
    public string UserName { get; }

    /// <summary>Lets them in: the platform gives their game the address.</summary>
    public void Accept() => Answer(true);
    /// <summary>Turns them down.</summary>
    public void Reject() => Answer(false);

    internal bool Answered => Volatile.Read(ref _answered) != 0;

    private void Answer(bool yes)
    {
        if (Interlocked.Exchange(ref _answered, 1) == 0) _answer(yes);
    }
}

/// <summary>
/// Client: this player asked to join a friend's game (<see cref="Joining.Request"/>). Sent to the client's own systems; unless
/// one of them holds the request, the player joins in the next frame.
/// </summary>
/// <example>
/// <code>
/// [Handler]
/// void OnJoin(in JoinRequested e) =&gt; Log.Info($"joining {Joining.Request?.Address}");
/// </code>
/// </example>
[Event("MultiEngine.JoinRequested")]
public partial struct JoinRequested : IEvent { }

/// <summary>
/// Client: a friend asks to be let into this player's game; the newest of <see cref="Joining.Asks"/>. Platforms show their own
/// question too, so a game does not have to.
/// </summary>
/// <example>
/// <code>
/// [Handler]
/// void OnAsked(in JoinAsked e)
/// {
///     var ask = Joining.Asks[^1];
///     ShowQuestion($"{ask.UserName} wants to join", yes: ask.Accept, no: ask.Reject);
/// }
/// </code>
/// </example>
[Event("MultiEngine.JoinAsked")]
public partial struct JoinAsked : IEvent { }
