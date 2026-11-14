using System.Buffers;
using System.Collections;
using MultiEngine.Interop;

namespace MultiEngine;

// The entities with a set of components, without allocating: World.Query<A>(), Query<A, B>(), Query<A, B, C>().
// Enumerating copies the matching ids into a pooled buffer first (a snapshot), so the loop may create,
// destroy, add and remove freely: entities that lost a component (or were destroyed) before their turn
// are skipped, entities created during the loop are not visited.

internal static unsafe class QueryCore
{
    // Every entity with component `first` that also has `others` (ids < 0 are ignored), into a rented buffer.
    public static uint[] Snapshot(void* world, int first, ReadOnlySpan<int> others, out int count)
    {
        uint total = Native.Api->Query(world, first, null, 0);
        if (total == 0)
        {
            count = 0;
            return Array.Empty<uint>();
        }
        uint[] buffer = ArrayPool<uint>.Shared.Rent((int)total);
        fixed (uint* p = buffer) total = Math.Min(total, Native.Api->Query(world, first, p, total));
        count = 0;
        for (int i = 0; i < (int)total; i++)
            if (HasAll(world, buffer[i], others)) buffer[count++] = buffer[i];
        return buffer;
    }

    public static bool HasAll(void* world, uint entity, ReadOnlySpan<int> components)
    {
        foreach (int c in components)
            if (c >= 0 && Native.Api->GetComponent(world, entity, c) == null) return false;
        return true;
    }

    public static bool Has(void* world, uint entity, int component) => component < 0 || Native.Api->GetComponent(world, entity, component) != null;

    public static int Count(void* world, int first, ReadOnlySpan<int> others)
    {
        if (others.IsEmpty) return (int)Native.Api->Query(world, first, null, 0);
        uint[] buffer = Snapshot(world, first, others, out int count);
        Return(buffer);
        return count;
    }

    public static EntityId First(void* world, int first, ReadOnlySpan<int> others)
    {
        uint[] buffer = Snapshot(world, first, others, out int count);
        var result = count > 0 ? new EntityId(buffer[0]) : default;
        Return(buffer);
        return result;
    }

    public static EntityId[] ToArray(void* world, int first, ReadOnlySpan<int> others)
    {
        uint[] buffer = Snapshot(world, first, others, out int count);
        var result = new EntityId[count];
        for (int i = 0; i < count; i++) result[i] = new EntityId(buffer[i]);
        Return(buffer);
        return result;
    }

    public static void Return(uint[] buffer)
    {
        if (buffer.Length > 0) ArrayPool<uint>.Shared.Return(buffer);
    }
}

/// <summary>Walks a query's snapshot (see <see cref="EntityQuery{A}"/>).</summary>
public unsafe struct EntityQueryEnumerator : IEnumerator<EntityId>
{
    private readonly void* _world;
    private readonly int _c0, _c1, _c2;
    private uint[]? _buffer;
    private readonly int _count;
    private int _index;

    internal EntityQueryEnumerator(void* world, int c0, int c1, int c2)
    {
        _world = world;
        _c0 = c0;
        _c1 = c1;
        _c2 = c2;
        _buffer = QueryCore.Snapshot(world, c0, stackalloc[] { c1, c2 }, out _count);
        _index = -1;
        Current = default;
    }

    /// <summary>The current entity.</summary>
    public EntityId Current { get; private set; }

    readonly object IEnumerator.Current => Current;

    /// <summary>The next entity that still has the query's components.</summary>
    /// <returns>False at the end.</returns>
    public bool MoveNext()
    {
        if (_buffer == null) return false;
        while (++_index < _count)
        {
            uint e = _buffer[_index];
            if (!QueryCore.Has(_world, e, _c0) || !QueryCore.Has(_world, e, _c1) || !QueryCore.Has(_world, e, _c2)) continue;  // changed during the loop
            Current = new EntityId(e);
            return true;
        }
        return false;
    }

    /// <summary>Not supported (enumerate the query again).</summary>
    public void Reset() => throw new NotSupportedException();

    /// <summary>Gives the snapshot's buffer back to the pool.</summary>
    public void Dispose()
    {
        if (_buffer != null) QueryCore.Return(_buffer);
        _buffer = null;
    }
}

/// <summary>
/// The entities with component <typeparamref name="A"/>: <c>foreach</c> over it allocates nothing, and
/// the loop may change the world (see <see cref="World.Query{A}"/>).
/// </summary>
/// <typeparam name="A">A [Component] struct.</typeparam>
public readonly unsafe struct EntityQuery<A> : IEnumerable<EntityId> where A : unmanaged, IComponent
{
    private readonly void* _world;
    internal EntityQuery(World world) { _world = world.Handle; }
    private int C0 => ComponentTypes.Id<A>(_world);

    /// <summary>Snapshot enumerator (no allocation).</summary>
    /// <returns>The enumerator; <c>foreach</c> disposes it.</returns>
    public EntityQueryEnumerator GetEnumerator() => new(_world, C0, -1, -1);
    IEnumerator<EntityId> IEnumerable<EntityId>.GetEnumerator() => GetEnumerator();
    IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();

    /// <summary>How many entities match now.</summary>
    public int Length => QueryCore.Count(_world, C0, ReadOnlySpan<int>.Empty);
    /// <summary>True when no entity matches.</summary>
    public bool IsEmpty => Length == 0;
    /// <summary>The first matching entity, or an invalid id when there is none (no LINQ, no allocation).</summary>
    /// <returns>An entity, or <c>default</c>.</returns>
    public EntityId FirstOrDefault() => QueryCore.First(_world, C0, ReadOnlySpan<int>.Empty);
    /// <summary>The matching entities in a new array (allocates: for keeping them or indexing).</summary>
    /// <returns>The entities.</returns>
    public EntityId[] ToArray() => QueryCore.ToArray(_world, C0, ReadOnlySpan<int>.Empty);
}

/// <summary>The entities with components <typeparamref name="A"/> and <typeparamref name="B"/> (see <see cref="EntityQuery{A}"/>).</summary>
/// <typeparam name="A">A [Component] struct.</typeparam>
/// <typeparam name="B">Another [Component] struct.</typeparam>
public readonly unsafe struct EntityQuery<A, B> : IEnumerable<EntityId>
    where A : unmanaged, IComponent where B : unmanaged, IComponent
{
    private readonly void* _world;
    internal EntityQuery(World world) { _world = world.Handle; }
    private int C0 => ComponentTypes.Id<A>(_world);
    private int C1 => ComponentTypes.Id<B>(_world);

    /// <summary>Snapshot enumerator (no allocation).</summary>
    /// <returns>The enumerator; <c>foreach</c> disposes it.</returns>
    public EntityQueryEnumerator GetEnumerator() => new(_world, C0, C1, -1);
    IEnumerator<EntityId> IEnumerable<EntityId>.GetEnumerator() => GetEnumerator();
    IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();

    /// <summary>How many entities match now.</summary>
    public int Length => QueryCore.Count(_world, C0, stackalloc[] { C1 });
    /// <summary>True when no entity matches.</summary>
    public bool IsEmpty => Length == 0;
    /// <summary>The first matching entity, or an invalid id when there is none.</summary>
    /// <returns>An entity, or <c>default</c>.</returns>
    public EntityId FirstOrDefault() => QueryCore.First(_world, C0, stackalloc[] { C1 });
    /// <summary>The matching entities in a new array (allocates).</summary>
    /// <returns>The entities.</returns>
    public EntityId[] ToArray() => QueryCore.ToArray(_world, C0, stackalloc[] { C1 });
}

/// <summary>The entities with components <typeparamref name="A"/>, <typeparamref name="B"/> and <typeparamref name="C"/> (see <see cref="EntityQuery{A}"/>).</summary>
/// <typeparam name="A">A [Component] struct.</typeparam>
/// <typeparam name="B">Another [Component] struct.</typeparam>
/// <typeparam name="C">A third [Component] struct.</typeparam>
public readonly unsafe struct EntityQuery<A, B, C> : IEnumerable<EntityId>
    where A : unmanaged, IComponent where B : unmanaged, IComponent where C : unmanaged, IComponent
{
    private readonly void* _world;
    internal EntityQuery(World world) { _world = world.Handle; }
    private int C0 => ComponentTypes.Id<A>(_world);
    private int C1 => ComponentTypes.Id<B>(_world);
    private int C2 => ComponentTypes.Id<C>(_world);

    /// <summary>Snapshot enumerator (no allocation).</summary>
    /// <returns>The enumerator; <c>foreach</c> disposes it.</returns>
    public EntityQueryEnumerator GetEnumerator() => new(_world, C0, C1, C2);
    IEnumerator<EntityId> IEnumerable<EntityId>.GetEnumerator() => GetEnumerator();
    IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();

    /// <summary>How many entities match now.</summary>
    public int Length => QueryCore.Count(_world, C0, stackalloc[] { C1, C2 });
    /// <summary>True when no entity matches.</summary>
    public bool IsEmpty => Length == 0;
    /// <summary>The first matching entity, or an invalid id when there is none.</summary>
    /// <returns>An entity, or <c>default</c>.</returns>
    public EntityId FirstOrDefault() => QueryCore.First(_world, C0, stackalloc[] { C1, C2 });
    /// <summary>The matching entities in a new array (allocates).</summary>
    /// <returns>The entities.</returns>
    public EntityId[] ToArray() => QueryCore.ToArray(_world, C0, stackalloc[] { C1, C2 });
}
