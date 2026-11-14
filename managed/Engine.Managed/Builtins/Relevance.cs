namespace MultiEngine;

/// <summary>
/// How far away players see this entity, instead of the server's view distance (Project Settings &gt;
/// Network &gt; View distance). Bigger for landmarks, bosses or ships seen from afar; smaller for small
/// things nobody notices at a distance (saves bandwidth). Server only: never sent to clients.
/// Registered by package me.netcode.
/// </summary>
/// <example>
/// <code>
/// // a dragon everyone sees from 600 m
/// World.Add&lt;Relevance&gt;(dragon).Radius = 600f;
/// </code>
/// </example>
[Component("MultiEngine.Relevance")]
public partial struct Relevance : IComponent
{
    /// <summary>Meters; 0 = the server's view distance.</summary>
    public float Radius;
}
