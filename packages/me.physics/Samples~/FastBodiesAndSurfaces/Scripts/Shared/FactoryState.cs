using MultiEngine;

namespace Samples.FastBodiesAndSurfaces;

/// <summary>State of the Fast Bodies and Surfaces sample (package me.physics). No [Sync]: only the server needs it.</summary>
[Component]
public partial struct FactoryState : IComponent
{
    /// <summary>Seconds until the next shot.</summary>
    public float NextShot;
    /// <summary>Shots so far.</summary>
    public uint Shots;
    /// <summary>The crate that is thrown up through the ledge.</summary>
    public EntityId Jumper;
    /// <summary>The ball shot last.</summary>
    public EntityId Ball;
}
