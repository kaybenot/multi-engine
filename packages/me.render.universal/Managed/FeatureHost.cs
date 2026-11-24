using System.Numerics;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Text.Json.Nodes;

[assembly: MultiEngine.PackageAssembly(typeof(MultiEngine.Rendering.FeatureHost))]

namespace MultiEngine.Rendering;

/// <summary>
/// Connects C# renderer features to the C++ pipeline: registers every RendererFeature class of
/// the game (and of packages) as a feature type, and creates / configures / records instances
/// when the renderer asks for them.
/// </summary>
internal sealed unsafe class FeatureHost : ManagedPackage
{
    private sealed class Instance
    {
        public required RendererFeature Feature;
        public readonly List<Material> Materials = new();
        public bool Failed;  // threw in Record: switched off until it is created again
    }

    private static readonly Dictionary<long, Instance> s_instances = new();
    private static readonly Dictionary<string, Type> s_types = new(StringComparer.Ordinal);
    private static long s_next = 1;
    private static Instance? s_creating;  // materials created during Create belong to it
    private static bool s_callbacksSet;

    public override string Id => "me.render.universal";

    public override void OnTypesLoaded(IReadOnlyList<Type> types)
    {
        try
        {
            if (!s_callbacksSet)
            {
                var callbacks = new Native.Callbacks
                {
                    Create = &Create,
                    Configure = &Configure,
                    Setup = &Setup,
                    Record = &Record,
                    Destroy = &Destroy,
                    Prewarm = &Prewarm,
                };
                Native.meRenderSetManagedCallbacks(&callbacks);
                s_callbacksSet = true;
            }
            Native.meRenderUnregisterManagedFeatures();
            s_types.Clear();
            foreach (var type in types)
            {
                if (!type.IsClass || type.IsAbstract || !type.IsSubclassOf(typeof(RendererFeature)) || type.GetConstructor(Type.EmptyTypes) is null) continue;
                Register(type);
            }
        }
        catch (DllNotFoundException)
        {
            // no renderer in this process (a dedicated server that references the assembly): nothing to do
        }
    }

    public override void OnTypesUnloading()
    {
        if (!s_callbacksSet) return;
        foreach (var instance in s_instances.Values) Release(instance);
        s_instances.Clear();
        s_types.Clear();
        Native.meRenderUnregisterManagedFeatures();
    }

    internal static void Track(Material material) => s_creating?.Materials.Add(material);

    // ---------------------------------------------------------------- types

    private static void Register(Type type)
    {
        var info = type.GetCustomAttribute<RendererFeatureAttribute>();
        string id = type.FullName ?? type.Name;
        var defaults = (RendererFeature)Activator.CreateInstance(type)!;
        var fields = new JsonArray();
        foreach (var f in SettingFields(type))
        {
            var j = new JsonObject { ["name"] = f.Name };
            var t = f.FieldType;
            object? value = f.GetValue(defaults);
            var range = f.GetCustomAttribute<RangeAttribute>();
            if (t == typeof(float) || t == typeof(double)) { j["kind"] = 0; j["default"] = Convert.ToDouble(value); }
            else if (t == typeof(int)) { j["kind"] = 1; j["default"] = (int)value!; }
            else if (t == typeof(bool)) { j["kind"] = 2; j["default"] = (bool)value!; }
            else if (t == typeof(Vector4) && f.GetCustomAttribute<ColorAttribute>() != null)
            {
                var v = (Vector4)value!;
                j["kind"] = 3;
                j["default"] = new JsonArray(v.X, v.Y, v.Z, v.W);
            }
            else if (t.IsEnum)
            {
                j["kind"] = 4;
                j["default"] = Array.IndexOf(Enum.GetValues(t), value);
                j["options"] = new JsonArray(Enum.GetNames(t).Select(n => (JsonNode)n).ToArray());
            }
            else if (t == typeof(AssetRef)) { j["kind"] = 5; j["default"] = ((AssetRef)value!).Id; }
            else if (t == typeof(uint) && f.GetCustomAttribute<LayerMaskAttribute>() != null) { j["kind"] = 6; j["default"] = (uint)value!; }
            else if (t == typeof(uint)) { j["kind"] = 1; j["default"] = (uint)value!; }
            else if (t == typeof(string)) { j["kind"] = 7; j["default"] = (string?)value ?? ""; }
            else continue;
            if (range != null)
            {
                j["min"] = range.Min;
                j["max"] = range.Max;
            }
            if (f.GetCustomAttribute<TooltipAttribute>() is { } tip) j["tooltip"] = tip.Text;
            fields.Add(j);
        }
        using var nid = new NativeText(id);
        using var name = new NativeText(info?.DisplayName ?? type.Name);
        using var description = new NativeText(info?.Description ?? "");
        using var json = new NativeText(fields.ToJsonString());
        Native.meRenderRegisterManagedFeature(nid.Ptr, name.Ptr, description.Ptr, (int)(info?.Injection ?? InjectionPoint.AfterOpaque), json.Ptr);
        s_types[id] = type;
    }

    private static IEnumerable<FieldInfo> SettingFields(Type type) =>
        type.GetFields(BindingFlags.Public | BindingFlags.Instance).Where(f => !f.IsInitOnly && !f.IsLiteral);

    private static void Apply(RendererFeature feature, string json)
    {
        JsonObject? settings;
        try { settings = JsonNode.Parse(json) as JsonObject; }
        catch (JsonException) { return; }
        if (settings is null) return;
        foreach (var f in SettingFields(feature.GetType()))
        {
            if (!settings.TryGetPropertyValue(f.Name, out var node) || node is null) continue;
            try
            {
                var t = f.FieldType;
                object? value =
                    t == typeof(float) ? node.GetValue<float>() :
                    t == typeof(double) ? node.GetValue<double>() :
                    t == typeof(int) ? node.GetValue<int>() :
                    t == typeof(uint) ? node.GetValue<uint>() :
                    t == typeof(bool) ? node.GetValue<bool>() :
                    t == typeof(string) ? node.GetValue<string>() :
                    t == typeof(AssetRef) ? new AssetRef(node.GetValue<ulong>()) :
                    t == typeof(Vector4) && node is JsonArray a && a.Count == 4 ? new Vector4(a[0]!.GetValue<float>(), a[1]!.GetValue<float>(), a[2]!.GetValue<float>(), a[3]!.GetValue<float>()) :
                    t.IsEnum ? Enum.GetValues(t).GetValue(Math.Clamp(node.GetValue<int>(), 0, Enum.GetValues(t).Length - 1)) :
                    null;
                if (value != null) f.SetValue(feature, value);
            }
            catch (Exception) { /* a value of the wrong type keeps the field as it is */ }
        }
    }

    // ---------------------------------------------------------------- callbacks (main thread, from the renderer)

    [UnmanagedCallersOnly]
    private static long Create(byte* typeName)
    {
        try
        {
            var name = Marshal.PtrToStringUTF8((IntPtr)typeName) ?? "";
            if (!s_types.TryGetValue(name, out var type)) return 0;
            var feature = (RendererFeature)Activator.CreateInstance(type)!;
            long handle = s_next++;
            s_instances[handle] = new Instance { Feature = feature };
            return handle;
        }
        catch (Exception ex)
        {
            Log.Error($"renderer feature: cannot create {Marshal.PtrToStringUTF8((IntPtr)typeName)}: {ex.InnerException?.Message ?? ex.Message}");
            return 0;
        }
    }

    [UnmanagedCallersOnly]
    private static void Configure(long handle, byte* json)
    {
        if (!s_instances.TryGetValue(handle, out var instance)) return;
        try
        {
            Apply(instance.Feature, Marshal.PtrToStringUTF8((IntPtr)json) ?? "{}");
            instance.Feature.OnSettingsChanged();
        }
        catch (Exception ex) { Log.Error($"renderer feature {instance.Feature.GetType().Name}: {ex}"); }
    }

    [UnmanagedCallersOnly]
    private static void Setup(long handle, void* renderer)
    {
        if (!s_instances.TryGetValue(handle, out var instance)) return;
        s_creating = instance;
        try { instance.Feature.Create(new Renderer((nint)renderer)); }
        catch (Exception ex) { Log.Error($"renderer feature {instance.Feature.GetType().Name}.Create: {ex}"); }
        finally { s_creating = null; }
    }

    [UnmanagedCallersOnly]
    private static void Record(long handle, void* context)
    {
        if (!s_instances.TryGetValue(handle, out var instance) || instance.Failed) return;
        s_creating = instance;  // materials made while recording belong to the instance too
        try { instance.Feature.Record(new RenderContext(context)); }
        catch (Exception ex)
        {
            instance.Failed = true;
            Log.Error($"renderer feature {instance.Feature.GetType().Name}.Record failed and is switched off until it is recreated: {ex}");
        }
        finally { s_creating = null; }
    }

    [UnmanagedCallersOnly]
    private static void Prewarm(long handle, void* warm)
    {
        if (!s_instances.TryGetValue(handle, out var instance) || instance.Failed) return;
        s_creating = instance;  // materials made while warming up belong to the instance too
        try { instance.Feature.Prewarm(new PrewarmContext(warm)); }
        catch (Exception ex) { Log.Error($"renderer feature {instance.Feature.GetType().Name}.Prewarm: {ex}"); }
        finally { s_creating = null; }
    }

    [UnmanagedCallersOnly]
    private static void Destroy(long handle)
    {
        if (!s_instances.Remove(handle, out var instance)) return;
        Release(instance);
    }

    private static void Release(Instance instance)
    {
        try { instance.Feature.Destroy(); }
        catch (Exception ex) { Log.Error($"renderer feature {instance.Feature.GetType().Name}.Destroy: {ex.Message}"); }
        foreach (var m in instance.Materials) m.Release();
        instance.Materials.Clear();
    }
}
