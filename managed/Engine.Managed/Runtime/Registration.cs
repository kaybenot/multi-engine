using System.Reflection;
using System.Runtime.CompilerServices;
using System.Text;
using MultiEngine.Interop;

namespace MultiEngine.Runtime;

/// <summary>Tells the C++ engine about every [Component] and message type.</summary>
internal static unsafe class Registration
{
    public static bool RegisterAll(IReadOnlyList<Type> types, void* components, void* rpcs)
    {
        ComponentTypes.Reset();
        bool ok = true;
        foreach (var type in ComponentTypesIn(types))
            ok &= (bool)Invoke(nameof(RegisterComponent), type, (IntPtr)components);
        foreach (var type in MessageTypesIn(types))
            ok &= (bool)Invoke(nameof(RegisterMessage), type, (IntPtr)rpcs);
        return ok;
    }

    /// <summary>Text that changes whenever a component layout or a message definition changes.</summary>
    public static string Fingerprint(IReadOnlyList<Type> types)
    {
        var sb = new StringBuilder();
        foreach (var type in ComponentTypesIn(types).OrderBy(t => t.FullName, StringComparer.Ordinal))
            sb.AppendLine((string)Invoke(nameof(DescribeComponent), type, IntPtr.Zero));
        foreach (var type in MessageTypesIn(types).OrderBy(t => t.FullName, StringComparer.Ordinal))
            sb.AppendLine((string)Invoke(nameof(DescribeMessage), type, IntPtr.Zero));
        return sb.ToString();
    }

    private static IEnumerable<Type> ComponentTypesIn(IReadOnlyList<Type> types) =>
        types.Where(t => t.IsValueType && !t.IsGenericTypeDefinition && typeof(IComponent).IsAssignableFrom(t));

    private static IEnumerable<Type> MessageTypesIn(IReadOnlyList<Type> types) =>
        types.Where(t => !t.IsAbstract && !t.IsInterface && !t.IsGenericTypeDefinition && IsMessage(t));

    private static bool IsMessage(Type t)
    {
        if (!typeof(IRpcMessage).IsAssignableFrom(t)) return false;
        try { return typeof(IRpcMessage<>).MakeGenericType(t).IsAssignableFrom(t); }
        catch (ArgumentException) { return false; }  // violates the generic constraint
    }

    private static object Invoke(string method, Type type, IntPtr arg) =>
        typeof(Registration).GetMethod(method, BindingFlags.Static | BindingFlags.NonPublic)!
            .MakeGenericMethod(type)
            .Invoke(null, new object[] { arg })!;

    private static bool RegisterComponent<T>(IntPtr registry) where T : unmanaged, IComponent
    {
        // Components a package registered in C++ (Transform, Model, Collider, ...) are only checked by
        // the engine: their C# struct is a mirror of the C++ one.
        using var fields = new NativeFields(TransientFields<T>(T.GetFieldLayout()));
        using var name = new Utf8String(T.ComponentName);
        T defaults = new T();  // runs the struct's parameterless constructor, if it has one
        bool ok;
        fixed (NativeFieldDesc* p = fields.Descs)
            ok = Native.Api->RegisterComponent((void*)registry, name.Ptr, (uint)Unsafe.SizeOf<T>(), p, (uint)fields.Descs.Length, &defaults) == 1;
        // [Transient] on the struct: saved games leave the whole component out
        if (ok && typeof(T).IsDefined(typeof(TransientAttribute), false)) Native.Api->ComponentSetTransient((void*)registry, name.Ptr);
        // [Predicted]: computed by predicted game code on both sides ([PredictedStep])
        if (ok && typeof(T).IsDefined(typeof(PredictedAttribute), false)) Native.Api->ComponentSetPredicted((void*)registry, name.Ptr);
        var attribute = typeof(T).GetCustomAttribute<ComponentAttribute>(false);
        // [Component(NetPriority = 4)]: only when it says so (the mirror of a C++ component keeps that one's)
        if (ok && attribute != null && attribute.NetPriority != 1f &&
            Native.Api->ComponentSetNetPriority((void*)registry, name.Ptr, attribute.NetPriority) != 1)
            Log.Warn($"{T.ComponentName}: NetPriority must be a number above 0, not {attribute.NetPriority}; it stays 1");
        // [Component(Category = "Combat/Weapons")]: the editor's group (not part of the schema)
        if (ok && attribute?.Category is { Length: > 0 } category)
        {
            using var text = new Utf8String(category);
            Native.Api->ComponentSetCategory((void*)registry, name.Ptr, text.Ptr);
        }
        return ok;
    }

    /// <summary>Fields with [Transient] get the engine's flag (kFieldTransient): saved games skip them.</summary>
    private static FieldLayout[] TransientFields<T>(FieldLayout[] layout)
    {
        const byte Transient = 2;  // me::kFieldTransient
        for (int i = 0; i < layout.Length; i++)
        {
            var field = typeof(T).GetField(layout[i].Name, BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
            if (field != null && field.IsDefined(typeof(TransientAttribute), false))
                layout[i] = layout[i] with { Flags = (byte)(layout[i].Flags | Transient) };
        }
        return layout;
    }

    private static bool RegisterMessage<T>(IntPtr registry) where T : IRpcMessage<T>
    {
        using var name = new Utf8String(T.RpcName);
        return Native.Api->RegisterRpc((void*)registry, name.Ptr, T.RpcId, (int)T.RpcDirection) == 1;
    }

    private static string DescribeComponent<T>(IntPtr _) where T : unmanaged, IComponent =>
        $"{T.ComponentName}:{Unsafe.SizeOf<T>()}:" + string.Join(",", T.GetFieldLayout().Select(f => f.ToString()));

    private static string DescribeMessage<T>(IntPtr _) where T : IRpcMessage<T> =>
        $"{T.RpcName}:{T.RpcId}:{T.RpcDirection}:{T.RpcReliable}:" +
        string.Join(",", typeof(T).GetConstructors().SelectMany(c => c.GetParameters()).Select(p => p.ParameterType.FullName));
}

/// <summary>A field layout as native descriptions (names as temporary UTF-8 copies).</summary>
internal sealed unsafe class NativeFields : IDisposable
{
    public readonly NativeFieldDesc[] Descs;
    private readonly Utf8String[] _names;

    public NativeFields(FieldLayout[] layout)
    {
        Descs = new NativeFieldDesc[layout.Length];
        _names = new Utf8String[layout.Length];
        for (int i = 0; i < layout.Length; i++)
        {
            _names[i] = new Utf8String(layout[i].Name);
            Descs[i] = new NativeFieldDesc
            {
                Name = _names[i].Ptr,
                Offset = layout[i].Offset,
                Size = layout[i].Size,
                Kind = (byte)layout[i].Kind,
                Mode = (byte)layout[i].Mode,
                QuantBits = layout[i].QuantBits,
                QuantMin = layout[i].QuantMin,
                QuantMax = layout[i].QuantMax,
                Flags = layout[i].Flags,
            };
        }
    }

    public void Dispose()
    {
        foreach (var n in _names)
            if (n.Ptr != null) n.Dispose();
    }
}
