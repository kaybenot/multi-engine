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

    public EntityId Create() => new(Native.Api->CreateEntity(Handle));
    public void Destroy(EntityId entity) => Native.Api->DestroyEntity(Handle, entity.Value);
    public bool IsAlive(EntityId entity) => entity.IsValid && Native.Api->IsAlive(Handle, entity.Value) != 0;

    public bool Has<T>(EntityId entity) where T : unmanaged, IComponent =>
        Native.Api->GetComponent(Handle, entity.Value, ComponentTypes.Id<T>(Handle)) != null;

    /// <summary>Reference to the component. Throws if the entity doesn't have it.</summary>
    public ref T Get<T>(EntityId entity) where T : unmanaged, IComponent
    {
        void* p = Native.Api->GetComponent(Handle, entity.Value, ComponentTypes.Id<T>(Handle));
        if (p == null) throw new InvalidOperationException($"{entity} has no {T.ComponentName}");
        return ref Unsafe.AsRef<T>(p);
    }

    /// <summary>Reference to the component, or a null ref (check with <c>Unsafe.IsNullRef</c>) — no exception.</summary>
    public ref T TryGetRef<T>(EntityId entity) where T : unmanaged, IComponent
    {
        void* p = Native.Api->GetComponent(Handle, entity.Value, ComponentTypes.Id<T>(Handle));
        if (p == null) return ref Unsafe.NullRef<T>();
        return ref Unsafe.AsRef<T>(p);
    }

    public bool TryGet<T>(EntityId entity, out T value) where T : unmanaged, IComponent
    {
        void* p = Native.Api->GetComponent(Handle, entity.Value, ComponentTypes.Id<T>(Handle));
        value = p == null ? default : Unsafe.AsRef<T>(p);
        return p != null;
    }

    /// <summary>Adds a zero-initialized component (or returns the existing one).</summary>
    public ref T Add<T>(EntityId entity) where T : unmanaged, IComponent
    {
        void* p = Native.Api->AddComponent(Handle, entity.Value, ComponentTypes.Id<T>(Handle));
        if (p == null) throw new InvalidOperationException($"cannot add {T.ComponentName} to {entity} (dead entity or unregistered component)");
        return ref Unsafe.AsRef<T>(p);
    }

    public ref T Add<T>(EntityId entity, in T value) where T : unmanaged, IComponent
    {
        ref T component = ref Add<T>(entity);
        component = value;
        return ref component;
    }

    public void Remove<T>(EntityId entity) where T : unmanaged, IComponent =>
        Native.Api->RemoveComponent(Handle, entity.Value, ComponentTypes.Id<T>(Handle));

    /// <summary>All entities that have component T (a copy, safe to modify the world while iterating).</summary>
    public EntityId[] Query<T>() where T : unmanaged, IComponent
    {
        int id = ComponentTypes.Id<T>(Handle);
        uint total = Native.Api->Query(Handle, id, null, 0);
        if (total == 0) return Array.Empty<EntityId>();
        var result = new EntityId[total];
        fixed (EntityId* p = result)
        {
            uint written = Native.Api->Query(Handle, id, (uint*)p, total);
            if (written < total) Array.Resize(ref result, (int)written);
        }
        return result;
    }

    /// <summary>Creates an entity from a prefab asset (server: it replicates to clients like any other).</summary>
    public EntityId Instantiate(AssetRef prefab, Vector3 position, float yaw = 0f)
    {
        if (!prefab.IsValid) throw new ArgumentException("prefab is not set", nameof(prefab));
        float* p = stackalloc float[3] { position.X, position.Y, position.Z };
        return new EntityId(Native.Api->Instantiate(Handle, prefab.Id, p, yaw));
    }

    public void SetOwner(EntityId entity, Player owner) => Native.Api->SetOwner(Handle, entity.Value, owner.Id);
    public Player OwnerOf(EntityId entity) => new(Native.Api->GetOwner(Handle, entity.Value));
}

/// <summary>Identifies a component type in callbacks such as <c>OnComponentChanged</c>.</summary>
public readonly unsafe struct ComponentType
{
    private readonly int _id;
    private readonly nint _world;

    internal ComponentType(int id, void* world) { _id = id; _world = (nint)world; }

    public bool Is<T>() where T : unmanaged, IComponent => _id == ComponentTypes.Id<T>((void*)_world);
    public override string ToString() => $"component {_id}";
}

/// <summary>Maps C# component types to native ids. Reset when types are re-registered or reloaded.</summary>
internal static unsafe class ComponentTypes
{
    private static readonly Dictionary<Type, int> s_ids = new();

    public static int Id<T>(void* world) where T : unmanaged, IComponent
    {
        if (s_ids.TryGetValue(typeof(T), out int id)) return id;
        using (var name = new Utf8String(T.ComponentName)) id = Native.Api->ComponentId(world, name.Ptr);
        if (id < 0) throw new InvalidOperationException($"component {T.ComponentName} is not registered (is the module that provides it disabled in the Package Manager, or are the scripts not built?)");
        s_ids[typeof(T)] = id;
        return id;
    }

    public static void Reset() => s_ids.Clear();
}
