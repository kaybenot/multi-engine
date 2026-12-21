using System.Runtime.InteropServices;
using System.Text;

namespace MultiEngine;

/// <summary>
/// Game UI from client code: open and close documents (<c>.meui</c> files made in the UI Builder),
/// change what their elements show, fill lists from templates, and hear what the player does through
/// events (<see cref="UiClicked"/>, <see cref="UiValueChanged"/>, <see cref="UiSubmitted"/>,
/// <see cref="UiCanceled"/>). Documents and their elements have generated constants:
/// <c>UiDocuments.MainMenu.Asset</c> (the file) and <c>UiDocuments.MainMenu.Play</c> (an element named
/// "Play"), so a renamed element is a compile error, not a silent bug.
/// </summary>
/// <remarks>
/// <para>UI is client-side: on the server every call does nothing. A document is an entity with a
/// <see cref="UiDocument"/> (and ClientOnly); <see cref="Open"/> creates one, a scene can hold them too
/// (Entity &gt; UI in the editor).</para>
/// <para>Much needs no code at all: bindings read components of the document's source entity every
/// frame (<c>"HP {Health.current}"</c>), buttons can show / hide panels or send any event of the game
/// (<c>emit</c> actions), and reactions run actions when the game's events happen. Use code for what
/// the UI cannot know: lists of items, texts from the server, opening screens.</para>
/// <para>While the mouse is over a UI control the game does not see the click (<see cref="PointerOverUi"/>),
/// and while a text field has focus the game gets no keys (<see cref="Typing"/>).</para>
/// </remarks>
/// <example>
/// <code>
/// public sealed class MenuSystem : ClientSystem
/// {
///     EntityId _menu, _hud;
///
///     public override void OnStart()
///     {
///         _menu = Ui.Open(UiDocuments.MainMenu.Asset, order: 10, flags: UiFlags.Modal);
///         _hud = Ui.Open(UiDocuments.Hud.Asset, flags: UiFlags.SourcePlayer | UiFlags.PassThrough);
///     }
///
///     [Handler]
///     void OnClick(in UiClicked e)
///     {
///         if (e.Element == UiDocuments.MainMenu.Play) Ui.Hide(_menu);
///         if (e.Element == UiDocuments.MainMenu.Settings) Ui.SetVisible(_menu, UiDocuments.MainMenu.SettingsPanel, true);
///     }
///
///     void ShowInventory(Item[] items)
///     {
///         Ui.ClearChildren(_hud, UiDocuments.Hud.InventoryList);
///         foreach (var item in items)
///         {
///             UiId row = Ui.Instantiate(_hud, UiDocuments.InventoryRow.Asset, UiDocuments.Hud.InventoryList);
///             Ui.SetText(_hud, Ui.Find(_hud, row, "Label"), item.Name);
///             Ui.SetTag(_hud, row, item.Id);   // UiClicked.Tag of its buttons
///         }
///     }
/// }
/// </code>
/// </example>
public static unsafe class Ui
{
    private const string Lib = "me.ui";

    [DllImport(Lib, EntryPoint = "meUiFind")] private static extern uint NativeFind(void* host, int isServer, uint doc, byte* path);
    [DllImport(Lib, EntryPoint = "meUiFindIn")] private static extern uint NativeFindIn(void* host, int isServer, uint doc, uint parent, byte* name);
    [DllImport(Lib, EntryPoint = "meUiExists")] private static extern int NativeExists(void* host, int isServer, uint doc, uint id);
    [DllImport(Lib, EntryPoint = "meUiLoaded")] private static extern int NativeLoaded(void* host, int isServer, uint doc);
    [DllImport(Lib, EntryPoint = "meUiSetText")] private static extern void NativeSetText(void* host, int isServer, uint doc, uint id, byte* text);
    [DllImport(Lib, EntryPoint = "meUiGetText")] private static extern int NativeGetText(void* host, int isServer, uint doc, uint id, byte* buffer, int capacity);
    [DllImport(Lib, EntryPoint = "meUiSetValue")] private static extern void NativeSetValue(void* host, int isServer, uint doc, uint id, float value, int notify);
    [DllImport(Lib, EntryPoint = "meUiGetValue")] private static extern float NativeGetValue(void* host, int isServer, uint doc, uint id);
    [DllImport(Lib, EntryPoint = "meUiSetChecked")] private static extern void NativeSetChecked(void* host, int isServer, uint doc, uint id, int value, int notify);
    [DllImport(Lib, EntryPoint = "meUiGetChecked")] private static extern int NativeGetChecked(void* host, int isServer, uint doc, uint id);
    [DllImport(Lib, EntryPoint = "meUiSetVisible")] private static extern void NativeSetVisible(void* host, int isServer, uint doc, uint id, int visible);
    [DllImport(Lib, EntryPoint = "meUiIsVisible")] private static extern int NativeIsVisible(void* host, int isServer, uint doc, uint id);
    [DllImport(Lib, EntryPoint = "meUiSetEnabled")] private static extern void NativeSetEnabled(void* host, int isServer, uint doc, uint id, int enabled);
    [DllImport(Lib, EntryPoint = "meUiIsEnabled")] private static extern int NativeIsEnabled(void* host, int isServer, uint doc, uint id);
    [DllImport(Lib, EntryPoint = "meUiClass")] private static extern int NativeClass(void* host, int isServer, uint doc, uint id, byte* cls, int op);
    [DllImport(Lib, EntryPoint = "meUiHasClass")] private static extern int NativeHasClass(void* host, int isServer, uint doc, uint id, byte* cls);
    [DllImport(Lib, EntryPoint = "meUiFlash")] private static extern void NativeFlash(void* host, int isServer, uint doc, uint id, byte* cls, float seconds);
    [DllImport(Lib, EntryPoint = "meUiPlay")] private static extern int NativePlay(void* host, int isServer, uint doc, uint id, byte* name);
    [DllImport(Lib, EntryPoint = "meUiStop")] private static extern void NativeStop(void* host, int isServer, uint doc, uint id, byte* name);
    [DllImport(Lib, EntryPoint = "meUiIsPlaying")] private static extern int NativeIsPlaying(void* host, int isServer, uint doc, uint id, byte* name);
    [DllImport(Lib, EntryPoint = "meUiTween")]
    private static extern void NativeTween(void* host, int isServer, uint doc, uint id, byte* name, int property, float* from, float* to, float duration,
                                           float delay, int easing, int repeat, int flags);
    [DllImport(Lib, EntryPoint = "meUiListSetCount")] private static extern void NativeListSetCount(void* host, int isServer, uint doc, uint id, int count);
    [DllImport(Lib, EntryPoint = "meUiListCount")] private static extern int NativeListCount(void* host, int isServer, uint doc, uint id);
    [DllImport(Lib, EntryPoint = "meUiListSetItem")]
    private static extern void NativeListSetItem(void* host, int isServer, uint doc, uint id, int item, byte* field, double number, byte* text);
    [DllImport(Lib, EntryPoint = "meUiListScrollTo")] private static extern void NativeListScrollTo(void* host, int isServer, uint doc, uint id, int item);
    [DllImport(Lib, EntryPoint = "meUiFocus")] private static extern void NativeFocus(void* host, int isServer, uint doc, uint id);
    [DllImport(Lib, EntryPoint = "meUiSetImage")] private static extern void NativeSetImage(void* host, int isServer, uint doc, uint id, ulong image);
    [DllImport(Lib, EntryPoint = "meUiSetOptions")] private static extern void NativeSetOptions(void* host, int isServer, uint doc, uint id, byte** options, int count);
    [DllImport(Lib, EntryPoint = "meUiSetTag")] private static extern void NativeSetTag(void* host, int isServer, uint doc, uint id, long tag);
    [DllImport(Lib, EntryPoint = "meUiGetTag")] private static extern long NativeGetTag(void* host, int isServer, uint doc, uint id);
    [DllImport(Lib, EntryPoint = "meUiSetVar")] private static extern void NativeSetVar(void* host, int isServer, uint doc, byte* name, double number, byte* text);
    [DllImport(Lib, EntryPoint = "meUiInstantiate")] private static extern uint NativeInstantiate(void* host, int isServer, uint doc, ulong template, uint parent, byte* name);
    [DllImport(Lib, EntryPoint = "meUiDestroy")] private static extern void NativeDestroy(void* host, int isServer, uint doc, uint id);
    [DllImport(Lib, EntryPoint = "meUiClearChildren")] private static extern void NativeClearChildren(void* host, int isServer, uint doc, uint id);
    [DllImport(Lib, EntryPoint = "meUiChildCount")] private static extern int NativeChildCount(void* host, int isServer, uint doc, uint id);
    [DllImport(Lib, EntryPoint = "meUiChild")] private static extern uint NativeChild(void* host, int isServer, uint doc, uint id, int index);
    [DllImport(Lib, EntryPoint = "meUiGetRect")] private static extern int NativeGetRect(void* host, int isServer, uint doc, uint id, float* xywh);
    [DllImport(Lib, EntryPoint = "meUiSetPosition")] private static extern void NativeSetPosition(void* host, int isServer, uint doc, uint id, float x, float y);
    [DllImport(Lib, EntryPoint = "meUiSetSize")] private static extern void NativeSetSize(void* host, int isServer, uint doc, uint id, float width, float height);
    [DllImport(Lib, EntryPoint = "meUiGetPointer")] private static extern int NativeGetPointer(void* host, int isServer, uint doc, float* xy);
    [DllImport(Lib, EntryPoint = "meUiElementAt")] private static extern int NativeElementAt(void* host, int isServer, uint doc, float x, float y, uint* id);
    [DllImport(Lib, EntryPoint = "meUiPointerOverUi")] private static extern int NativePointerOverUi(void* host, int isServer);
    [DllImport(Lib, EntryPoint = "meUiTyping")] private static extern int NativeTyping(void* host, int isServer);

    // The calling client's ClientHost*; null on the server or outside game code (every call then does nothing).
    internal static void* Host => CurrentWorld.Exists && !CurrentWorld.IsServer ? (void*)CurrentWorld.NativeHost : null;

    // A zero-terminated, pinned UTF-8 copy of a string for the native calls.
    private ref struct Utf8
    {
        private readonly byte[]? _array;
        private readonly GCHandle _handle;
        public readonly byte* Pointer;

        public Utf8(string? text)
        {
            text ??= "";
            _array = new byte[Encoding.UTF8.GetByteCount(text) + 1];
            Encoding.UTF8.GetBytes(text, 0, text.Length, _array, 0);
            _handle = GCHandle.Alloc(_array, GCHandleType.Pinned);
            Pointer = (byte*)_handle.AddrOfPinnedObject();
        }

        public void Dispose()
        {
            if (_handle.IsAllocated) _handle.Free();
        }
    }

    // ------------------------------------------------------------------ documents

    /// <summary>Shows a document: creates a ClientOnly entity with a <see cref="UiDocument"/>.</summary>
    /// <param name="document">The .meui, e.g. <c>UiDocuments.MainMenu.Asset</c>.</param>
    /// <param name="order">Drawing order: higher on top (and first to get the mouse).</param>
    /// <param name="flags">How it is shown: <see cref="UiFlags.Modal"/> for pause menus, <see cref="UiFlags.SourcePlayer"/> and
    /// <see cref="UiFlags.PassThrough"/> for HUDs, <see cref="UiFlags.WorldSpace"/> for panels at an entity.</param>
    /// <param name="source">The entity bindings read (none: the document's own entity, or the local player with SourcePlayer).</param>
    /// <returns>The document's entity (pass it to the other calls); none on the server.</returns>
    public static EntityId Open(AssetRef document, int order = 0, UiFlags flags = UiFlags.None, EntityId source = default)
    {
        if (Host == null || !document.IsValid) return EntityId.None;
        var world = CurrentWorld.World;
        var e = world.Create();
        world.Add(e, "MultiEngine.ClientOnly");
        world.Add(e, new UiDocument { Document = document, Order = order, Flags = (uint)flags, Source = source });
        return e;
    }

    /// <summary>
    /// Split screen: puts a document in one local player's part of the screen (laid out in <paramref name="camera"/>'s
    /// viewport, world-space panels seen through that camera) and gives its menu navigation to that player's gamepad.
    /// </summary>
    /// <example>
    /// <code>
    /// for (int p = 0; p &lt; 2; p++)
    ///     Ui.ForPlayer(Ui.Open(UiDocuments.Hud.Asset, flags: UiFlags.PassThrough), p, _cameras[p]);
    /// </code>
    /// </example>
    /// <param name="document">The document's entity.</param>
    /// <param name="player">The local player (0..3), as in <see cref="Input.Player(int)"/>; -1: any gamepad and the keyboard.</param>
    /// <param name="camera">The player's camera; none: the whole screen.</param>
    public static void ForPlayer(EntityId document, int player, EntityId camera)
    {
        if (Host == null || !CurrentWorld.World.Has<UiDocument>(document)) return;
        CurrentWorld.World.Get<UiDocument>(document).ForPlayer(player, camera);
    }

    /// <summary>A panel at an entity in the 3D world (name plates, health bars): a world-space document on that entity
    /// (which then reads its own components in bindings). The entity needs a Transform.</summary>
    /// <param name="entity">The entity it follows.</param>
    /// <param name="document">The .meui.</param>
    /// <param name="offset">From the entity's position (default: 2 m up).</param>
    /// <param name="metersPerUnit">How big one document unit is in the world.</param>
    /// <param name="constantSize">The same size at every distance.</param>
    public static void Attach(EntityId entity, AssetRef document, System.Numerics.Vector3? offset = null, float metersPerUnit = 0.01f, bool constantSize = false)
    {
        if (Host == null || !document.IsValid) return;
        var flags = UiFlags.WorldSpace | UiFlags.PassThrough | (constantSize ? UiFlags.ConstantSize : UiFlags.None);
        var doc = new UiDocument { Document = document, Flags = (uint)flags, WorldScale = metersPerUnit };
        if (offset is { } o) doc.WorldOffset = o;
        CurrentWorld.World.Add(entity, doc);
    }

    /// <summary>Removes a document opened with <see cref="Open"/> (destroys its entity).</summary>
    /// <param name="document">The document's entity.</param>
    public static void Close(EntityId document)
    {
        if (Host == null || !CurrentWorld.World.IsAlive(document)) return;
        CurrentWorld.World.Destroy(document);
    }

    /// <summary>Shows or hides a whole document (it keeps its state: texts, values, scroll positions).</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="visible">False hides it.</param>
    public static void Show(EntityId document, bool visible = true)
    {
        if (Host == null || !CurrentWorld.World.Has<UiDocument>(document)) return;
        ref var d = ref CurrentWorld.World.Get<UiDocument>(document);
        d.Flags = visible ? d.Flags & ~(uint)UiFlags.Hidden : d.Flags | (uint)UiFlags.Hidden;
    }

    /// <summary>Hides a whole document (<see cref="Show"/> brings it back).</summary>
    /// <param name="document">The document's entity.</param>
    public static void Hide(EntityId document) => Show(document, false);

    /// <summary>True when the document exists and is not hidden.</summary>
    /// <param name="document">The document's entity.</param>
    public static bool IsShown(EntityId document) =>
        Host != null && CurrentWorld.World.Has<UiDocument>(document) && (CurrentWorld.World.Get<UiDocument>(document).Flags & (uint)UiFlags.Hidden) == 0;

    /// <summary>True when the document's file was found and its elements exist.</summary>
    /// <param name="document">The document's entity.</param>
    public static bool IsLoaded(EntityId document)
    {
        var h = Host;
        return h != null && NativeLoaded(h, 0, document.Value) != 0;
    }

    /// <summary>True while the mouse is over UI that takes it: the game should not react to the click (Input already hides
    /// the clicks the UI used).</summary>
    public static bool PointerOverUi
    {
        get
        {
            var h = Host;
            return h != null && NativePointerOverUi(h, 0) != 0;
        }
    }

    /// <summary>True while a text field has the keyboard (the game gets no keys).</summary>
    public static bool Typing
    {
        get
        {
            var h = Host;
            return h != null && NativeTyping(h, 0) != 0;
        }
    }

    // ------------------------------------------------------------------ elements

    /// <summary>An element by name or path ("Inventory/Slot3/Icon": each part inside the previous one).</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="nameOrPath">The element's name, or a path of names.</param>
    /// <returns>Its id (<see cref="UiId.Root"/> when not found: check with <see cref="Exists"/>).</returns>
    public static UiId Find(EntityId document, string nameOrPath)
    {
        var h = Host;
        if (h == null) return default;
        using var p = new Utf8(nameOrPath);
        return new UiId(NativeFind(h, 0, document.Value, p.Pointer));
    }

    /// <summary>An element inside another one, by name (list items made from one template have the same names inside).</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="parent">Where to look (e.g. what <see cref="Instantiate"/> returned).</param>
    /// <param name="name">The element's name in it.</param>
    /// <returns>Its id (<see cref="UiId.Root"/> when not found).</returns>
    public static UiId Find(EntityId document, UiId parent, string name)
    {
        var h = Host;
        if (h == null) return default;
        using var n = new Utf8(name);
        return new UiId(NativeFindIn(h, 0, document.Value, parent.Value, n.Pointer));
    }

    /// <summary>True when the element exists (it may be hidden).</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    public static bool Exists(EntityId document, UiId element)
    {
        var h = Host;
        return h != null && NativeExists(h, 0, document.Value, element.Value) != 0;
    }

    /// <summary>Sets what a text, button, toggle label, progress bar label or text field shows. A binding of the element
    /// (bind.text) overwrites it every frame. A text that starts with <c>@</c> is a localization key (<see cref="Loc"/>): it
    /// shows the key's string and follows <see cref="Loc.Language"/> (<c>@@</c> shows a literal <c>@</c>; text fields take
    /// any text as it is). In a rich text element tags work (<c>&lt;b&gt;</c>, <c>&lt;color=...&gt;</c>, <c>&lt;icon=...&gt;</c>): pass text
    /// from players through <see cref="EscapeRichText"/>.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="text">The new text.</param>
    public static void SetText(EntityId document, UiId element, string text)
    {
        var h = Host;
        if (h == null) return;
        using var t = new Utf8(text);
        NativeSetText(h, 0, document.Value, element.Value, t.Pointer);
    }

    /// <summary>The text of an element (what the player typed into a text field).</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <returns>The text ("" when the element is not there).</returns>
    public static string GetText(EntityId document, UiId element)
    {
        var h = Host;
        if (h == null) return "";
        int length = NativeGetText(h, 0, document.Value, element.Value, null, 0);
        if (length <= 0) return "";
        var buffer = new byte[length + 1];
        fixed (byte* p = buffer) NativeGetText(h, 0, document.Value, element.Value, p, buffer.Length);
        return Encoding.UTF8.GetString(buffer, 0, length);
    }

    /// <summary>Text from players (names, chat) for a rich text element: every <c>&lt;</c> doubled, so it cannot add tags.
    /// Bindings escape what they insert by themselves.</summary>
    /// <param name="text">Any text.</param>
    /// <returns>The text with <c>&lt;</c> as <c>&lt;&lt;</c>.</returns>
    public static string EscapeRichText(string text) => string.IsNullOrEmpty(text) ? "" : text.Replace("<", "<<");

    /// <summary>Sets a slider's or progress bar's value (clamped to its min / max, snapped to its step), a dropdown's
    /// selected index, or a ListView's selected item (-1: none).</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="value">The new value.</param>
    /// <param name="notify">Also send <see cref="UiValueChanged"/> and run the element's change actions.</param>
    public static void SetValue(EntityId document, UiId element, float value, bool notify = false)
    {
        var h = Host;
        if (h != null) NativeSetValue(h, 0, document.Value, element.Value, value, notify ? 1 : 0);
    }

    /// <summary>A slider's or progress bar's value, a dropdown's selected index, or a ListView's selected item.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    public static float GetValue(EntityId document, UiId element)
    {
        var h = Host;
        return h != null ? NativeGetValue(h, 0, document.Value, element.Value) : 0f;
    }

    /// <summary>Checks or unchecks a toggle.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The toggle.</param>
    /// <param name="value">Checked or not.</param>
    /// <param name="notify">Also send <see cref="UiValueChanged"/> and run the toggle's change actions.</param>
    public static void SetChecked(EntityId document, UiId element, bool value, bool notify = false)
    {
        var h = Host;
        if (h != null) NativeSetChecked(h, 0, document.Value, element.Value, value ? 1 : 0, notify ? 1 : 0);
    }

    /// <summary>True when a toggle is checked.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The toggle.</param>
    public static bool IsChecked(EntityId document, UiId element)
    {
        var h = Host;
        return h != null && NativeGetChecked(h, 0, document.Value, element.Value) != 0;
    }

    /// <summary>Shows or hides an element (and everything in it). Hidden elements leave their room to the others.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="visible">False hides it.</param>
    public static void SetVisible(EntityId document, UiId element, bool visible)
    {
        var h = Host;
        if (h != null) NativeSetVisible(h, 0, document.Value, element.Value, visible ? 1 : 0);
    }

    /// <summary>True when the element and everything around it are visible.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    public static bool IsVisible(EntityId document, UiId element)
    {
        var h = Host;
        return h != null && NativeIsVisible(h, 0, document.Value, element.Value) != 0;
    }

    /// <summary>Makes a control interactable or not (shown in its disabled style, takes no clicks).</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="enabled">False disables it.</param>
    public static void SetEnabled(EntityId document, UiId element, bool enabled)
    {
        var h = Host;
        if (h != null) NativeSetEnabled(h, 0, document.Value, element.Value, enabled ? 1 : 0);
    }

    /// <summary>True when the element is interactable.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    public static bool IsEnabled(EntityId document, UiId element)
    {
        var h = Host;
        return h != null && NativeIsEnabled(h, 0, document.Value, element.Value) != 0;
    }

    /// <summary>Adds a style class (from the document or its style sheets): "selected", "danger", ...</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="cls">The class's name.</param>
    public static void AddClass(EntityId document, UiId element, string cls) => Class(document, element, cls, 0);

    /// <summary>Removes a style class.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="cls">The class's name.</param>
    public static void RemoveClass(EntityId document, UiId element, string cls) => Class(document, element, cls, 1);

    /// <summary>Adds the class if the element does not have it, removes it otherwise.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="cls">The class's name.</param>
    /// <returns>True when it has the class now.</returns>
    public static bool ToggleClass(EntityId document, UiId element, string cls) => Class(document, element, cls, 2);

    /// <summary>Adds or removes a class.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="cls">The class's name.</param>
    /// <param name="on">True adds it, false removes it.</param>
    public static void SetClass(EntityId document, UiId element, string cls, bool on) => Class(document, element, cls, on ? 0 : 1);

    /// <summary>True when the element has the class.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="cls">The class's name.</param>
    public static bool HasClass(EntityId document, UiId element, string cls)
    {
        var h = Host;
        if (h == null) return false;
        using var c = new Utf8(cls);
        return NativeHasClass(h, 0, document.Value, element.Value, c.Pointer) != 0;
    }

    private static bool Class(EntityId document, UiId element, string cls, int op)
    {
        var h = Host;
        if (h == null) return false;
        using var c = new Utf8(cls);
        return NativeClass(h, 0, document.Value, element.Value, c.Pointer, op) != 0;
    }

    /// <summary>Adds a class for a moment (a hit flash, a highlight); its style's transition blends it in and out.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="cls">The class's name.</param>
    /// <param name="seconds">How long it stays.</param>
    public static void Flash(EntityId document, UiId element, string cls, float seconds = 0.3f)
    {
        var h = Host;
        if (h == null) return;
        using var c = new Utf8(cls);
        NativeFlash(h, 0, document.Value, element.Value, c.Pointer, seconds);
    }

    /// <summary>Plays an animation on an element: one of the document's or its style sheets' (Animations in the UI
    /// Builder), or a built-in one (<c>fadeIn</c>, <c>popIn</c>, <c>slideInUp</c>, <c>pulse</c>, <c>shake</c>, ...).
    /// Playing one that already plays starts it again.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="animation">The animation's name.</param>
    /// <returns>False if there is no animation of that name.</returns>
    public static bool Play(EntityId document, UiId element, string animation)
    {
        var h = Host;
        if (h == null) return false;
        using var n = new Utf8(animation);
        return NativePlay(h, 0, document.Value, element.Value, n.Pointer) != 0;
    }

    /// <summary>Stops an animation; the element looks as it did without it.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="animation">The animation's name (or the tween's); null stops every one.</param>
    public static void Stop(EntityId document, UiId element, string? animation = null)
    {
        var h = Host;
        if (h == null) return;
        using var n = new Utf8(animation ?? "");
        NativeStop(h, 0, document.Value, element.Value, n.Pointer);
    }

    /// <summary>Whether an animation still plays on an element (one that ended and holds its last key does not).</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="animation">The animation's name; null: any.</param>
    /// <returns>True while it plays.</returns>
    public static bool IsPlaying(EntityId document, UiId element, string? animation = null)
    {
        var h = Host;
        if (h == null) return false;
        using var n = new Utf8(animation ?? "");
        return NativeIsPlaying(h, 0, document.Value, element.Value, n.Pointer) != 0;
    }

    /// <summary>Animates one value of an element from code, from one value to another: a number popping up, a bar
    /// flashing red. The style is untouched: when the tween ends the element looks as before, unless
    /// <paramref name="hold"/>.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="property">What changes.</param>
    /// <param name="from">The start: x for opacity, (x, y) for translate (document units) and scale, (r, g, b, a) for colors.</param>
    /// <param name="to">The end, the same way.</param>
    /// <param name="duration">Seconds.</param>
    /// <param name="easing">How time runs through it.</param>
    /// <param name="delay">Seconds before it starts.</param>
    /// <param name="repeat">Times it plays; 0 = forever.</param>
    /// <param name="alternate">Every other time backwards.</param>
    /// <param name="hold">Keeps the end value when it ends.</param>
    /// <param name="name">A name for <see cref="Stop"/>; a new tween replaces one of the same name.</param>
    public static void Tween(EntityId document, UiId element, UiTweenProperty property, System.Numerics.Vector4 from, System.Numerics.Vector4 to, float duration,
                             UiEasing easing = UiEasing.Out, float delay = 0, int repeat = 1, bool alternate = false, bool hold = false, string name = "tween")
    {
        var h = Host;
        if (h == null) return;
        using var n = new Utf8(name);
        float* f = stackalloc float[4] { from.X, from.Y, from.Z, from.W };
        float* t = stackalloc float[4] { to.X, to.Y, to.Z, to.W };
        NativeTween(h, 0, document.Value, element.Value, n.Pointer, (int)property, f, t, duration, delay, (int)easing, repeat,
                    (alternate ? 1 : 0) | (hold ? 2 : 0));
    }

    /// <summary>Gives a control the focus (a text field starts taking the keyboard).</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The control; <see cref="UiId.Root"/> takes the focus away.</param>
    public static void Focus(EntityId document, UiId element)
    {
        var h = Host;
        if (h != null) NativeFocus(h, 0, document.Value, element.Value);
    }

    /// <summary>Shows another texture in an image (or any element's background image).</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="texture">A texture asset (icons of items, avatars).</param>
    public static void SetImage(EntityId document, UiId element, AssetRef texture)
    {
        var h = Host;
        if (h != null) NativeSetImage(h, 0, document.Value, element.Value, texture.Id);
    }

    /// <summary>Replaces a dropdown's options.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The dropdown.</param>
    /// <param name="options">The options, in order (its value is the index).</param>
    public static void SetOptions(EntityId document, UiId element, IReadOnlyList<string> options)
    {
        var h = Host;
        if (h == null) return;
        int n = options.Count;
        var handles = new GCHandle[n];
        byte** list = stackalloc byte*[Math.Max(1, n)];
        try
        {
            for (int i = 0; i < n; i++)
            {
                var text = options[i] ?? "";
                var bytes = new byte[Encoding.UTF8.GetByteCount(text) + 1];
                Encoding.UTF8.GetBytes(text, 0, text.Length, bytes, 0);
                handles[i] = GCHandle.Alloc(bytes, GCHandleType.Pinned);
                list[i] = (byte*)handles[i].AddrOfPinnedObject();
            }
            NativeSetOptions(h, 0, document.Value, element.Value, list, n);
        }
        finally
        {
            foreach (var handle in handles)
                if (handle.IsAllocated) handle.Free();
        }
    }

    /// <summary>Attaches a number of yours to an element: <see cref="UiClicked.Tag"/> (and the other events) of it and
    /// everything inside it carry it. Use it for list items: the item's id.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="tag">Any number (0 = none).</param>
    public static void SetTag(EntityId document, UiId element, long tag)
    {
        var h = Host;
        if (h != null) NativeSetTag(h, 0, document.Value, element.Value, tag);
    }

    /// <summary>The tag of the element or its nearest ancestor (0 = none).</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    public static long GetTag(EntityId document, UiId element)
    {
        var h = Host;
        return h != null ? NativeGetTag(h, 0, document.Value, element.Value) : 0;
    }

    /// <summary>Sets a <c>$variable</c> that the document's bindings read (<c>"Gold: {$gold}"</c>).</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="name">The variable's name, without '$'.</param>
    /// <param name="value">The number.</param>
    public static void SetVar(EntityId document, string name, double value)
    {
        var h = Host;
        if (h == null) return;
        using var n = new Utf8(name);
        NativeSetVar(h, 0, document.Value, n.Pointer, value, null);
    }

    /// <summary>Sets a <c>$variable</c> to a text.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="name">The variable's name, without '$'.</param>
    /// <param name="value">The text.</param>
    public static void SetVar(EntityId document, string name, string value)
    {
        var h = Host;
        if (h == null) return;
        using var n = new Utf8(name);
        using var v = new Utf8(value);
        NativeSetVar(h, 0, document.Value, n.Pointer, 0, v.Pointer);
    }

    /// <summary>Sets a <c>$variable</c> to true (1) or false (0): bind.visible / bind.enabled read it.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="name">The variable's name, without '$'.</param>
    /// <param name="value">The flag.</param>
    public static void SetVar(EntityId document, string name, bool value) => SetVar(document, name, value ? 1.0 : 0.0);

    // ------------------------------------------------------------------ lists

    /// <summary>Sets how many items a ListView has. Only the rows in view exist, so a list of thousands costs what a
    /// screenful does; give each item's values with <see cref="SetListItem"/>.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="list">The ListView.</param>
    /// <param name="count">The number of items (fewer drops the items past it).</param>
    public static void SetListCount(EntityId document, UiId list, int count)
    {
        var h = Host;
        if (h != null) NativeListSetCount(h, 0, document.Value, list.Value, count);
    }

    /// <summary>How many items a ListView has.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="list">The ListView.</param>
    /// <returns>The count (0 for other elements).</returns>
    public static int GetListCount(EntityId document, UiId list)
    {
        var h = Host;
        return h != null ? NativeListCount(h, 0, document.Value, list.Value) : 0;
    }

    /// <summary>Gives the values of one item of a ListView: its rows' bindings read them as <c>item.name</c>
    /// (also <c>item.index</c> and <c>item.selected</c>). Numbers (and bools as 1 / 0) stay numbers, anything else
    /// becomes its text. An index past the count adds items.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="list">The ListView.</param>
    /// <param name="index">The item, from 0.</param>
    /// <param name="fields">Field names and values: <c>("name", "Sword"), ("count", 3)</c>.</param>
    /// <example>
    /// <code>
    /// Ui.SetListCount(_menu, UiDocuments.Inventory.Items, items.Count);
    /// for (int i = 0; i &lt; items.Count; i++)
    ///     Ui.SetListItem(_menu, UiDocuments.Inventory.Items, i, ("name", items[i].Name), ("count", items[i].Count));
    /// </code>
    /// </example>
    public static void SetListItem(EntityId document, UiId list, int index, params (string Name, object? Value)[] fields)
    {
        var h = Host;
        if (h == null) return;
        foreach (var (name, value) in fields)
        {
            using var n = new Utf8(name);
            switch (value)
            {
                case bool b: NativeListSetItem(h, 0, document.Value, list.Value, index, n.Pointer, b ? 1 : 0, null); break;
                case sbyte or byte or short or ushort or int or uint or long or ulong or float or double or decimal:
                    NativeListSetItem(h, 0, document.Value, list.Value, index, n.Pointer, Convert.ToDouble(value, System.Globalization.CultureInfo.InvariantCulture), null);
                    break;
                default:
                {
                    using var t = new Utf8(value?.ToString() ?? "");
                    NativeListSetItem(h, 0, document.Value, list.Value, index, n.Pointer, 0, t.Pointer);
                    break;
                }
            }
        }
    }

    /// <summary>Scrolls a ListView so that an item is in view (the least it has to).</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="list">The ListView.</param>
    /// <param name="index">The item.</param>
    public static void ScrollToItem(EntityId document, UiId list, int index)
    {
        var h = Host;
        if (h != null) NativeListScrollTo(h, 0, document.Value, list.Value, index);
    }

    /// <summary>Adds a copy of another document's root (a template: a list row, a card, a slot) inside an element.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="template">The template's .meui, e.g. <c>UiDocuments.InventoryRow.Asset</c>.</param>
    /// <param name="parent">Where it goes (usually a ScrollView or a panel with a column / grid container).</param>
    /// <param name="name">A name for the copy ("" keeps the template root's name).</param>
    /// <returns>The new element (find what is inside it with <see cref="Find(EntityId, UiId, string)"/>); root when it failed.</returns>
    public static UiId Instantiate(EntityId document, AssetRef template, UiId parent, string name = "")
    {
        var h = Host;
        if (h == null) return default;
        using var n = new Utf8(name);
        return new UiId(NativeInstantiate(h, 0, document.Value, template.Id, parent.Value, n.Pointer));
    }

    /// <summary>Removes an element and everything in it.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element (not the root).</param>
    public static void Destroy(EntityId document, UiId element)
    {
        var h = Host;
        if (h != null) NativeDestroy(h, 0, document.Value, element.Value);
    }

    /// <summary>Removes everything inside an element (before filling a list again).</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    public static void ClearChildren(EntityId document, UiId element)
    {
        var h = Host;
        if (h != null) NativeClearChildren(h, 0, document.Value, element.Value);
    }

    /// <summary>The elements directly inside an element.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <returns>Their ids, in order.</returns>
    public static UiId[] Children(EntityId document, UiId element)
    {
        var h = Host;
        if (h == null) return Array.Empty<UiId>();
        int n = NativeChildCount(h, 0, document.Value, element.Value);
        var list = new UiId[n];
        for (int i = 0; i < n; i++) list[i] = new UiId(NativeChild(h, 0, document.Value, element.Value, i));
        return list;
    }

    /// <summary>A Chart element: its series, to fill from code (<see cref="ChartSeries.Push"/>, <see cref="ChartSeries.SetData"/>).</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The Chart element (a generated constant: <c>UiDocuments.Hud.FrameChart</c>).</param>
    /// <returns>The chart (calls do nothing when the element is not a chart).</returns>
    public static UiChart Chart(EntityId document, UiId element) => new(document, element);

    /// <summary>Where an element is, in document units (the scaler's reference resolution), after the last layout.</summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="x">Left.</param>
    /// <param name="y">Top.</param>
    /// <param name="width">Width.</param>
    /// <param name="height">Height.</param>
    /// <returns>False when the element is not there.</returns>
    public static bool GetRect(EntityId document, UiId element, out float x, out float y, out float width, out float height)
    {
        x = y = width = height = 0;
        var h = Host;
        if (h == null) return false;
        float* r = stackalloc float[4];
        if (NativeGetRect(h, 0, document.Value, element.Value, r) == 0) return false;
        x = r[0];
        y = r[1];
        width = r[2];
        height = r[3];
        return true;
    }

    /// <summary>
    /// Moves an element placed by its anchors: the offset of its pivot from its anchor point, in document units (the
    /// Position of the UI Builder's Layout). For elements whose parent places children freely (container None) or that
    /// ignore their parent's layout: an item following the pointer while it is dragged, things laid over a grid.
    /// </summary>
    /// <remarks>
    /// With the anchor and the pivot at the top left (0, 0) the position is the element's top left corner inside its
    /// parent. Children of a Row, Column, Grid or Wrap are placed by their container: this changes nothing for them
    /// unless they ignore the layout.
    /// </remarks>
    /// <example>
    /// <code>
    /// // an icon that follows the pointer while an item is dragged ("Drag": anchor and pivot top left, ignores the pointer)
    /// if (Ui.TryGetPointer(doc, out float x, out float y)) Ui.SetPosition(doc, UiDocuments.Inventory.Drag, x - 32, y - 32);
    /// </code>
    /// </example>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="x">To the right of the anchor point.</param>
    /// <param name="y">Below the anchor point.</param>
    public static void SetPosition(EntityId document, UiId element, float x, float y)
    {
        var h = Host;
        if (h != null) NativeSetPosition(h, 0, document.Value, element.Value, x, y);
    }

    /// <summary>
    /// Gives an element a fixed size in document units (the Size of the UI Builder's Layout; automatic sizing is
    /// turned off). An axis the element stretches along between two anchors keeps following its parent.
    /// </summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="element">The element.</param>
    /// <param name="width">Width.</param>
    /// <param name="height">Height.</param>
    public static void SetSize(EntityId document, UiId element, float width, float height)
    {
        var h = Host;
        if (h != null) NativeSetSize(h, 0, document.Value, element.Value, width, height);
    }

    /// <summary>
    /// Where the pointer is in a document's units (the same as <see cref="GetRect"/> and the pointer events), as of
    /// the last frame's input. False while it is not over the document's view or a document above has it; the
    /// position is given all the same.
    /// </summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="x">From the left.</param>
    /// <param name="y">From the top.</param>
    public static bool TryGetPointer(EntityId document, out float x, out float y)
    {
        x = y = 0;
        var h = Host;
        if (h == null) return false;
        float* p = stackalloc float[2];
        bool over = NativeGetPointer(h, 0, document.Value, p) != 0;
        x = p[0];
        y = p[1];
        return over;
    }

    /// <summary>
    /// The element at a point of a document (document units): the one the pointer events would name there, i.e. the
    /// topmost element that takes the pointer. False when there is none.
    /// </summary>
    /// <param name="document">The document's entity.</param>
    /// <param name="x">From the left.</param>
    /// <param name="y">From the top.</param>
    /// <param name="element">The element (<see cref="GetTag"/> gives its data).</param>
    public static bool ElementAt(EntityId document, float x, float y, out UiId element)
    {
        element = default;
        var h = Host;
        if (h == null) return false;
        uint id = 0;
        if (NativeElementAt(h, 0, document.Value, x, y, &id) == 0) return false;
        element = new UiId(id);
        return true;
    }
}

/// <summary>How time runs through a UI animation (<see cref="Ui.Tween"/>).</summary>
public enum UiEasing
{
    /// <summary>Evenly.</summary>
    Linear,
    /// <summary>Slow start.</summary>
    In,
    /// <summary>Slow end.</summary>
    Out,
    /// <summary>Slow start and end.</summary>
    InOut,
    /// <summary>Pulls back first.</summary>
    InBack,
    /// <summary>Overshoots, then settles (pop-ins).</summary>
    OutBack,
    /// <summary>Bounces at the end.</summary>
    OutBounce,
    /// <summary>Springs around the end.</summary>
    OutElastic,
}

/// <summary>What <see cref="Ui.Tween"/> animates.</summary>
public enum UiTweenProperty
{
    /// <summary>Multiplies the element's opacity (x).</summary>
    Opacity,
    /// <summary>Moves it as drawn (x, y in document units), not its layout.</summary>
    Translate,
    /// <summary>Scales it as drawn around its center (x, y; 1 = as laid out).</summary>
    Scale,
    /// <summary>Its background color (r, g, b, a).</summary>
    Background,
    /// <summary>Its text color.</summary>
    Color,
    /// <summary>The tint of its image.</summary>
    Tint,
}
