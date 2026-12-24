namespace MultiEngine;

/// <summary>How a field is encoded on the wire (filled in by the source generator). Must match me::FieldKind (C++).</summary>
public enum FieldKind : byte
{
    /// <summary>Bytes copied as they are (unmanaged structs).</summary>
    Raw = 0,
    /// <summary>A bool: one byte.</summary>
    Bool = 1,
    /// <summary>A signed integer: zigzag varint.</summary>
    Int = 2,
    /// <summary>An unsigned integer: varint.</summary>
    UInt = 3,
    /// <summary>A float: 4 bytes, or fewer bits with [Quantize].</summary>
    Float = 4,
    /// <summary>A Vector3: 3 floats, or fewer bits with [Quantize].</summary>
    Vec3 = 5,
    /// <summary>An <see cref="AssetRef"/>.</summary>
    Asset = 6,
    /// <summary>A <see cref="FixedString64"/>: only the used bytes are sent.</summary>
    String = 7,
    /// <summary>A Quaternion (rotation): "smallest three", 32 bits.</summary>
    Quat = 8,
    /// <summary>A <see cref="MultiEngine.Curve"/>: its keys are sent.</summary>
    Curve = 9,
}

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

/// <summary>Which way a message travels (filled in by the source generator).</summary>
public enum RpcDirection : byte
{
    /// <summary>From a client to the server: <see cref="ServerRpcAttribute"/>.</summary>
    ToServer = 0,
    /// <summary>From the server to clients: <see cref="ClientRpcAttribute"/>.</summary>
    ToClient = 1,
}

/// <summary>
/// Marks a struct as a component: plain data attached to entities. The struct must be
/// <c>partial</c> and unmanaged (no strings, arrays or classes — see <see cref="FixedString64"/>).
/// Its memory lives in the C++ world, so <see cref="World.Get{T}"/> returns a <c>ref</c> straight into it.
/// </summary>
/// <remarks>
/// Fields marked <see cref="SyncAttribute"/> are replicated to clients; the others exist only on
/// the server. A parameterless constructor sets the defaults the editor shows when the component
/// is added. Components appear in the editor's Inspector (Add component) as soon as the scripts
/// are built, under "Game (C#)" in the group given by <see cref="Category"/>.
/// </remarks>
/// <example>
/// <code>
/// [Component]
/// public partial struct Health : IComponent
/// {
///     [Sync(SyncMode.Reliable)] public int Current;
///     [Sync(SyncMode.Reliable)] public int Max;
///     public float RegenTimer;            // server only
///
///     public Health() { Current = Max = 100; }
/// }
///
/// [Component(Category = "Combat/Weapons")]  // Add Component: Game (C#) > Combat > Weapons
/// public partial struct Ammo : IComponent { [Sync(SyncMode.Reliable)] public int Count; }
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Struct, Inherited = false)]
public sealed class ComponentAttribute : Attribute
{
    /// <summary>A component named after its full type name (namespace + name).</summary>
    public ComponentAttribute() { }
    /// <summary>A component with an explicit name (keeps saved scenes working when the type is renamed or moved).</summary>
    /// <param name="name">Wire name; defaults to the full type name.</param>
    public ComponentAttribute(string name) { Name = name; }
    /// <summary>The explicit name, or null for the full type name.</summary>
    public string? Name { get; }
    /// <summary>
    /// Where the editor lists the component (Inspector &gt; Add Component, the Component menu): a group path under
    /// "Game (C#)", parts separated by '/', e.g. <c>"Combat/Weapons"</c>. Null or empty: "Other". Only the editor
    /// uses it: changing it changes nothing in saved scenes, on the network or in the schema.
    /// </summary>
    public string? Category { get; set; }
    /// <summary>
    /// How much the component matters when a player's connection has no room for everything (1: normal). Entities whose
    /// changed components have a higher priority are sent first, and of many entities coming into view at once they
    /// appear first; the ones with a lower priority wait longer, but always come.
    /// </summary>
    /// <remarks>
    /// Any number above 0, compared with the other components of the game: 4 is worth waiting four times as long. An
    /// entity counts as its most important changed component, so give a high priority to what must be seen at once (a
    /// projectile) and one below 1 to what may come late (a decoration's state). Project Settings &gt; Network &gt;
    /// Crowds &gt; Component priorities overrides it. Only the server uses it: it is not part of the schema.
    /// </remarks>
    /// <example>
    /// <code>
    /// [Component(NetPriority = 4)]
    /// public partial struct Projectile : IComponent { [Sync, Quantize(-200f, 200f, 16)] public Vector3 Velocity; }
    /// </code>
    /// </example>
    public float NetPriority { get; set; } = 1f;
}

/// <summary>
/// Marks a struct as an event: something that happened, told to whoever is interested in this
/// world (other systems, UI) — see <see cref="EventBus"/>. The struct must be <c>partial</c> and
/// unmanaged, like a component. Events never leave their world; to tell the other side, send an RPC.
/// </summary>
/// <example>
/// <code>
/// [Event]
/// public partial struct DamageTaken : IEvent
/// {
///     public EntityId Entity;
///     public int Amount;
/// }
///
/// // emit (any system of the same world):
/// Events.Emit(new DamageTaken { Entity = target, Amount = 10 });
///
/// // handle:
/// [Handler] private void OnDamage(in DamageTaken e) { ... }
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Struct, Inherited = false)]
public sealed class EventAttribute : Attribute
{
    /// <summary>An event named after its full type name.</summary>
    public EventAttribute() { }
    /// <summary>An event with an explicit name.</summary>
    /// <param name="name">Event name (shown in the editor); defaults to the full type name.</param>
    public EventAttribute(string name) { Name = name; }
    /// <summary>The explicit name, or null for the full type name.</summary>
    public string? Name { get; }
}

/// <summary>Replicates this component field to clients. Fields without [Sync] stay on the server.</summary>
/// <remarks>
/// Only changes are sent: the server compares each replicated field with what every client
/// last confirmed. On the server, writing through <see cref="World.Get{T}"/>'s ref is all it takes.
/// </remarks>
/// <example>
/// <code>
/// [Sync, Quantize(-50f, 50f, 14)] public Vector3 Velocity;   // changes every tick: fewer bits
/// [Sync(SyncMode.Reliable)] public int Level;             // rare, must arrive
/// [Sync(SyncMode.OwnerOnly)] public int Gold;             // only the owner sees it
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Field)]
public sealed class SyncAttribute : Attribute
{
    /// <summary>Replicates the field.</summary>
    /// <param name="mode">How and to whom; Unreliable when omitted.</param>
    public SyncAttribute(SyncMode mode = SyncMode.Unreliable) { Mode = mode; }
    /// <summary>How and to whom the field is replicated.</summary>
    public SyncMode Mode { get; }
}

/// <summary>Sends a float / Vector3 field with fewer bits: maps [min, max] onto <c>bits</c> bits.</summary>
/// <remarks>
/// The precision is (max - min) / (2^bits - 1); values outside the range are clamped. 12 bits for
/// an angle in [-π, π] gives about 0.09°.
/// </remarks>
/// <example>
/// <code>
/// [Sync, Quantize(0f, 1f, 8)] public float Charge;   // 0..1 in one byte
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Field)]
public sealed class QuantizeAttribute : Attribute
{
    /// <summary>Quantizes the field.</summary>
    /// <param name="min">Smallest value sent.</param>
    /// <param name="max">Largest value sent (greater than <paramref name="min"/>).</param>
    /// <param name="bits">Bits per value (per axis for Vector3), 1 to 32.</param>
    public QuantizeAttribute(float min, float max, int bits) { Min = min; Max = max; Bits = bits; }
    /// <summary>Smallest value sent.</summary>
    public float Min { get; }
    /// <summary>Largest value sent.</summary>
    public float Max { get; }
    /// <summary>Bits per value.</summary>
    public int Bits { get; }
}

/// <summary>Marks a float / Vector3 field as an angle in radians, so it replicates modulo a full turn.</summary>
/// <remarks>
/// Before it is sent the value is wrapped into the [Quantize] range (or [-π, π) with 16 bits, about
/// 0.005°, when there is no [Quantize]) instead of being clamped: a server that keeps adding to a yaw
/// (<c>Yaw += speed * dt</c>) is seen by clients as the same angle, not one stuck at π.
/// The client receives the wrapped value (within the range), not the server's raw number.
/// </remarks>
/// <example>
/// <code>
/// [Sync, Angle] public float Heading;                                  // 16 bits
/// [Sync, Angle, Quantize(-MathF.PI, MathF.PI, 10)] public float Spin;  // 10 bits
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Field)]
public sealed class AngleAttribute : Attribute
{
}

/// <summary>
/// Not part of a saved game (<see cref="SaveGames"/>): on a [Component] struct the whole component, on a field
/// that field. A loaded game leaves it out: the component is missing, the field has its default value.
/// </summary>
/// <remarks>
/// For momentary state and caches the game rebuilds by itself (a path the AI found, a target it aims at, a
/// timer of an effect that is playing). Scene and prefab files keep everything: they are what you made in
/// the editor, not the state of a game.
/// </remarks>
/// <example>
/// <code>
/// [Component]
/// public partial struct Enemy
/// {
///     [Sync] public int Health;
///     [Transient] public EntityId Target;     // chosen again after loading
/// }
///
/// [Component, Transient]
/// public partial struct PathCache { public int Next; }   // not saved at all
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Field | AttributeTargets.Struct)]
public sealed class TransientAttribute : Attribute
{
}

/// <summary>A message the client sends to the server. Declare as <c>partial record Name(params...)</c>.</summary>
/// <remarks>
/// Send it from a client system with <see cref="ClientNet.Send{T}"/>; handle it in a server
/// system with <c>[Handler] void OnName(Player from, Name msg)</c>. The serialization is
/// generated. Treat the content as untrusted: it comes from a player's machine.
/// </remarks>
/// <example>
/// <code>
/// [ServerRpc]
/// public partial record UseItem(int Slot, EntityId Target);
///
/// // client:
/// Net.Send(new UseItem(2, target));
///
/// // server:
/// [Handler] private void OnUseItem(Player from, UseItem msg) { ... }
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Class | AttributeTargets.Struct, Inherited = false)]
public sealed class ServerRpcAttribute : Attribute
{
    /// <summary>True (default): arrives, in order. False: may be lost, for frequent cosmetic messages.</summary>
    public bool Reliable { get; set; } = true;
}

/// <summary>A message the server sends to clients. Declare as <c>partial record Name(params...)</c>.</summary>
/// <remarks>
/// Send it from a server system with <see cref="ServerNet.Send{T}"/> (one player),
/// <see cref="ServerNet.SendNearby{T}"/> (everyone who sees an entity) or
/// <see cref="ServerNet.Broadcast{T}"/>; handle it in a client system with
/// <c>[Handler] void OnName(Name msg)</c>. For state that persists, prefer a [Sync] component
/// field: late joiners get it too.
/// </remarks>
/// <example>
/// <code>
/// [ClientRpc(Reliable = false)]
/// public partial record PlayEffect(EntityId At, int Effect);
///
/// // server:
/// Net.SendNearby(target, new PlayEffect(target, 3));
///
/// // client:
/// [Handler] private void OnPlayEffect(PlayEffect msg) { ... }
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Class | AttributeTargets.Struct, Inherited = false)]
public sealed class ClientRpcAttribute : Attribute
{
    /// <summary>True (default): arrives, in order. False: may be lost, for frequent cosmetic messages.</summary>
    public bool Reliable { get; set; } = true;
}

/// <summary>
/// Marks a system method as a message or event handler.
/// Messages — server: <c>void Name(Player from, TMessage msg)</c>, client: <c>void Name(TMessage msg)</c>.
/// Events (both sides): <c>void Name(in TEvent e)</c>; called when the event is dispatched (after the
/// system that emitted it has finished its callback), never in the middle of the emitter.
/// </summary>
/// <remarks>
/// Handlers may be private. The analyzer checks their shape as you type (rules ME101, ME102, ME104).
/// </remarks>
/// <example>
/// <code>
/// public sealed class CombatSystem : ServerSystem
/// {
///     [Handler] private void OnAttack(Player from, Attack msg) { ... }       // [ServerRpc] Attack
///     [Handler] private void OnDied(in Died e) { ... }                        // [Event] Died
/// }
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Method)]
public sealed class HandlerAttribute : Attribute { }

/// <summary>Systems run in ascending order (default 0), ties broken by type name.</summary>
/// <example>
/// <code>
/// [UpdateOrder(-10)]   // before the systems with the default order
/// public sealed class InputSystem : ClientSystem { ... }
/// </code>
/// </example>
[AttributeUsage(AttributeTargets.Class, Inherited = false)]
public sealed class UpdateOrderAttribute : Attribute
{
    /// <summary>Sets the order.</summary>
    /// <param name="order">Lower runs earlier; the default is 0.</param>
    public UpdateOrderAttribute(int order) { Order = order; }
    /// <summary>Lower runs earlier.</summary>
    public int Order { get; }
}

/// <summary>Describes one component field. Produced by the source generator.</summary>
/// <param name="Name">The field's name.</param>
/// <param name="Offset">Byte offset in the struct.</param>
/// <param name="Size">Size in bytes.</param>
/// <param name="Kind">Wire encoding.</param>
/// <param name="Mode">Replication mode (None when not [Sync]).</param>
/// <param name="QuantBits">Bits per value with [Quantize], else 0.</param>
/// <param name="QuantMin">[Quantize] minimum.</param>
/// <param name="QuantMax">[Quantize] maximum.</param>
/// <param name="Flags">Field flags: 1 = an [Angle] (wrapped into the quantization range before it is sent).</param>
public readonly record struct FieldLayout(
    string Name, uint Offset, uint Size, FieldKind Kind, SyncMode Mode, byte QuantBits, float QuantMin, float QuantMax, byte Flags = 0);
