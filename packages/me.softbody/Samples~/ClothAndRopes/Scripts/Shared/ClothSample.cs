using System.Numerics;
using MultiEngine;

namespace Samples.ClothAndRopes;

/// <summary>State of the Cloth and Ropes sample (package me.softbody). Kept in a component, so it survives a hot reload.</summary>
[Component]
public partial struct ClothSample : IComponent
{
    /// <summary>Seconds until the next blast.</summary>
    public float NextBlast;
    /// <summary>The box that is thrown through the curtain again and again.</summary>
    public EntityId Box;
    /// <summary>The jelly the blast throws up.</summary>
    public EntityId Jelly;
}

/// <summary>A blast went off: every client pushes its own cloth and ropes.</summary>
[ClientRpc] public partial record Blast(Vector3 Center);
