using System.Collections.Concurrent;
using System.Numerics;
using System.Runtime.CompilerServices;
using MultiEngine.Interop;

namespace MultiEngine;

/// <summary>
/// The entities and components of one side (the server, or one client). Component data lives
/// in native memory: <see cref="Get{T}"/> returns a <c>ref</c> into it, so writing through the
/// ref changes the real state — on the server that is all it takes to replicate a [Sync] field.
///
/// A ref stays valid until a component of the same type is added to / removed from any entity
/// (or the entity is destroyed). Don't keep refs across those calls or across frames.
/// </summary>
public sealed unsafe class World
{
    internal readonly void* Handle;

    internal World(void* handle) { Handle = handle; }

    /// <summary>Local events of this world: see <see cref="EventBus"/>. In systems, <c>Events</c> also reads.</summary>
    public EventBus Events { get; internal set; } = null!;

    /// <summary>Creates an empty entity (server: it replicates to clients once it has replicated components and a Transform in their range).</summary>
    /// <returns>The new entity.</returns>
    /// <example>
    /// <code>
    /// var crate = World.Create();
    /// World.Add(crate, new Transform { Position = spot, Scale = Vector3.One });
    /// World.Add(crate, Collider.Box(Vector3.One));
    /// </code>
    /// </example>
    public EntityId Create() => new(Native.Api->CreateEntity(Handle));

    /// <summary>Destroys the entity and its components (server: clients see it disappear). Destroying a dead entity does nothing.</summary>
    /// <param name="entity">The entity.</param>
    public void Destroy(EntityId entity) => Native.Api->DestroyEntity(Handle, entity.Value);

    /// <summary>True if the entity exists in this world (not destroyed, and on a client: currently visible).</summary>
    /// <param name="entity">The entity.</param>
    public bool IsAlive(EntityId entity) => entity.IsValid && Native.Api->IsAlive(Handle, entity.Value) != 0;

    /// <summary>True if the entity has component <typeparamref name="T"/>.</summary>
    /// <typeparam name="T">A [Component] struct.</typeparam>
    /// <param name="entity">The entity.</param>
    public bool Has<T>(EntityId entity) where T : unmanaged, IComponent =>
        Native.Api->GetComponent(Handle, entity.Value, ComponentTypes.Id<T>(Handle)) != null;

    /// <summary>Reference to the component. Throws if the entity doesn't have it.</summary>
    /// <typeparam name="T">A [Component] struct.</typeparam>
    /// <param name="entity">The entity.</param>
    /// <returns>A reference into the world's memory: writing through it changes the component (and, on the server, replicates its [Sync] fields).</returns>
    /// <exception cref="InvalidOperationException">The entity does not have the component (use <see cref="Has{T}"/> or <see cref="TryGetRef{T}"/>).</exception>
    /// <example>
    /// <code>
    /// ref var health = ref World.Get&lt;Health&gt;(target);
    /// health.Current -= 10;          // replicated if Current is [Sync]
    /// </code>
    /// </example>
    public ref T Get<T>(EntityId entity) where T : unmanaged, IComponent
    {
        void* p = Native.Api->GetComponent(Handle, entity.Value, ComponentTypes.Id<T>(Handle));
        if (p == null) throw new InvalidOperationException($"{entity} has no {T.ComponentName}");
        return ref Unsafe.AsRef<T>(p);
    }

    /// <summary>Reference to the component, or a null ref (check with <c>Unsafe.IsNullRef</c>) — no exception.</summary>
    /// <typeparam name="T">A [Component] struct.</typeparam>
    /// <param name="entity">The entity.</param>
    /// <example>
    /// <code>
    /// ref var h = ref World.TryGetRef&lt;Health&gt;(e);
    /// if (!Unsafe.IsNullRef(ref h)) h.Current = h.Max;
    /// </code>
    /// </example>
    public ref T TryGetRef<T>(EntityId entity) where T : unmanaged, IComponent
    {
        void* p = Native.Api->GetComponent(Handle, entity.Value, ComponentTypes.Id<T>(Handle));
        if (p == null) return ref Unsafe.NullRef<T>();
        return ref Unsafe.AsRef<T>(p);
    }

    /// <summary>A copy of the component, if the entity has it.</summary>
    /// <typeparam name="T">A [Component] struct.</typeparam>
    /// <param name="entity">The entity.</param>
    /// <param name="value">The copy (default when missing). Changing it does not change the entity.</param>
    /// <returns>True if the entity has the component.</returns>
    public bool TryGet<T>(EntityId entity, out T value) where T : unmanaged, IComponent
    {
        void* p = Native.Api->GetComponent(Handle, entity.Value, ComponentTypes.Id<T>(Handle));
        value = p == null ? default : Unsafe.AsRef<T>(p);
        return p != null;
    }

    /// <summary>Adds a zero-initialized component (or returns the existing one).</summary>
    /// <typeparam name="T">A [Component] struct.</typeparam>
    /// <param name="entity">The entity.</param>
    /// <returns>A reference to the component, to fill in.</returns>
    /// <remarks>
    /// Zero-initialized means the struct's constructor does not run here; use
    /// <see cref="Add{T}(EntityId, in T)"/> with <c>new T()</c> to get its defaults.
    /// </remarks>
    /// <exception cref="InvalidOperationException">The entity is dead or the component type is not registered (scripts not built, module disabled).</exception>
    public ref T Add<T>(EntityId entity) where T : unmanaged, IComponent
    {
        void* p = Native.Api->AddComponent(Handle, entity.Value, ComponentTypes.Id<T>(Handle));
        if (p == null) throw new InvalidOperationException($"cannot add {T.ComponentName} to {entity} (dead entity or unregistered component)");
        return ref Unsafe.AsRef<T>(p);
    }

    /// <summary>Adds the component with the given value (or overwrites the existing one).</summary>
    /// <typeparam name="T">A [Component] struct.</typeparam>
    /// <param name="entity">The entity.</param>
    /// <param name="value">The initial value, e.g. <c>new Health()</c> for the constructor's defaults.</param>
    /// <returns>A reference to the component in the world.</returns>
    public ref T Add<T>(EntityId entity, in T value) where T : unmanaged, IComponent
    {
        T copy = value;  // `value` may be a component of this world (Add(clone, World.Get<T>(e))): adding one can move them all
        ref T component = ref Add<T>(entity);
        component = copy;
        return ref component;
    }

    /// <summary>Removes the component (nothing happens if the entity does not have it).</summary>
    /// <typeparam name="T">A [Component] struct.</typeparam>
    /// <param name="entity">The entity.</param>
    public void Remove<T>(EntityId entity) where T : unmanaged, IComponent =>
        Native.Api->RemoveComponent(Handle, entity.Value, ComponentTypes.Id<T>(Handle));

    /// <summary>
    /// Adds a component by its registered name, e.g. <c>"MultiEngine.ServerOnly"</c> or <c>"MultiEngine.ClientOnly"</c>
    /// (engine components without a C# type). Zero-initialized. False if no component has that name.
    /// </summary>
    public bool Add(EntityId entity, string componentName)
    {
        int id = ComponentIdOf(componentName);
        return id >= 0 && Native.Api->AddComponent(Handle, entity.Value, id) != null;
    }

    /// <summary>True if the entity has the component with that registered name.</summary>
    public bool Has(EntityId entity, string componentName)
    {
        int id = ComponentIdOf(componentName);
        return id >= 0 && Native.Api->GetComponent(Handle, entity.Value, id) != null;
    }

    /// <summary>Removes the component with that registered name (nothing happens if the entity does not have it).</summary>
    public void Remove(EntityId entity, string componentName)
    {
        int id = ComponentIdOf(componentName);
        if (id >= 0) Native.Api->RemoveComponent(Handle, entity.Value, id);
    }

    private int ComponentIdOf(string name) => ComponentTypes.IdByName(Handle, name);

    /// <summary>All entities that have component <typeparamref name="A"/>.</summary>
    /// <remarks>
    /// <c>foreach</c> allocates nothing: it walks a snapshot taken when the loop starts (a pooled buffer), so
    /// the loop may create and destroy entities and add or remove components. An entity that lost the
    /// component (or was destroyed) before its turn is skipped; entities created in the loop are not visited.
    /// <c>Length</c>, <c>FirstOrDefault()</c> and <c>ToArray()</c> (allocates) are there too, and LINQ works.
    /// </remarks>
    /// <typeparam name="A">A [Component] struct.</typeparam>
    /// <returns>The query; enumerate it.</returns>
    /// <example>
    /// <code>
    /// foreach (var e in World.Query&lt;Health&gt;())
    /// {
    ///     ref var h = ref World.Get&lt;Health&gt;(e);
    ///     if (h.Current &lt;= 0) World.Destroy(e);
    /// }
    /// </code>
    /// </example>
    public EntityQuery<A> Query<A>() where A : unmanaged, IComponent => new(this);

    /// <summary>All entities that have both components (see <see cref="Query{A}"/>).</summary>
    /// <typeparam name="A">A [Component] struct.</typeparam>
    /// <typeparam name="B">Another [Component] struct.</typeparam>
    /// <returns>The query; enumerate it.</returns>
    /// <example>
    /// <code>
    /// foreach (var e in World.Query&lt;Transform, Enemy&gt;())
    ///     World.Get&lt;Transform&gt;(e).Yaw += World.Get&lt;Enemy&gt;(e).TurnSpeed * dt;
    /// </code>
    /// </example>
    public EntityQuery<A, B> Query<A, B>() where A : unmanaged, IComponent where B : unmanaged, IComponent => new(this);

    /// <summary>All entities that have the three components (see <see cref="Query{A}"/>).</summary>
    /// <typeparam name="A">A [Component] struct.</typeparam>
    /// <typeparam name="B">Another [Component] struct.</typeparam>
    /// <typeparam name="C">A third [Component] struct.</typeparam>
    /// <returns>The query; enumerate it.</returns>
    public EntityQuery<A, B, C> Query<A, B, C>()
        where A : unmanaged, IComponent where B : unmanaged, IComponent where C : unmanaged, IComponent => new(this);

    /// <summary>
    /// The component of the one entity that has <typeparamref name="T"/>: state of the whole game kept in a
    /// component (systems keep no state, rule ME107), e.g. a round timer or a spawner's settings.
    /// </summary>
    /// <typeparam name="T">A [Component] struct exactly one entity has.</typeparam>
    /// <returns>A ref into the component (see <see cref="Get{T}"/> for how long it stays valid).</returns>
    /// <exception cref="InvalidOperationException">No entity has it, or several do.</exception>
    /// <example>
    /// <code>
    /// ref var round = ref World.GetSingleton&lt;RoundState&gt;();
    /// round.TimeLeft -= dt;
    /// </code>
    /// </example>
    public ref T GetSingleton<T>() where T : unmanaged, IComponent
    {
        if (!TryGetSingleton<T>(out var entity)) throw new InvalidOperationException($"no entity has {T.ComponentName}");
        return ref Get<T>(entity);
    }

    /// <summary>The one entity that has <typeparamref name="T"/>, if there is one (see <see cref="GetSingleton{T}"/>).</summary>
    /// <typeparam name="T">A [Component] struct.</typeparam>
    /// <param name="entity">The entity, or an invalid id.</param>
    /// <returns>False when no entity has it.</returns>
    /// <exception cref="InvalidOperationException">Several entities have it.</exception>
    /// <example>
    /// <code>
    /// if (!World.TryGetSingleton&lt;BoxSpawner&gt;(out var spawner)) return;
    /// ref var state = ref World.Get&lt;BoxSpawner&gt;(spawner);
    /// </code>
    /// </example>
    public bool TryGetSingleton<T>(out EntityId entity) where T : unmanaged, IComponent
    {
        int id = ComponentTypes.Id<T>(Handle);
        uint first;
        uint total = Native.Api->Query(Handle, id, &first, 1);
        if (total > 1) throw new InvalidOperationException($"{total} entities have {T.ComponentName}: it is not a singleton");
        entity = total == 1 ? new EntityId(first) : default;
        return total == 1;
    }

    // The character of a player: the entity they own with a CharacterController (package me.physics),
    // or an invalid id. ServerNet.CharacterOf and ClientNet.OwnCharacter.
    internal EntityId CharacterOf(Player owner)
    {
        if (!owner.IsValid) return default;
        int id = ComponentIdOf("MultiEngine.CharacterController");
        if (id < 0) return default;
        uint[] buffer = QueryCore.Snapshot(Handle, id, ReadOnlySpan<int>.Empty, out int count);
        EntityId found = default;
        for (int i = 0; i < count && !found.IsValid; i++)
            if (Native.Api->GetOwner(Handle, buffer[i]) == owner.Id) found = new EntityId(buffer[i]);
        QueryCore.Return(buffer);
        return found;
    }

    /// <summary>Creates an entity from a prefab asset (server: it replicates to clients like any other).</summary>
    /// <param name="prefab">The prefab, usually an <see cref="AssetRef"/> field of a component set in the editor.</param>
    /// <param name="position">Where to place it (its Transform.Position).</param>
    /// <param name="yaw">Its heading in radians.</param>
    /// <returns>The new entity.</returns>
    /// <exception cref="ArgumentException">The prefab is not set.</exception>
    public EntityId Instantiate(AssetRef prefab, WorldPosition position, float yaw = 0f) =>
        Instantiate(prefab, position, Transform.FromYawPitchRoll(yaw));

    /// <summary>Creates an entity from a prefab asset with any rotation (server: it replicates to clients like any other).</summary>
    /// <param name="prefab">The prefab, usually an <see cref="AssetRef"/> field of a component set in the editor.</param>
    /// <param name="position">Where to place it (its Transform.Position).</param>
    /// <param name="rotation">Its Transform.Rotation.</param>
    /// <returns>The new entity.</returns>
    /// <exception cref="ArgumentException">The prefab is not set.</exception>
    public EntityId Instantiate(AssetRef prefab, WorldPosition position, Quaternion rotation)
    {
        if (!prefab.IsValid) throw new ArgumentException("prefab is not set", nameof(prefab));
        float* p = (float*)&position;
        float* r = stackalloc float[4] { rotation.X, rotation.Y, rotation.Z, rotation.W };
        return new EntityId(Native.Api->Instantiate(Handle, prefab.Id, p, r));
    }

    /// <summary>
    /// Server: makes a player the owner of an entity (their character). The owner receives
    /// <see cref="SyncMode.OwnerOnly"/> fields and predicts its CharacterController; on the client,
    /// <see cref="ClientNet.IsMine"/> is true for it.
    /// </summary>
    /// <param name="entity">The entity.</param>
    /// <param name="owner">The player, or <see cref="Player.None"/> to give it back to the server.</param>
    public void SetOwner(EntityId entity, Player owner) => Native.Api->SetOwner(Handle, entity.Value, owner.Id);

    /// <summary>The owner of an entity (<see cref="Player.None"/> for server-owned ones).</summary>
    /// <param name="entity">The entity.</param>
    public Player OwnerOf(EntityId entity) => new(Native.Api->GetOwner(Handle, entity.Value));
}

/// <summary>Identifies a component type in callbacks such as <c>OnComponentChanged</c>.</summary>
public readonly unsafe struct ComponentType
{
    private readonly int _id;
    private readonly nint _world;

    internal ComponentType(int id, void* world) { _id = id; _world = (nint)world; }

    /// <summary>True if this is component <typeparamref name="T"/>.</summary>
    /// <typeparam name="T">A [Component] struct.</typeparam>
    public bool Is<T>() where T : unmanaged, IComponent => _id == ComponentTypes.Id<T>((void*)_world);
    /// <summary>"component 7" (the engine's numeric id, for logs).</summary>
    public override string ToString() => $"component {_id}";
}

/// <summary>Maps C# component types to native ids. Reset when types are re-registered or reloaded.</summary>
internal static unsafe class ComponentTypes
{
    private static readonly ConcurrentDictionary<Type, int> s_ids = new();  // (worlds tick on several threads)

    public static int Id<T>(void* world) where T : unmanaged, IComponent
    {
        if (s_ids.TryGetValue(typeof(T), out int id)) return id;
        using (var name = new Utf8String(T.ComponentName)) id = Native.Api->ComponentId(world, name.Ptr);
        if (id < 0) throw new InvalidOperationException($"component {T.ComponentName} is not registered (is the module that provides it disabled in the Package Manager, or are the scripts not built?)");
        s_ids[typeof(T)] = id;
        return id;
    }

    private static readonly ConcurrentDictionary<string, int> s_idsByName = new();

    // -1 when no such component is registered (not cached: it may come with the next build)
    public static int IdByName(void* world, string name)
    {
        if (s_idsByName.TryGetValue(name, out int cached)) return cached;
        using var n = new Utf8String(name);
        int id = Native.Api->ComponentId(world, n.Ptr);
        if (id >= 0) s_idsByName[name] = id;
        return id;
    }

    public static void Reset()
    {
        s_ids.Clear();
        s_idsByName.Clear();
    }
}
