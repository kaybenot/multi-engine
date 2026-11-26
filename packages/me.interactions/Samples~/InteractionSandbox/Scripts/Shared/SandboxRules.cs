using MultiEngine;

namespace Samples.InteractionSandbox;

// Interaction Sandbox - a sample of packages me.interactions, me.actions and me.projectiles.
//
// The rules of this little fight live here, in the sample, not in the engine: the engine only says who saw what and
// when. Both sides run them: the server decides, the judging player's client predicts the same result the moment it
// sees the contact.

/// <summary>The sandbox's settings: the two actions (a scene entity has it; its fields point at the sample's files).</summary>
[Component]
public partial struct SandboxSetup : IComponent
{
    /// <summary>The swing: its Attack window is where the blade connects.</summary>
    [AssetType(AssetKind.Action)] public AssetRef Slash;
    /// <summary>The guard: its Guard window (the first 180 ms) blocks a blow and deflects an arrow.</summary>
    [AssetType(AssetKind.Action)] public AssetRef Guard;
}

/// <summary>Who fights: the players, the duelist (AI with a sword) and the archer (AI with a bow).</summary>
public enum Brain : uint
{
    /// <summary>A player: its inputs.</summary>
    Player = 0,
    /// <summary>Swings at the nearest player that comes close.</summary>
    Duelist = 1,
    /// <summary>Shoots arrows at the nearest player in range.</summary>
    Archer = 2,
}

/// <summary>A fighter of the sandbox and its score (what a game would call health is up to the game).</summary>
[Component]
public partial struct Fighter : IComponent
{
    /// <summary>Player or AI.</summary>
    public Brain Brain;
    /// <summary>Blows and arrows that hit it.</summary>
    [Sync] public int Hits;
    /// <summary>Blows it blocked and arrows it deflected.</summary>
    [Sync] public int Saves;
    /// <summary>AI: seconds until it acts again.</summary>
    public float Timer;
}

/// <summary>The outcomes of the sandbox's interactions (numbers the game chooses).</summary>
public static class Outcomes
{
    /// <summary>The blow or the arrow landed.</summary>
    public const uint Hit = 1;
    /// <summary>The target guarded in time (as it saw the blow coming).</summary>
    public const uint Blocked = 2;
    /// <summary>The arrow was guarded in time: it flies back, now the defender's.</summary>
    public const uint Deflected = 3;
    /// <summary>The swing was stopped before the blade connected in the target's view.</summary>
    public const uint Missed = 4;

    /// <summary>For the log.</summary>
    public static string Name(uint outcome) => outcome switch
    {
        Hit => "hit", Blocked => "blocked", Deflected => "deflected", Missed => "missed", _ => outcome.ToString(),
    };
}

/// <summary>The resolvers: pure functions of what the judge saw (the target, for TargetView: its guard as it pressed it
/// on its own screen).</summary>
public static class SandboxRules
{
    /// <summary>A sword blow (Project Settings > Interactions: Slash, TargetView).</summary>
    [InteractionResolver(InteractionTypes.Slash)]
    static InteractionResult Slash(in InteractionContext ctx)
    {
        // the attacker was stopped before the blade connected on the target's screen: nothing happened
        if (ctx.SourceInterrupted && !ctx.SourceInterruptedAfterView) return InteractionResult.Of(Outcomes.Missed);
        return Actions.IsInWindow(ctx.Target, ActionTags.Guard, ctx.JudgeTime)
            ? InteractionResult.Of(Outcomes.Blocked)
            : InteractionResult.Of(Outcomes.Hit);
    }

    /// <summary>An arrow (Project Settings > Interactions: Arrow, TargetView): a guard in its window deflects it.</summary>
    [InteractionResolver(InteractionTypes.Arrow)]
    static InteractionResult Arrow(in InteractionContext ctx) =>
        Actions.IsInWindow(ctx.Target, ActionTags.Guard, ctx.JudgeTime)
            ? InteractionResult.Of(Outcomes.Deflected)
            : InteractionResult.Of(Outcomes.Hit);
}
