using System.Numerics;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using MultiEngine;
using MultiEngine.Interop;

namespace MultiEngine.Tests;

/// <summary>Registered by the C++ test managed_components_tests, which checks that the priority reached the engine.</summary>
[Component("Test.Priority", NetPriority = 4f)]
public partial struct PriorityProbe : IComponent
{
    [Sync] public int Value;
}

// World queries and singletons without the C++ engine: a tiny fake world behind the native API
// (component sets by id, owners), enough for Query, Get, Destroy and the like.
internal static unsafe partial class Program
{
#pragma warning disable CS0649  // the test components only need a size, nothing reads or writes the field
    private struct QA : IComponent
    {
        public int Value;
        public static string ComponentName => "Test.QA";
        public static FieldLayout[] GetFieldLayout() => Array.Empty<FieldLayout>();
    }

    private struct QB : IComponent
    {
        public int Value;
        public static string ComponentName => "Test.QB";
        public static FieldLayout[] GetFieldLayout() => Array.Empty<FieldLayout>();
    }
#pragma warning restore CS0649

    private struct QSingle : IComponent
    {
        public int Value;
        public static string ComponentName => "Test.QSingle";
        public static FieldLayout[] GetFieldLayout() => Array.Empty<FieldLayout>();
    }

    private static class FakeWorld
    {
        public static readonly List<string> Names = new() { "Test.QA", "Test.QB", "Test.QSingle", "MultiEngine.CharacterController" };
        public static readonly Dictionary<int, SortedDictionary<uint, IntPtr>> Components = new();
        public static readonly Dictionary<int, List<uint>> Ids = new();  // the same, as a list: Query walks it without allocating
        public static readonly Dictionary<uint, uint> Owners = new();

        public static void Clear()
        {
            foreach (var set in Components.Values)
                foreach (var p in set.Values) NativeMemory.Free((void*)p);
            Components.Clear();
            Ids.Clear();
            Owners.Clear();
        }

        public static void Add(uint e, int component)
        {
            if (!Components.TryGetValue(component, out var set)) Components[component] = set = new();
            if (!set.ContainsKey(e)) set[e] = (IntPtr)NativeMemory.AllocZeroed(16);
            Ids[component] = set.Keys.ToList();
        }

        public static void Remove(uint e, int component)
        {
            if (Components.TryGetValue(component, out var set) && set.Remove(e, out var p))
            {
                NativeMemory.Free((void*)p);
                Ids[component] = set.Keys.ToList();
            }
        }

        [UnmanagedCallersOnly]
        public static int ComponentId(void* world, byte* name) => Names.IndexOf(Marshal.PtrToStringUTF8((IntPtr)name) ?? "");

        [UnmanagedCallersOnly]
        public static void* GetComponent(void* world, uint e, int c) =>
            Components.TryGetValue(c, out var set) && set.TryGetValue(e, out var p) ? (void*)p : null;

        [UnmanagedCallersOnly]
        public static uint Query(void* world, int c, uint* output, uint capacity)
        {
            if (!Ids.TryGetValue(c, out var ids)) return 0;
            for (int i = 0; i < ids.Count && output != null && i < capacity; i++) output[i] = ids[i];
            return (uint)ids.Count;
        }

        [UnmanagedCallersOnly]
        public static void Destroy(void* world, uint e)
        {
            foreach (int c in Components.Keys.ToList()) Remove(e, c);
        }

        // Adding one component moves every other of its kind, as a full pool in the engine does.
        [UnmanagedCallersOnly]
        public static void* AddComponent(void* world, uint e, int c)
        {
            Add(e, c);
            var set = Components[c];
            foreach (uint id in set.Keys.ToList())
            {
                var moved = NativeMemory.AllocZeroed(16);
                Buffer.MemoryCopy((void*)set[id], moved, 16, 16);
                new Span<byte>((void*)set[id], 16).Fill(0xEE);
                NativeMemory.Free((void*)set[id]);
                set[id] = (IntPtr)moved;
            }
            return (void*)set[e];
        }

        [UnmanagedCallersOnly]
        public static uint GetOwner(void* world, uint e) => Owners.TryGetValue(e, out var o) ? o : 0;

        [UnmanagedCallersOnly]
        public static void Log(int level, byte* text) { }
    }

    private static World MakeFakeWorld()
    {
        var api = (NativeApi*)NativeMemory.AllocZeroed((nuint)sizeof(NativeApi));
        api->Log = &FakeWorld.Log;
        api->ComponentId = &FakeWorld.ComponentId;
        api->GetComponent = &FakeWorld.GetComponent;
        api->AddComponent = &FakeWorld.AddComponent;
        api->Query = &FakeWorld.Query;
        api->DestroyEntity = &FakeWorld.Destroy;
        api->GetOwner = &FakeWorld.GetOwner;
        Native.Api = api;
        ComponentTypes.Reset();
        FakeWorld.Clear();
        return new World((void*)1);
    }

    private static void AddACopyOfAnotherComponent()
    {
        var saved = Native.Api;
        try
        {
            var world = MakeFakeWorld();
            FakeWorld.Add(1, 2);
            world.Get<QSingle>(new EntityId(1)).Value = 42;
            world.Add(new EntityId(2), in world.Get<QSingle>(new EntityId(1)));  // a reference into the memory that Add moves
            Check(world.Get<QSingle>(new EntityId(2)).Value == 42 && world.Get<QSingle>(new EntityId(1)).Value == 42, "the copy has the value, not freed memory");
        }
        finally
        {
            FakeWorld.Clear();
            Native.Api = saved;
            ComponentTypes.Reset();
        }
    }

    private static void QueryWithoutAllocations()
    {
        var saved = Native.Api;
        try
        {
            var world = MakeFakeWorld();
            for (uint e = 1; e <= 10; e++) FakeWorld.Add(e, 0);              // QA: 1..10
            for (uint e = 2; e <= 10; e += 2) FakeWorld.Add(e, 1);           // QB: even
            FakeWorld.Add(7, 1);

            int count = 0;
            foreach (var e in world.Query<QA>()) count++;
            Check(count == 10 && world.Query<QA>().Length == 10, "Query<A>: every entity with A");
            Check(world.Query<QA, QB>().ToArray().Select(e => e.Value).SequenceEqual(new uint[] { 2, 4, 6, 7, 8, 10 }), "Query<A, B>: both components");
            Check(world.Query<QA, QB, QSingle>().IsEmpty, "Query<A, B, C>: none has all three");
            Check(world.Query<QB>().FirstOrDefault().Value == 2, "FirstOrDefault without LINQ");
            Check(world.Query<QA>().Count() == 10, "LINQ still works");

            // changing the world in the loop: the next entities are destroyed / lose B, new ones are not visited
            var seen = new List<uint>();
            foreach (var e in world.Query<QA, QB>())
            {
                seen.Add(e.Value);
                if (e.Value == 2) world.Destroy(new EntityId(4));
                if (e.Value == 6) FakeWorld.Remove(7, 1);
                if (e.Value == 8) FakeWorld.Add(11, 0);
            }
            Check(seen.SequenceEqual(new uint[] { 2, 6, 8, 10 }), "the loop may change the world (snapshot, re-checked)");

            // no allocations once warm (the snapshot buffer comes from a pool)
            long total = 0;
            for (int warm = 0; warm < 3; warm++) foreach (var e in world.Query<QA, QB>()) total += e.Value;
            long before = GC.GetAllocatedBytesForCurrentThread();
            for (int i = 0; i < 100; i++)
                foreach (var e in world.Query<QA, QB>()) total += e.Value;
            long allocated = GC.GetAllocatedBytesForCurrentThread() - before;
            Check(allocated == 0 && total > 0, $"foreach over a query allocates nothing (allocated {allocated} bytes)");

            // singletons
            Check(!world.TryGetSingleton<QSingle>(out _), "TryGetSingleton: none");
            bool threw = false;
            try { world.GetSingleton<QSingle>(); } catch (InvalidOperationException) { threw = true; }
            Check(threw, "GetSingleton: none throws");
            FakeWorld.Add(5, 2);
            Check(world.TryGetSingleton<QSingle>(out var single) && single.Value == 5, "TryGetSingleton: the one entity");
            world.GetSingleton<QSingle>().Value = 42;
            Check(world.Get<QSingle>(new EntityId(5)).Value == 42, "GetSingleton: a ref into the component");
            FakeWorld.Add(6, 2);
            threw = false;
            try { world.TryGetSingleton<QSingle>(out _); } catch (InvalidOperationException) { threw = true; }
            Check(threw, "several: not a singleton");

            // a player's character: owned, with a CharacterController
            FakeWorld.Add(3, 3);
            FakeWorld.Add(9, 3);
            FakeWorld.Owners[9] = 2;
            Check(world.CharacterOf(new Player(2)).Value == 9 && !world.CharacterOf(new Player(3)).IsValid, "CharacterOf: the owned character");
        }
        finally
        {
            FakeWorld.Clear();
            ComponentTypes.Reset();
            Native.Api = saved;
        }
    }

    private static void ColorValues()
    {
        Color32 c = new(255, 128, 0);
        Check(c.Packed == 0xFF0080FF && (uint)c == 0xFF0080FF, "packed as 0xAABBGGRR");
        Color32 fromUint = 0x80402010u;
        Check(fromUint.R == 0x10 && fromUint.G == 0x20 && fromUint.B == 0x40 && fromUint.A == 0x80, "from a packed uint");
        Check(Color32.FromHex("#4080FF") == new Color32(0x40, 0x80, 0xFF) && Color32.FromHex("10203040").A == 0x40, "hex");
        Check(Color32.Lerp(Color32.Black, Color32.White, 0.5f) == new Color32(128, 128, 128), "lerp");
        Check(Unsafe.SizeOf<Color32>() == 4, "4 bytes, like the C++ uint");
    }
}
