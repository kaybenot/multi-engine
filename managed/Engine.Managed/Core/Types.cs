namespace MultiEngine;

/// <summary>Entity handle. Same value on the server and on every client that sees the entity.</summary>
public readonly record struct EntityId(uint Value)
{
    public static EntityId None => default;
    public bool IsValid => Value != 0;
    public override string ToString() => $"#{Value}";
}

/// <summary>
/// Reference to a project asset (model, prefab, ...). Assign it in the editor by dragging an
/// asset onto the field. Stays valid when the asset file is renamed or moved.
/// </summary>
public readonly record struct AssetRef(ulong Id)
{
    public static AssetRef None => default;
    public bool IsValid => Id != 0;
    public override string ToString() => Id.ToString("x16");
}

/// <summary>A connected client, as seen by the server.</summary>
public readonly record struct Player(uint Id)
{
    public static Player None => default;
    public bool IsValid => Id != 0;
    public override string ToString() => $"Player{Id}";
}

/// <summary>Implemented by the source generator for every [Component] struct.</summary>
public interface IComponent
{
    static abstract string ComponentName { get; }
    static abstract FieldLayout[] GetFieldLayout();
}

/// <summary>Implemented by the source generator for every [Event] struct.</summary>
public interface IEvent
{
    static abstract string EventName { get; }
    static abstract FieldLayout[] GetFieldLayout();
}

/// <summary>Non-generic marker, used to discover messages by reflection.</summary>
public interface IRpcMessage { }

/// <summary>Implemented by the source generator for every [ServerRpc]/[ClientRpc] record.</summary>
public interface IRpcMessage<TSelf> : IRpcMessage where TSelf : IRpcMessage<TSelf>
{
    /// <summary>FNV-1a hash of <see cref="RpcName"/> — the same formula the C++ side uses.</summary>
    static abstract uint RpcId { get; }
    static abstract string RpcName { get; }
    static abstract RpcDirection RpcDirection { get; }
    static abstract bool RpcReliable { get; }
    void Write(ref NetWriter writer);
    static abstract TSelf Read(ref NetReader reader);
}
