using MultiEngine;

namespace Samples.SeveralColliders;

/// <summary>What the sample remembers between ticks (a singleton).</summary>
[Component]
public partial struct SeveralCollidersSample : IComponent
{
    public float NextShot;
    public int Shots;
    /// <summary>The tank's turret: a shape of the tank's body that turns.</summary>
    public EntityId Turret;
    public EntityId Tank;
    /// <summary>The table's leg that is broken off.</summary>
    public EntityId Leg;
}
