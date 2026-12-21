using MultiEngine;

namespace Samples.RagdollAndMachines;

/// <summary>
/// State of the Ragdoll and Machines sample (package me.physics): when the ragdoll gets its next push. Kept in a
/// component, not in the system, so it survives a hot reload. No [Sync]: only the server needs it.
/// </summary>
[Component]
public partial struct RagdollSample : IComponent
{
    /// <summary>Seconds until the ragdoll is pushed again.</summary>
    public float NextPush;
    /// <summary>The ragdoll's chest (pushed by the sample).</summary>
    public EntityId Chest;
}
