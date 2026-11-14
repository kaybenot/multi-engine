namespace MultiEngine;

/// <summary>Entity handle. Same value on the server and on every client that sees the entity.</summary>
/// <param name="Value">The raw id; 0 means no entity.</param>
/// <remarks>
/// An id can outlive its entity: check <see cref="World.IsAlive"/> before using one you kept
/// (in a component field, for example). Ids can be sent in messages and stored in components.
/// </remarks>
public readonly record struct EntityId(uint Value)
{
    /// <summary>No entity (the default value).</summary>
    public static EntityId None => default;
    /// <summary>True if this refers to an entity (it may still have been destroyed since).</summary>
    public bool IsValid => Value != 0;
    /// <summary>"#123".</summary>
    public override string ToString() => $"#{Value}";
}

/// <summary>
/// Reference to a project asset (model, prefab, ...). Assign it in the editor by dragging an
/// asset onto the field. Stays valid when the asset file is renamed or moved.
/// </summary>
/// <param name="Id">The asset's id (from its .meta file); 0 means none.</param>
public readonly record struct AssetRef(ulong Id)
{
    /// <summary>No asset (the default value).</summary>
    public static AssetRef None => default;
    /// <summary>True if an asset is set.</summary>
    public bool IsValid => Id != 0;
    /// <summary>The id in hex, as in the .meta file.</summary>
    public override string ToString() => Id.ToString("x16");
}

/// <summary>A connected client, as seen by the server.</summary>
/// <param name="Id">The connection's id; 0 means none.</param>
/// <remarks>
/// The server gets it in <see cref="ServerSystem.OnPlayerConnected"/> and as the first parameter
/// of [Handler]s; a client gets its own in <see cref="ClientSystem.OnConnected"/>. Give a player an
/// entity with <see cref="World.SetOwner"/>.
/// </remarks>
public readonly record struct Player(uint Id)
{
    /// <summary>No player (the default value; also the owner of server-owned entities).</summary>
    public static Player None => default;
    /// <summary>True if this refers to a connection.</summary>
    public bool IsValid => Id != 0;
    /// <summary>"Player3".</summary>
    public override string ToString() => $"Player{Id}";

    /// <summary>
    /// Who the player is: the account the server verified in the handshake (package me.auth). Use its
    /// <see cref="MultiEngine.Account.AccountId"/> as the key of everything saved about the player.
    /// </summary>
    /// <remarks>
    /// On the server (server and global systems): every connected player's. On a client: only its own
    /// (<c>Net.Self.Account</c>). Null for a player who has left, and in projects without the me.auth
    /// package (the server takes everyone then, without accounts).
    /// </remarks>
    public Account? Account => Accounts.Of(this);
}

/// <summary>
/// Implemented by the source generator for every [Component] struct: declare
/// <c>[Component] public partial struct Name : IComponent</c> and leave the members to the generator.
/// </summary>
public interface IComponent
{
    /// <summary>The component's name (the [Component] name, or the full type name).</summary>
    static abstract string ComponentName { get; }
    /// <summary>Offsets, sizes and replication of every field, for the C++ engine and the editor.</summary>
    static abstract FieldLayout[] GetFieldLayout();
}

/// <summary>
/// Implemented by the source generator for every [Event] struct: declare
/// <c>[Event] public partial struct Name : IEvent</c> and leave the members to the generator.
/// </summary>
public interface IEvent
{
    /// <summary>The event's name (the [Event] name, or the full type name).</summary>
    static abstract string EventName { get; }
    /// <summary>The event's fields, for the editor's Events window.</summary>
    static abstract FieldLayout[] GetFieldLayout();
}

/// <summary>Non-generic marker, used to discover messages by reflection.</summary>
public interface IRpcMessage { }

/// <summary>Implemented by the source generator for every [ServerRpc]/[ClientRpc] record.</summary>
public interface IRpcMessage<TSelf> : IRpcMessage where TSelf : IRpcMessage<TSelf>
{
    /// <summary>FNV-1a hash of <see cref="RpcName"/> — the same formula the C++ side uses.</summary>
    static abstract uint RpcId { get; }
    /// <summary>The full type name of the message.</summary>
    static abstract string RpcName { get; }
    /// <summary>ToServer for [ServerRpc], ToClient for [ClientRpc].</summary>
    static abstract RpcDirection RpcDirection { get; }
    /// <summary>The attribute's Reliable setting.</summary>
    static abstract bool RpcReliable { get; }
    /// <summary>Serializes the message's parameters (generated).</summary>
    /// <param name="writer">The payload being written.</param>
    void Write(ref NetWriter writer);
    /// <summary>Reads a message written by <see cref="Write"/> (generated). Throws <see cref="NetReadException"/> on bad input.</summary>
    /// <param name="reader">The received payload.</param>
    static abstract TSelf Read(ref NetReader reader);
}
