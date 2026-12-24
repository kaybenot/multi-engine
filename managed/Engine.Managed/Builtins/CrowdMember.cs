namespace MultiEngine;

/// <summary>
/// Marks one of many: a passer-by, a zombie of a horde, a fish of a shoal. Farther from a player than
/// <see cref="Distance"/> it is sent simplified: its place comes a few times a second together with
/// everybody's around it (about 4 bytes each instead of an update of its own), and that player's client
/// knows only the components that make up its look (Transform, Model, Animator, ...). Closer it is an
/// entity like any other. Entities with a HistoryShape or in a high-fidelity group, the player's own ones
/// and the player of a local game are not affected. Server only: never sent to clients.
/// Registered by package me.netcode.
/// </summary>
/// <example>
/// <code>
/// // simplified beyond Project Settings &gt; Network &gt; Crowds &gt; Simplify distance
/// World.Add&lt;CrowdMember&gt;(npc);
/// </code>
/// </example>
[Component("MultiEngine.CrowdMember")]
public partial struct CrowdMember : IComponent
{
    /// <summary>Meters from the player; 0 = the project's Simplify distance.</summary>
    public float Distance;
}
