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
/// <remarks>
/// In JSON (database records, prefs, the game's own data files) it is the id in hex as a text
/// (<c>"4b44c0b2497cad63"</c>, empty for none), also as a dictionary key.
/// </remarks>
[System.Text.Json.Serialization.JsonConverter(typeof(AssetRefJsonConverter))]
public readonly record struct AssetRef(ulong Id)
{
    /// <summary>No asset (the default value).</summary>
    public static AssetRef None => default;
    /// <summary>True if an asset is set.</summary>
    public bool IsValid => Id != 0;
    /// <summary>The id in hex, as in the .meta file.</summary>
    public override string ToString() => Id.ToString("x16");

    /// <summary>
    /// The asset of an id in hex, as <see cref="ToString"/> writes it and .meta files hold it. An empty text is
    /// <see cref="None"/>; false when the text is not an id.
    /// </summary>
    /// <param name="text">Up to 16 hex digits.</param>
    /// <param name="asset">The asset, or <see cref="None"/>.</param>
    public static bool TryParse(string? text, out AssetRef asset)
    {
        asset = default;
        if (string.IsNullOrWhiteSpace(text)) return true;
        if (!ulong.TryParse(text.AsSpan().Trim(), System.Globalization.NumberStyles.HexNumber, System.Globalization.CultureInfo.InvariantCulture, out ulong id))
            return false;
        asset = new AssetRef(id);
        return true;
    }
}

/// <summary><see cref="AssetRef"/> in JSON: the id in hex as a text; also reads a number and the older {"Id": n} form.</summary>
internal sealed class AssetRefJsonConverter : System.Text.Json.Serialization.JsonConverter<AssetRef>
{
    public override AssetRef Read(ref System.Text.Json.Utf8JsonReader reader, Type typeToConvert, System.Text.Json.JsonSerializerOptions options)
    {
        switch (reader.TokenType)
        {
            case System.Text.Json.JsonTokenType.String:
                return AssetRef.TryParse(reader.GetString(), out var parsed) ? parsed : throw new System.Text.Json.JsonException("not an asset id (hex expected)");
            case System.Text.Json.JsonTokenType.Number:
                return new AssetRef(reader.GetUInt64());
            case System.Text.Json.JsonTokenType.Null:
                return default;
            case System.Text.Json.JsonTokenType.StartObject:
            {
                ulong id = 0;
                while (reader.Read() && reader.TokenType != System.Text.Json.JsonTokenType.EndObject)
                {
                    if (reader.TokenType != System.Text.Json.JsonTokenType.PropertyName) continue;
                    bool isId = reader.ValueTextEquals("Id") || reader.ValueTextEquals("id");
                    reader.Read();
                    if (isId && reader.TokenType == System.Text.Json.JsonTokenType.Number) id = reader.GetUInt64();
                    else reader.Skip();
                }
                return new AssetRef(id);
            }
            default:
                throw new System.Text.Json.JsonException("not an asset id");
        }
    }

    public override void Write(System.Text.Json.Utf8JsonWriter writer, AssetRef value, System.Text.Json.JsonSerializerOptions options) =>
        writer.WriteStringValue(value.IsValid ? value.ToString() : "");

    public override AssetRef ReadAsPropertyName(ref System.Text.Json.Utf8JsonReader reader, Type typeToConvert, System.Text.Json.JsonSerializerOptions options) =>
        AssetRef.TryParse(reader.GetString(), out var parsed) ? parsed : throw new System.Text.Json.JsonException("not an asset id (hex expected)");

    public override void WriteAsPropertyName(System.Text.Json.Utf8JsonWriter writer, AssetRef value, System.Text.Json.JsonSerializerOptions options) =>
        writer.WritePropertyName(value.ToString());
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
