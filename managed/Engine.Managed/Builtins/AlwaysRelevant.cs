namespace MultiEngine;

/// <summary>
/// Replicated to every client regardless of distance (terrain, huge colliders, world-wide state).
/// Use sparingly: every client receives these entities. Registered by package me.netcode.
/// </summary>
[Component("MultiEngine.AlwaysRelevant")]
public partial struct AlwaysRelevant : IComponent
{
    /// <summary>Unused (a component needs at least one field).</summary>
    public byte Reserved;
}
