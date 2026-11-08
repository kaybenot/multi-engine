namespace MultiEngine;

/// <summary>How a field is encoded on the wire. Must match me::FieldKind (C++).</summary>
public enum FieldKind : byte { Raw = 0, Bool = 1, Int = 2, UInt = 3, Float = 4, Vec3 = 5, Asset = 6, String = 7 }

/// <summary>How, and to whom, a component field is replicated. Must match me::SyncMode (C++).</summary>
public enum SyncMode : byte
{
    /// <summary>Never sent (server-only or local data).</summary>
    None = 0,
    /// <summary>Sent on change over the unreliable channel, re-sent until the client confirms it. Use for things that change often (movement).</summary>
    Unreliable = 1,
    /// <summary>Sent on change over the reliable, ordered channel. Use for things that change rarely but must not be missed (HP, level).</summary>
    Reliable = 2,
    /// <summary>Like Reliable, but only the owning client receives it (gold, inventory).</summary>
    OwnerOnly = 3,
}

public enum RpcDirection : byte { ToServer = 0, ToClient = 1 }

/// <summary>
/// Marks a struct as a component. The struct must be <c>partial</c> and unmanaged (no references).
/// Its memory lives in the C++ world, so <c>World.Get&lt;T&gt;</c> returns a <c>ref</c> straight into it.
/// </summary>
[AttributeUsage(AttributeTargets.Struct, Inherited = false)]
public sealed class ComponentAttribute : Attribute
{
    public ComponentAttribute() { }
    /// <param name="name">Wire name; defaults to the full type name.</param>
    public ComponentAttribute(string name) { Name = name; }
    public string? Name { get; }
}

/// <summary>Replicates this component field to clients. Fields without [Sync] stay on the server.</summary>
[AttributeUsage(AttributeTargets.Field)]
public sealed class SyncAttribute : Attribute
{
    public SyncAttribute(SyncMode mode = SyncMode.Unreliable) { Mode = mode; }
    public SyncMode Mode { get; }
}

/// <summary>Sends a float / Vector3 field with fewer bits: maps [min, max] onto <paramref name="bits"/> bits.</summary>
[AttributeUsage(AttributeTargets.Field)]
public sealed class QuantizeAttribute : Attribute
{
    public QuantizeAttribute(float min, float max, int bits) { Min = min; Max = max; Bits = bits; }
    public float Min { get; }
    public float Max { get; }
    public int Bits { get; }
}

/// <summary>A message the client sends to the server. Declare as <c>partial record Name(params...)</c>.</summary>
[AttributeUsage(AttributeTargets.Class | AttributeTargets.Struct, Inherited = false)]
public sealed class ServerRpcAttribute : Attribute
{
    public bool Reliable { get; set; } = true;
}

/// <summary>A message the server sends to clients. Declare as <c>partial record Name(params...)</c>.</summary>
[AttributeUsage(AttributeTargets.Class | AttributeTargets.Struct, Inherited = false)]
public sealed class ClientRpcAttribute : Attribute
{
    public bool Reliable { get; set; } = true;
}

/// <summary>
/// Marks a system method as a message handler.
/// Server: <c>void Name(Player from, TMessage msg)</c>. Client: <c>void Name(TMessage msg)</c>.
/// </summary>
[AttributeUsage(AttributeTargets.Method)]
public sealed class HandlerAttribute : Attribute { }

/// <summary>Systems run in ascending order (default 0), ties broken by type name.</summary>
[AttributeUsage(AttributeTargets.Class, Inherited = false)]
public sealed class UpdateOrderAttribute : Attribute
{
    public UpdateOrderAttribute(int order) { Order = order; }
    public int Order { get; }
}

/// <summary>Describes one component field. Produced by the source generator.</summary>
public readonly record struct FieldLayout(
    string Name, uint Offset, uint Size, FieldKind Kind, SyncMode Mode, byte QuantBits, float QuantMin, float QuantMax);
