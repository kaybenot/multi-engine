namespace MultiEngine;

/// <summary>
/// A set of collision layers (bit n = layer n, 0..31) for physics queries. Layers are named in
/// Project Settings > Physics > Layers; the generated <c>PhysicsLayers</c> class has a constant per
/// name (<c>PhysicsLayers.Player</c> = its number). Queries take <c>LayerMask? layers = null</c>:
/// null means every layer.
/// </summary>
/// <param name="Bits">Bit n set = layer n is in the set.</param>
/// <example>
/// <code>
/// var enemies = LayerMask.Of(PhysicsLayers.Enemy) | LayerMask.Of(PhysicsLayers.Boss);
/// if (Physics.Raycast(eye, forward, 30f, out var hit, ignore: self, layers: enemies)) ...
/// var notPlayers = LayerMask.All.Without(PhysicsLayers.Player);
/// </code>
/// </example>
public readonly record struct LayerMask(uint Bits)
{
    /// <summary>Every layer.</summary>
    public static LayerMask All => new(uint.MaxValue);

    /// <summary>No layer (a query with it finds nothing).</summary>
    public static LayerMask None => new(0);

    /// <summary>One layer.</summary>
    /// <param name="layer">Layer number 0..31 (e.g. <c>PhysicsLayers.Player</c>).</param>
    public static LayerMask Of(uint layer) => new(Bit(layer));

    /// <summary>Two layers.</summary>
    /// <param name="a">A layer number.</param>
    /// <param name="b">Another layer number.</param>
    public static LayerMask Of(uint a, uint b) => new(Bit(a) | Bit(b));

    /// <summary>Three layers.</summary>
    /// <param name="a">A layer number.</param>
    /// <param name="b">Another layer number.</param>
    /// <param name="c">A third layer number.</param>
    public static LayerMask Of(uint a, uint b, uint c) => new(Bit(a) | Bit(b) | Bit(c));

    /// <summary>This set plus a layer.</summary>
    /// <param name="layer">Layer number 0..31.</param>
    public LayerMask With(uint layer) => new(Bits | Bit(layer));

    /// <summary>This set without a layer.</summary>
    /// <param name="layer">Layer number 0..31.</param>
    public LayerMask Without(uint layer) => new(Bits & ~Bit(layer));

    /// <summary>Whether the layer is in the set.</summary>
    /// <param name="layer">Layer number 0..31.</param>
    public bool Contains(uint layer) => (Bits & Bit(layer)) != 0;

    /// <summary>Layers in either set.</summary>
    /// <param name="a">A set.</param>
    /// <param name="b">Another set.</param>
    public static LayerMask operator |(LayerMask a, LayerMask b) => new(a.Bits | b.Bits);

    /// <summary>Layers in both sets.</summary>
    /// <param name="a">A set.</param>
    /// <param name="b">Another set.</param>
    public static LayerMask operator &(LayerMask a, LayerMask b) => new(a.Bits & b.Bits);

    private static uint Bit(uint layer) => layer < 32 ? 1u << (int)layer : 0u;
}
