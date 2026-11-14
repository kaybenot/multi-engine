namespace MultiEngine;

/// <summary>
/// Part of the level that never moves and has no logic: terrain, rocks, buildings, trees. Never
/// replicated: the server and every client load these entities from the scene themselves, so they
/// cost no bandwidth however many there are. The server keeps only those it simulates with
/// (colliders, terrain, water); clients keep all of them, with their own local ids — a static entity
/// has no identity on the network, so do not send its id in messages. Registered by package me.netcode.
/// </summary>
/// <remarks>
/// Mark entities Static in the editor (Inspector: "Mark Static"). Adding it at run time to an entity
/// the clients already see makes it disappear from them: use it in scenes only.
/// </remarks>
[Component("MultiEngine.Static")]
public partial struct Static : IComponent
{
    /// <summary>Unused (a component needs at least one field).</summary>
    public byte Reserved;
}
