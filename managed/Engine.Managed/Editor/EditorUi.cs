using System.Reflection;
using System.Text.Json;
using System.Text.Json.Nodes;
using MultiEngine.Interop;

namespace MultiEngine.Editor;

/// <summary>
/// Makes an <see cref="EditorWindow"/> openable from the editor's menu bar.
/// </summary>
/// <remarks>
/// The path's first part is the menu: File, Edit, Assets, Entity, Component, Window, Tools, Help,
/// or a new name (a menu of its own, after Tools). Further parts are submenus:
/// <c>"Tools/Level/Wave Designer"</c>.
/// </remarks>
[AttributeUsage(AttributeTargets.Class, Inherited = false)]
public sealed class EditorWindowAttribute : Attribute
{
    /// <summary>Declares the menu item that opens the window.</summary>
    public EditorWindowAttribute(string menuPath) => MenuPath = menuPath;
    /// <summary>Where it is in the menu bar.</summary>
    public string MenuPath { get; }
    /// <summary>The window's title (default: the last part of the path).</summary>
    public string? Title { get; set; }
    /// <summary>Size the first time it opens (pixels; 0 = automatic).</summary>
    public float Width { get; set; }
    /// <summary>Size the first time it opens (pixels; 0 = automatic).</summary>
    public float Height { get; set; }
}

/// <summary>
/// Makes a public static method without parameters a menu item of the editor (see
/// <see cref="EditorWindowAttribute"/> for paths). Under <c>"Entity/..."</c> the item also appears in
/// the Hierarchy's create menus: create entities there (<see cref="EditorScene.CreateEntity"/>).
/// </summary>
/// <example><code>
/// [MenuItem("Entity/Enemies/Goblin Camp")]
/// public static void GoblinCamp()
/// {
///     var e = EditorScene.CreateEntity("Goblin camp");
///     EditorScene.World!.Add&lt;Spawner&gt;(e);
///     EditorScene.MarkChanged();
/// }
/// </code></example>
[AttributeUsage(AttributeTargets.Method)]
public sealed class MenuItemAttribute : Attribute
{
    /// <summary>Declares the menu item.</summary>
    public MenuItemAttribute(string path) => Path = path;
    /// <summary>Where it is in the menu bar.</summary>
    public string Path { get; }
    /// <summary>Items are sorted by this, then by name.</summary>
    public int Order { get; set; }
    /// <summary>Only in edit mode (greyed out while play mode runs).</summary>
    public bool EditModeOnly { get; set; }
}

/// <summary>
/// A public static method without parameters that draws items (with <see cref="Gui"/>) into a
/// toolbar of the editor every frame: "Scene", "Game", "Hierarchy" or "Project".
/// </summary>
/// <example><code>
/// [ToolbarItem("Scene")]
/// public static void Grid()
/// {
///     if (Gui.IconButton("grid", Icon.Grid, "Snap selection to the 1 m grid")) SnapSelection();
/// }
/// </code></example>
[AttributeUsage(AttributeTargets.Method)]
public sealed class ToolbarItemAttribute : Attribute
{
    /// <summary>Declares the toolbar item.</summary>
    public ToolbarItemAttribute(string toolbar) => Toolbar = toolbar;
    /// <summary>The toolbar: "Scene", "Game", "Hierarchy" or "Project".</summary>
    public string Toolbar { get; }
    /// <summary>Items are drawn in this order.</summary>
    public int Order { get; set; }
}

/// <summary>
/// A window of the editor written in C# (in Scripts/Editor or a package's Scripts/Editor): it docks,
/// tabs and themes like the editor's own windows. Open it from the menu (<see cref="EditorWindowAttribute"/>)
/// or from code (<see cref="Open{T}"/>). It stays open across script builds and editor restarts.
/// </summary>
/// <remarks>
/// Fields of the window are its state; they are lost when the scripts are rebuilt (the window is
/// created again). Keep what must last in the scene, in assets or in <see cref="Prefs"/>.
/// </remarks>
public abstract class EditorWindow
{
    /// <summary>The window's title (can change while it is open).</summary>
    public string Title { get; set; } = "";

    /// <summary>True while the window is open.</summary>
    public bool IsOpen { get; internal set; }

    /// <summary>Draws the window's content with <see cref="Gui"/>, every frame while it is visible.</summary>
    protected internal abstract void OnGui();
    /// <summary>After the window opened (also after a script build re-created it).</summary>
    protected internal virtual void OnOpen() { }
    /// <summary>The window was closed.</summary>
    protected internal virtual void OnClose() { }

    /// <summary>
    /// How Ctrl+Z / Ctrl+Y (Edit > Undo) follow this window. The default, <see cref="WindowUndo.Auto"/>, is the window's
    /// own state when it overrides <see cref="CaptureUndoState"/>; otherwise nothing is said, and Debug builds of the
    /// editor warn when a field of the window changes a value. A window that changes the scene returns
    /// <see cref="WindowUndo.Scene"/> (and calls <see cref="EditorScene.MarkChanged"/>); one whose fields change nothing
    /// that should be undone (searches, view options, buttons that run actions) returns <see cref="WindowUndo.None"/>.
    /// </summary>
    protected internal virtual WindowUndo UndoMode => WindowUndo.Auto;

    /// <summary>
    /// The window's data as text (JSON, for example), for undo: the editor keeps it after every finished edit of a
    /// field (a slider released, a text confirmed) and hands it back to <see cref="RestoreUndoState"/> on Ctrl+Z / Ctrl+Y.
    /// Return what makes up the data the window edits, not its view (scroll, foldouts, selection). Null: the window has
    /// no own undo.
    /// </summary>
    /// <example><code>
    /// protected override string? CaptureUndoState() => JsonSerializer.Serialize(_waves);
    /// protected override void RestoreUndoState(string state)
    /// {
    ///     _waves = JsonSerializer.Deserialize&lt;List&lt;Wave&gt;&gt;(state)!;
    ///     Save();
    /// }
    /// </code></example>
    protected internal virtual string? CaptureUndoState() => null;

    /// <summary>Makes the window's data the <paramref name="state"/> returned by <see cref="CaptureUndoState"/> again (undo / redo), and saves or applies it the way an edit would.</summary>
    protected internal virtual void RestoreUndoState(string state) { }

    /// <summary>Closes the window.</summary>
    public void Close() => EditorUi.CloseWindow(this);

    /// <summary>Opens the window of type <typeparamref name="T"/> (or brings it to front) and returns it.</summary>
    public static T Open<T>() where T : EditorWindow => (T)EditorUi.OpenWindow(typeof(T));
}

/// <summary>Base of <see cref="ComponentInspector{T}"/>: how the Inspector shows a component.</summary>
public abstract class ComponentInspector
{
    /// <summary>The world of the entity (the edited scene, a prefab, or a play world).</summary>
    public World World { get; internal set; } = null!;
    /// <summary>The entity shown.</summary>
    public EntityId Entity { get; internal set; }
    /// <summary>True: only <see cref="OnGui"/> is drawn; false (default): it is drawn above the component's usual fields.</summary>
    public virtual bool ReplaceDefaultFields => false;
    /// <summary>Draws with <see cref="Gui"/>. Changes to the component are noticed by the editor (undo, save).</summary>
    public abstract void OnGui();
    internal abstract string ComponentName { get; }
}

/// <summary>
/// A custom Inspector for component <typeparamref name="T"/>: subclass it (in Scripts/Editor) and the
/// Inspector calls <see cref="ComponentInspector.OnGui"/> for every entity with that component.
/// </summary>
/// <example><code>
/// public sealed class HealthInspector : ComponentInspector&lt;Health&gt;
/// {
///     public override void OnGui()
///     {
///         ref var h = ref Component;
///         Gui.ProgressBar(h.Current / (float)h.Max, $"{h.Current} / {h.Max}");
///         if (Gui.Button("Heal")) h.Current = h.Max;
///     }
/// }
/// </code></example>
public abstract class ComponentInspector<T> : ComponentInspector where T : unmanaged, IComponent
{
    /// <summary>The component's data (write to it to change it).</summary>
    public ref T Component => ref World.Get<T>(Entity);
    internal override string ComponentName => T.ComponentName;
}

/// <summary>The C# editor extensions of the game and the packages, for the editor (package request "me.editor.ui" + EditorCall).</summary>
internal static unsafe class EditorUi
{
    public const string RequestId = "me.editor.ui";

    private sealed record MenuItem(string Path, int Order, MethodInfo? Method, Type? Window, bool EditModeOnly);
    private sealed record ToolbarItem(string Toolbar, int Order, MethodInfo Method);

    private static List<MenuItem> s_menus = new();
    private static List<ToolbarItem> s_toolbars = new();
    private static Dictionary<string, Type> s_inspectorTypes = new(StringComparer.Ordinal);
    private static readonly Dictionary<string, ComponentInspector> s_inspectors = new(StringComparer.Ordinal);
    private static Dictionary<string, Type> s_windowTypes = new(StringComparer.Ordinal);
    private static JsonObject s_fieldHints = new();
    // open windows by type name; kept across script builds (re-created from the new types)
    private static readonly Dictionary<string, EditorWindow> s_open = new(StringComparer.Ordinal);
    private static readonly List<string> s_reopen = new();
    private static readonly HashSet<string> s_failed = new(StringComparer.Ordinal);  // reported once

    public static void TypesLoaded(IReadOnlyList<Type> types)
    {
        var menus = new List<MenuItem>();
        var toolbars = new List<ToolbarItem>();
        var inspectors = new Dictionary<string, Type>(StringComparer.Ordinal);
        var windows = new Dictionary<string, Type>(StringComparer.Ordinal);
        var hints = new JsonObject();
        foreach (var type in types)
        {
            try
            {
                if (!type.IsAbstract && typeof(EditorWindow).IsAssignableFrom(type))
                {
                    windows[type.FullName!] = type;
                    if (type.GetCustomAttribute<EditorWindowAttribute>() is { } w)
                        menus.Add(new MenuItem(w.MenuPath, 0, null, type, false));
                }
                if (!type.IsAbstract && typeof(ComponentInspector).IsAssignableFrom(type) && type.GetConstructor(Type.EmptyTypes) != null)
                {
                    var probe = (ComponentInspector)Activator.CreateInstance(type)!;
                    inspectors[probe.ComponentName] = type;
                }
                if (type.IsValueType && typeof(IComponent).IsAssignableFrom(type) && FieldHints(type) is { } h)
                    hints[ComponentNameOf(type)] = h;
                foreach (var method in type.GetMethods(BindingFlags.Public | BindingFlags.Static | BindingFlags.DeclaredOnly))
                {
                    if (method.GetCustomAttribute<MenuItemAttribute>() is { } m)
                    {
                        if (method.GetParameters().Length != 0) Log.Error($"[MenuItem] {type.FullName}.{method.Name}: the method must have no parameters");
                        else menus.Add(new MenuItem(m.Path, m.Order, method, null, m.EditModeOnly));
                    }
                    if (method.GetCustomAttribute<ToolbarItemAttribute>() is { } t)
                    {
                        if (method.GetParameters().Length != 0) Log.Error($"[ToolbarItem] {type.FullName}.{method.Name}: the method must have no parameters");
                        else toolbars.Add(new ToolbarItem(t.Toolbar, t.Order, method));
                    }
                }
            }
            catch (Exception ex) when (ex is not OutOfMemoryException)
            {
                Log.Error($"editor extension {type.FullName}: {ex.Message}");
            }
        }
        s_menus = menus.OrderBy(m => m.Order).ThenBy(m => m.Path, StringComparer.Ordinal).ToList();
        s_toolbars = toolbars.OrderBy(t => t.Order).ToList();
        s_inspectorTypes = inspectors;
        s_windowTypes = windows;
        s_fieldHints = hints;
        SettingsPages.TypesLoaded(types);  // pages of Project Settings
        // windows that were open before the build
        foreach (var name in s_reopen.ToArray())
            if (s_windowTypes.TryGetValue(name, out var type)) TryOpen(type);
        s_reopen.Clear();
    }

    public static void TypesUnloading()
    {
        foreach (var name in s_open.Keys) if (!s_reopen.Contains(name)) s_reopen.Add(name);
        s_open.Clear();
        s_inspectors.Clear();
        s_menus = new();
        s_toolbars = new();
        s_inspectorTypes = new(StringComparer.Ordinal);
        s_windowTypes = new(StringComparer.Ordinal);
        s_fieldHints = new();
        SettingsPages.TypesUnloading();
        s_failed.Clear();
    }

    private static string ComponentNameOf(Type type) =>
        type.GetProperty("ComponentName", BindingFlags.Public | BindingFlags.Static)?.GetValue(null) as string ?? type.FullName!;

    // [Range], [Tooltip], [Header], [AssetType], ... of a component's fields, for the inspector
    private static JsonObject? FieldHints(Type type)
    {
        JsonObject? result = null;
        foreach (var field in type.GetFields(BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance))
        {
            var hint = new JsonObject();
            if (field.GetCustomAttribute<RangeAttribute>() is { } r) { hint["min"] = r.Min; hint["max"] = r.Max; hint["slider"] = r.Slider; }
            if (field.GetCustomAttribute<TooltipAttribute>() is { } t) hint["tooltip"] = t.Text;
            if (field.GetCustomAttribute<HeaderAttribute>() is { } h) hint["header"] = h.Title;
            if (field.GetCustomAttribute<LabelAttribute>() is { } l) hint["label"] = l.Text;
            if (field.GetCustomAttribute<HideInInspectorAttribute>() != null) hint["hidden"] = true;
            if (field.GetCustomAttribute<InspectorReadOnlyAttribute>() != null) hint["readOnly"] = true;
            if (field.GetCustomAttribute<ColorFieldAttribute>() != null || field.FieldType == typeof(Color32)) hint["color"] = true;
            if (field.GetCustomAttribute<DegreesAttribute>() != null) hint["degrees"] = true;
            if (field.GetCustomAttribute<AssetTypeAttribute>() is { } a) hint["assetTypes"] = Gui.KindMask(a.Kinds);
            if (hint.Count == 0) continue;
            (result ??= new JsonObject())[field.Name] = hint;
        }
        return result;
    }

    // ---- requests from the editor (JSON)

    public static string Handle(string json)
    {
        try
        {
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            string op = root.TryGetProperty("op", out var o) ? o.GetString() ?? "" : "";
            switch (op)
            {
                case "list":
                    return new JsonObject
                    {
                        ["ok"] = true,
                        ["menus"] = new JsonArray(s_menus.Select(m => (JsonNode)new JsonObject
                        {
                            ["path"] = m.Path,
                            ["window"] = m.Window != null,
                            ["editModeOnly"] = m.EditModeOnly,
                        }).ToArray()),
                        ["toolbars"] = new JsonArray(s_toolbars.Select(t => t.Toolbar).Distinct().Select(t => (JsonNode)JsonValue.Create(t)!).ToArray()),
                        ["inspectors"] = new JsonArray(s_inspectorTypes.Keys.Select(k => (JsonNode)JsonValue.Create(k)!).ToArray()),
                        ["fields"] = JsonNode.Parse(s_fieldHints.ToJsonString()),
                        ["windows"] = new JsonArray(s_open.Keys.Concat(s_reopen).Distinct().Select(k => (JsonNode)JsonValue.Create(k)!).ToArray()),
                        ["pages"] = new JsonArray(SettingsPages.All.Select(p => (JsonNode)new JsonObject
                        {
                            ["name"] = p.Name,
                            ["section"] = p.Section,
                            ["type"] = p.Type.FullName,
                            ["package"] = Runtime.Packages.IdOf(p.Type.Assembly) ?? "",  // whose translations its texts have
                        }).ToArray()),
                    }.ToJsonString();
                case "page.settings":  // the section as the page left it (after OpDrawSettingsPage said "changed")
                {
                    string name = root.TryGetProperty("page", out var pg) ? pg.GetString() ?? "" : "";
                    if (SettingsPages.Instance(name) is not { } page) return Error($"no settings page {name}");
                    return new JsonObject { ["ok"] = true, ["section"] = page.SectionName, ["settings"] = page.Settings.DeepClone() }.ToJsonString();
                }
                case "build.side":  // a game build: the client's copy of the pages' sections without their server-only keys
                {
                    string side = root.TryGetProperty("side", out var sd) ? sd.GetString() ?? "" : "";
                    var sections = side == "client" ? SettingsPages.ClientSections(Runtime.EngineEnvironment.Section) : new JsonObject();
                    return new JsonObject { ["ok"] = true, ["sections"] = sections }.ToJsonString();
                }
                case "undoCapture":  // the own undo of a window (EditorWindow.CaptureUndoState)
                case "undoRestore":
                {
                    string name = root.TryGetProperty("window", out var w) ? w.GetString() ?? "" : "";
                    if (!s_open.TryGetValue(name, out var window)) return Error($"the window {name} is not open");
                    if (op == "undoCapture")
                        return new JsonObject { ["ok"] = true, ["state"] = window.CaptureUndoState() }.ToJsonString();
                    string state = root.TryGetProperty("state", out var s) && s.ValueKind == JsonValueKind.String ? s.GetString() ?? "" : "";
                    window.RestoreUndoState(state);
                    return "{\"ok\":true}";
                }
                case "restore":  // windows open when the editor was closed
                    if (root.TryGetProperty("windows", out var list))
                        foreach (var item in list.EnumerateArray())
                        {
                            string name = item.GetString() ?? "";
                            if (s_windowTypes.TryGetValue(name, out var type)) TryOpen(type);
                        }
                    return "{\"ok\":true}";
                default:
                    return Error($"unknown op '{op}'");
            }
        }
        catch (Exception ex) { return Error(ex.Message); }
    }

    // 0: not said, 1: the scene, 2: nothing, 3: the window's own state (EditorGuiApi.UndoWindow)
    private static int UndoModeOf(EditorWindow window)
    {
        switch (window.UndoMode)
        {
            case WindowUndo.Scene: return 1;
            case WindowUndo.None: return 2;
            case WindowUndo.Own: return 3;
            default:
                var capture = window.GetType().GetMethod(nameof(EditorWindow.CaptureUndoState), BindingFlags.Instance | BindingFlags.NonPublic | BindingFlags.Public);
                return capture != null && capture.DeclaringType != typeof(EditorWindow) ? 3 : 0;
        }
    }

    private static string Error(string message) => new JsonObject { ["ok"] = false, ["error"] = message }.ToJsonString();

    // ---- calls from the editor every frame (main thread)

    private const int OpDrawWindows = 1, OpRunMenu = 2, OpDrawToolbar = 3, OpDrawInspector = 4, OpDrawSettingsPage = 5;

    public static int Call(int op, long a, long b, string text)
    {
        switch (op)
        {
            case OpDrawWindows: DrawWindows(); return 1;
            case OpRunMenu: return RunMenu(text) ? 1 : 0;
            case OpDrawToolbar: return DrawToolbar(text) ? 1 : 0;
            case OpDrawInspector: return DrawInspector((void*)a, (uint)b, text);
            case OpDrawSettingsPage: return DrawSettingsPage(text);
            default: return 0;
        }
    }

    private static void Report(string key, Exception ex)
    {
        var inner = ex is TargetInvocationException { InnerException: { } i } ? i : ex;
        if (s_failed.Add(key)) Log.Error($"{key}: {inner}");
    }

    private static void DrawWindows()
    {
        var api = EditorNative.Api;
        if (api == null) return;
        foreach (var (name, window) in s_open.ToArray())
        {
            int open = 1;
            var info = window.GetType().GetCustomAttribute<EditorWindowAttribute>();
            using var id = new U8(name);
            using var title = new U8(string.IsNullOrEmpty(window.Title) ? name : window.Title);
            int visible = api->BeginWindow(id.Ptr, title.Ptr, &open, info?.Width ?? 0, info?.Height ?? 0);
            api->UndoWindow(UndoModeOf(window));
            bool failed = false;
            if (visible != 0)
            {
                try { window.OnGui(); }
                catch (Exception ex)
                {
                    failed = true;
                    Report($"{name}.OnGui", ex);
                }
            }
            api->EndWindow(failed ? 1 : 0);
            if (open == 0) CloseWindow(window);
        }
    }

    private static bool RunMenu(string path)
    {
        var item = s_menus.FirstOrDefault(m => m.Path == path);
        if (item is null) return false;
        try
        {
            if (item.Window != null) OpenWindow(item.Window);
            else item.Method!.Invoke(null, null);
            return true;
        }
        catch (Exception ex)
        {
            var inner = ex is TargetInvocationException { InnerException: { } i } ? i : ex;
            Log.Error($"menu item {path}: {inner}");
            return false;
        }
    }

    // false when an item failed (the editor then closes what it left open)
    private static bool DrawToolbar(string toolbar)
    {
        bool ok = true;
        foreach (var item in s_toolbars)
        {
            if (item.Toolbar != toolbar) continue;
            try { item.Method.Invoke(null, null); }
            catch (Exception ex)
            {
                ok = false;
                Report($"[ToolbarItem] {item.Method.DeclaringType?.FullName}.{item.Method.Name}", ex);
            }
        }
        return ok;
    }

    // 1: drawn, 2: draw no default fields, 4: failed
    private static int DrawInspector(void* world, uint entity, string component)
    {
        if (!s_inspectorTypes.TryGetValue(component, out var type)) return 0;
        if (!s_inspectors.TryGetValue(component, out var inspector))
        {
            try { inspector = (ComponentInspector)Activator.CreateInstance(type)!; }
            catch (Exception ex) { Report($"{type.FullName}", ex); return 0; }
            s_inspectors[component] = inspector;
        }
        inspector.World = new World(world);
        inspector.Entity = new EntityId(entity);
        try { inspector.OnGui(); }
        catch (Exception ex)
        {
            Report($"{type.FullName}.OnGui", ex);
            return 1 | 4;  // the default fields stay usable
        }
        return 1 | (inspector.ReplaceDefaultFields ? 2 : 0);
    }

    // 1: drawn, 2: the settings changed (ask "page.settings"), 4: failed. text: {"page": name, "settings": {...}}
    private static int DrawSettingsPage(string text)
    {
        string name = "";
        try
        {
            var request = JsonNode.Parse(text) as JsonObject;
            name = (string?)request?["page"] ?? "";
            if (SettingsPages.Instance(name) is not { } page) return 0;
            page.Settings = request?["settings"] is JsonObject s ? (JsonObject)s.DeepClone() : new JsonObject();
            string before = page.Settings.ToJsonString();
            page.OnGui();
            return 1 | (page.Settings.ToJsonString() != before ? 2 : 0);
        }
        catch (Exception ex)
        {
            Report($"settings page {name}", ex);
            return 1 | 4;
        }
    }

    // ---- windows

    private static void TryOpen(Type type)
    {
        try { OpenWindow(type); }
        catch (Exception ex) { Report($"{type.FullName}", ex); }
    }

    public static EditorWindow OpenWindow(Type type)
    {
        string name = type.FullName!;
        if (s_open.TryGetValue(name, out var existing)) return existing;
        var window = (EditorWindow)Activator.CreateInstance(type, nonPublic: true)!;
        if (string.IsNullOrEmpty(window.Title))
        {
            var info = type.GetCustomAttribute<EditorWindowAttribute>();
            window.Title = info?.Title ?? info?.MenuPath.Split('/').Last() ?? type.Name;
        }
        window.IsOpen = true;
        s_open[name] = window;
        try { window.OnOpen(); }
        catch (Exception ex) { Report($"{name}.OnOpen", ex); }
        return window;
    }

    public static void CloseWindow(EditorWindow window)
    {
        string name = window.GetType().FullName!;
        if (!s_open.Remove(name)) return;
        window.IsOpen = false;
        try { window.OnClose(); }
        catch (Exception ex) { Report($"{name}.OnClose", ex); }
    }
}
