using System.Numerics;
using System.Runtime.InteropServices;

namespace MultiEngine.Editor;

/// <summary>Icons of the editor (the same as in its own windows and toolbars).</summary>
public enum Icon
{
#pragma warning disable CS1591 // names say what they show
    None, Move, Rotate, Scale, World, Local, Snap, Eye, EyeOff, Lock, Unlock,
    Camera, Light, Plus, Minus, Search, Folder, FolderOpen, File, Script, Model, Texture, Prefab, Scene,
    Material, Audio, Animation, Text, Entity, Server, Client, Gear, Grid, List, Filter,
    ChevronRight, ChevronDown, Play, Pause, Stop, Step, Warning, Error, Info, Close, Refresh, Up, Dots,
    Window, Palette, Tool, Link, Check, Home, Package, Sort, Collapse, Expand, Static,
#pragma warning restore CS1591
}

/// <summary>What a <see cref="Gui.HelpBox"/> says.</summary>
public enum MessageKind
{
    /// <summary>Information (accent color).</summary>
    Info,
    /// <summary>Something to check (yellow).</summary>
    Warning,
    /// <summary>Something wrong (red).</summary>
    Error,
}

/// <summary>
/// Draws the editor's UI from C#: inside <see cref="EditorWindow.OnGui"/>,
/// <see cref="ComponentInspector.OnGui"/> and <see cref="ToolbarItemAttribute"/> methods.
/// </summary>
/// <remarks>
/// Immediate mode: call the functions every frame for what should be visible; a field function
/// takes the value by <c>ref</c>, shows it and returns true when the user changed it this frame.
/// Fields (functions with a label) line up in two columns like the inspector (names left,
/// values right). Everything uses the editor's theme and icons, so it looks like the editor.
/// Works only inside the editor: elsewhere the functions throw.
/// </remarks>
/// <example>
/// <code>
/// [EditorWindow("Tools/Wave Designer")]
/// public sealed class WaveDesigner : EditorWindow
/// {
///     int _count = 5;
///     AssetRef _enemy;
///     protected override void OnGui()
///     {
///         Gui.Field("Enemies", ref _count, 1, 50);
///         Gui.AssetField("Enemy", ref _enemy, AssetKind.Prefab);
///         if (Gui.Button("Spawn in the scene", Icon.Plus))
///             for (int i = 0; i &lt; _count; i++) EditorScene.Instantiate(_enemy, new Vector3(i * 2, 0, 0));
///     }
/// }
/// </code>
/// </example>
public static unsafe class Gui
{
    private static EditorGuiApi* A => EditorNative.Require();

    // ---- text

    /// <summary>A line of text.</summary>
    public static void Label(string text) { using var t = new U8(text); A->Text(t.Ptr, 0); }
    /// <summary>Dimmed text.</summary>
    public static void DimLabel(string text) { using var t = new U8(text); A->Text(t.Ptr, 1); }
    /// <summary>Text that wraps at the window's edge.</summary>
    public static void Paragraph(string text) { using var t = new U8(text); A->Text(t.Ptr, 2); }
    /// <summary>A dimmed explanation that wraps (like the editor's hints).</summary>
    public static void Hint(string text) { using var t = new U8(text); A->Text(t.Ptr, 3); }
    /// <summary>A group title with a line.</summary>
    public static void Header(string text) { using var t = new U8(text); A->Text(t.Ptr, 4); }
    /// <summary>A message in a colored box (info, warning, error).</summary>
    public static void HelpBox(string text, MessageKind kind = MessageKind.Info) { using var t = new U8(text); A->HelpBox(t.Ptr, (int)kind); }
    /// <summary>Tooltip for the previous item (shown while the mouse is over it).</summary>
    public static void Tooltip(string text) { using var t = new U8(text); A->Tooltip(t.Ptr); }

    // ---- layout

    /// <summary>A horizontal line.</summary>
    public static void Separator() => A->Separator();
    /// <summary>Empty space (pixels, before the UI scale).</summary>
    public static void Space(float pixels = 8) => A->Space(pixels);
    /// <summary>The next item goes on the same line as the previous one.</summary>
    public static void SameLine() => A->SameLine();
    /// <summary>Items until <see cref="EndHorizontal"/> go side by side.</summary>
    public static void BeginHorizontal() => A->BeginHorizontal();
    /// <summary>Ends <see cref="BeginHorizontal"/>.</summary>
    public static void EndHorizontal() => A->EndHorizontal();
    /// <summary>Moves the following items to the right (negative: back to the left).</summary>
    public static void Indent(float pixels = 16) => A->Indent(pixels);
    /// <summary>Items until <see cref="EndDisabled"/> are greyed out and do not react when <paramref name="disabled"/>.</summary>
    public static void BeginDisabled(bool disabled = true) => A->BeginDisabled(disabled ? 1 : 0);
    /// <summary>Ends <see cref="BeginDisabled"/>.</summary>
    public static void EndDisabled() => A->EndDisabled();
    /// <summary>A scrolling area <paramref name="height"/> pixels high (0 = the rest of the window). Always call <see cref="EndScroll"/>.</summary>
    public static bool BeginScroll(string id, float height = 0, bool border = true) { using var t = new U8(id); return A->BeginChild(t.Ptr, height, border ? 1 : 0) != 0; }
    /// <summary>Ends <see cref="BeginScroll"/>.</summary>
    public static void EndScroll() => A->EndChild();
    /// <summary>The width left on the current line, in pixels.</summary>
    public static float AvailableWidth => A->AvailableWidth();
    /// <summary>Makes the ids of the items until <see cref="PopId"/> unique (several items with the same label, e.g. in a loop).</summary>
    public static void PushId(string id) { using var t = new U8(id); A->PushId(t.Ptr); }
    /// <summary>Makes the ids of the items until <see cref="PopId"/> unique.</summary>
    public static void PushId(int id) => PushId(id.ToString());
    /// <summary>Ends <see cref="PushId(string)"/>.</summary>
    public static void PopId() => A->PopId();

    // ---- buttons

    /// <summary>A button; true when clicked. <paramref name="width"/>: 0 = fits the label, -1 = full width.</summary>
    public static bool Button(string label, Icon icon = Icon.None, float width = 0, string? tooltip = null)
    {
        using var l = new U8(label);
        using var t = new U8(tooltip);
        return A->Button(l.Ptr, (int)icon, width, 0, t.Ptr) != 0;
    }

    /// <summary>A button that stays pressed while <paramref name="on"/>; true when clicked (flip your value then).</summary>
    public static bool ToggleButton(string label, bool on, Icon icon = Icon.None, string? tooltip = null)
    {
        using var l = new U8(label);
        using var t = new U8(tooltip);
        return A->Button(l.Ptr, (int)icon, 0, on ? 1 : 0, t.Ptr) != 0;
    }

    /// <summary>A small square button with an icon (toolbars); true when clicked.</summary>
    public static bool IconButton(string id, Icon icon, string? tooltip = null, bool active = false)
    {
        using var i = new U8(id);
        using var t = new U8(tooltip);
        return A->IconButton(i.Ptr, (int)icon, t.Ptr, active ? 1 : 0) != 0;
    }

    /// <summary>A row of a list that can be selected; true when clicked.</summary>
    public static bool Selectable(string label, bool selected = false) { using var l = new U8(label); return A->Selectable(l.Ptr, selected ? 1 : 0) != 0; }

    /// <summary>A collapsible section header (like the inspector's components); true while open.</summary>
    public static bool Foldout(string label, Icon icon = Icon.None, bool defaultOpen = true) { using var l = new U8(label); return A->Foldout(l.Ptr, (int)icon, defaultOpen ? 1 : 0) != 0; }

    // ---- fields: a name and a value; true when the user changed the value

    /// <summary>A checkbox.</summary>
    public static bool Field(string label, ref bool value)
    {
        using var l = new U8(label);
        int v = value ? 1 : 0;
        bool changed = A->Toggle(l.Ptr, &v) != 0;
        value = v != 0;
        return changed;
    }

    /// <summary>A number (drag it or type it). With <paramref name="min"/> &lt; <paramref name="max"/> it stays in that range.</summary>
    public static bool Field(string label, ref float value, float min = 0, float max = 0)
    {
        using var l = new U8(label);
        fixed (float* p = &value) return A->FloatField(l.Ptr, p, min, max, 0) != 0;
    }

    /// <summary>A whole number. With <paramref name="min"/> &lt; <paramref name="max"/> it stays in that range.</summary>
    public static bool Field(string label, ref int value, int min = 0, int max = 0)
    {
        using var l = new U8(label);
        fixed (int* p = &value) return A->IntField(l.Ptr, p, min, max, 0) != 0;
    }

    /// <summary>A slider between <paramref name="min"/> and <paramref name="max"/>.</summary>
    public static bool Slider(string label, ref float value, float min, float max)
    {
        using var l = new U8(label);
        fixed (float* p = &value) return A->FloatField(l.Ptr, p, min, max, 1) != 0;
    }

    /// <summary>A slider for whole numbers.</summary>
    public static bool Slider(string label, ref int value, int min, int max)
    {
        using var l = new U8(label);
        fixed (int* p = &value) return A->IntField(l.Ptr, p, min, max, 1) != 0;
    }

    /// <summary>Three numbers (a position, a direction, a size).</summary>
    public static bool Field(string label, ref Vector3 value)
    {
        using var l = new U8(label);
        fixed (Vector3* p = &value) return A->Vector3Field(l.Ptr, (float*)p) != 0;
    }

    /// <summary>A text field (one line, or several with <paramref name="multiline"/>).</summary>
    public static bool Field(string label, ref string value, bool multiline = false)
    {
        using var l = new U8(label);
        using var v = new U8(value ?? "");
        byte* result = null;
        if (A->TextField(l.Ptr, v.Ptr, multiline ? 1 : 0, &result) == 0) return false;
        value = EditorNative.String(result) ?? "";
        return true;
    }

    /// <summary>A choice of an enum's values.</summary>
    public static bool Field<TEnum>(string label, ref TEnum value) where TEnum : struct, Enum
    {
        var values = Enum.GetValues<TEnum>();
        int index = Array.IndexOf(values, value);
        if (!Dropdown(label, ref index, Enum.GetNames<TEnum>())) return false;
        value = values[index];
        return true;
    }

    /// <summary>A choice of one of <paramref name="options"/> (the index of the chosen one).</summary>
    public static bool Dropdown(string label, ref int index, IReadOnlyList<string> options)
    {
        using var l = new U8(label);
        using var items = new U8(string.Join('\n', options));
        fixed (int* p = &index) return A->Dropdown(l.Ptr, p, items.Ptr) != 0;
    }

    /// <summary>A color with alpha (0..1 each).</summary>
    public static bool ColorField(string label, ref Vector4 rgba)
    {
        using var l = new U8(label);
        fixed (Vector4* p = &rgba) return A->ColorField(l.Ptr, (float*)p, 1) != 0;
    }

    /// <summary>A color without alpha (0..1 each).</summary>
    public static bool ColorField(string label, ref Vector3 rgb)
    {
        using var l = new U8(label);
        fixed (Vector3* p = &rgb) return A->ColorField(l.Ptr, (float*)p, 0) != 0;
    }

    /// <summary>A project file of the given kinds (none = any): the editor's picker with previews.</summary>
    public static bool AssetField(string label, ref AssetRef value, params AssetKind[] kinds)
    {
        using var l = new U8(label);
        ulong id = value.Id;
        bool changed = A->AssetField(l.Ptr, &id, KindMask(kinds)) != 0;
        if (changed) value = new AssetRef(id);
        return changed;
    }

    /// <summary>An entity of the scene: pick one from a list or drag it from the Hierarchy.</summary>
    public static bool EntityField(string label, ref EntityId value)
    {
        using var l = new U8(label);
        uint id = value.Value;
        bool changed = A->EntityField(l.Ptr, &id) != 0;
        if (changed) value = new EntityId(id);
        return changed;
    }

    /// <summary>A picture of a project file (its thumbnail, or its kind's icon), <paramref name="size"/> pixels square.</summary>
    public static void AssetPreview(AssetRef asset, float size = 64) => A->AssetPreview(asset.Id, size);

    /// <summary>A progress bar (0..1) with an optional text.</summary>
    public static void ProgressBar(float fraction, string? text = null) { using var t = new U8(text); A->ProgressBar(fraction, t.Ptr); }

    internal static uint KindMask(AssetKind[]? kinds)
    {
        uint mask = 0;
        if (kinds != null)
            foreach (var k in kinds) mask |= 1u << (int)k;
        return mask;
    }
}
