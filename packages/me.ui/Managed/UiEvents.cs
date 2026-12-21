namespace MultiEngine;

/// <summary>
/// An element of a UI document: the FNV-1a hash of its name (what the generated
/// <c>UiDocuments.&lt;Document&gt;.&lt;Element&gt;</c> constants hold), or a handle from
/// <see cref="Ui.Find(EntityId, string)"/> / <see cref="Ui.Instantiate"/> for elements whose names repeat (list items).
/// </summary>
/// <param name="Value">The hash or handle; 0 = the document's root.</param>
public readonly record struct UiId(uint Value)
{
    /// <summary>The document's root element.</summary>
    public static UiId Root => default;

    /// <summary>The id of an element by its name (the same hash the engine uses).</summary>
    /// <param name="name">The element's name in the document.</param>
    public static UiId Of(string name)
    {
        if (string.IsNullOrEmpty(name)) return default;
        uint h = 2166136261u;
        foreach (byte b in System.Text.Encoding.UTF8.GetBytes(name)) h = (h ^ b) * 16777619u;
        return new UiId(h);
    }

    /// <summary>"#1a2b3c4d".</summary>
    public override string ToString() => "#" + Value.ToString("x8");
}

/// <summary>
/// A button of a UI document was clicked (or activated with Enter / the gamepad). Handle it like any
/// event: <c>[Handler] void OnClick(in UiClicked e)</c>, and compare <see cref="Element"/> with the
/// generated constants.
/// </summary>
/// <example>
/// <code>
/// [Handler]
/// void OnClick(in UiClicked e)
/// {
///     if (e.Element == UiDocuments.MainMenu.Play) StartMatch();
///     else if (e.Element == UiDocuments.Shop.Buy) Buy(itemId: e.Tag);   // Ui.SetTag on the list item
/// }
/// </code>
/// </example>
[Event("MultiEngine.UiClicked")]
public partial struct UiClicked : IEvent
{
    /// <summary>The document's .meui.</summary>
    public AssetRef Asset;
    /// <summary><see cref="Ui.SetTag"/> of the element or its nearest ancestor (list items: your data's id).</summary>
    public long Tag;
    /// <summary>The entity with the <see cref="UiDocument"/>.</summary>
    public EntityId Document;
    /// <summary>The element (a name hash, or a handle when the name repeats).</summary>
    public UiId Element;
    /// <summary>The element's name.</summary>
    public FixedString64 Name;
}

/// <summary>A toggle, slider, dropdown or text field of a UI document changed (by the player).</summary>
[Event("MultiEngine.UiValueChanged")]
public partial struct UiValueChanged : IEvent
{
    /// <summary>The document's .meui.</summary>
    public AssetRef Asset;
    /// <summary><see cref="Ui.SetTag"/> of the element or its nearest ancestor.</summary>
    public long Tag;
    /// <summary>The entity with the <see cref="UiDocument"/>.</summary>
    public EntityId Document;
    /// <summary>The element.</summary>
    public UiId Element;
    /// <summary>Slider: its value; toggle: 0 / 1; dropdown: the option's index; text field: its length (<see cref="Ui.GetText"/>).</summary>
    public float Value;
    /// <summary>Dropdown: the option's index; toggle: 0 / 1.</summary>
    public int Index;
    /// <summary>The element's name.</summary>
    public FixedString64 Name;
}

/// <summary>A link in a rich text element (<c>&lt;link=quest42&gt;the bridge&lt;/link&gt;</c>) was clicked: quest log entries,
/// player names in chat, words with an explanation.</summary>
/// <example>
/// <code>
/// [Handler]
/// void OnLink(in UiLinkClicked e)
/// {
///     string link = e.Link;   // "quest42"
///     if (link.StartsWith("quest")) OpenQuest(int.Parse(link[5..]));
/// }
/// </code>
/// </example>
[Event("MultiEngine.UiLinkClicked")]
public partial struct UiLinkClicked : IEvent
{
    /// <summary>The document's .meui.</summary>
    public AssetRef Asset;
    /// <summary><see cref="Ui.SetTag"/> of the element or its nearest ancestor.</summary>
    public long Tag;
    /// <summary>The entity with the <see cref="UiDocument"/>.</summary>
    public EntityId Document;
    /// <summary>The text element.</summary>
    public UiId Element;
    /// <summary>The element's name.</summary>
    public FixedString64 Name;
    /// <summary>The link's id: what follows <c>link=</c>.</summary>
    public FixedString64 Link;
}

/// <summary>Enter was pressed in a text field (a chat line, a name).</summary>
[Event("MultiEngine.UiSubmitted")]
public partial struct UiSubmitted : IEvent
{
    /// <summary>The document's .meui.</summary>
    public AssetRef Asset;
    /// <summary><see cref="Ui.SetTag"/> of the element or its nearest ancestor.</summary>
    public long Tag;
    /// <summary>The entity with the <see cref="UiDocument"/>.</summary>
    public EntityId Document;
    /// <summary>The text field.</summary>
    public UiId Element;
    /// <summary>The element's name.</summary>
    public FixedString64 Name;
    /// <summary>The first 63 bytes of the text (<see cref="Ui.GetText"/> has all of it).</summary>
    public FixedString64 Text;
}

/// <summary>Escape / gamepad East in a document with navigation or cancel actions: back, close a menu.</summary>
[Event("MultiEngine.UiCanceled")]
public partial struct UiCanceled : IEvent
{
    /// <summary>The document's .meui.</summary>
    public AssetRef Asset;
    /// <summary>The entity with the <see cref="UiDocument"/>.</summary>
    public EntityId Document;
    /// <summary>The focused element (<see cref="UiId.Root"/>: none).</summary>
    public UiId Element;
}

/// <summary>The mouse buttons of <see cref="UiPointerPressed"/> and <see cref="UiPointerReleased"/> (<c>Button</c>).</summary>
public static class UiPointerButton
{
    /// <summary>The left button.</summary>
    public const int Left = 0;
    /// <summary>The right button.</summary>
    public const int Right = 1;
    /// <summary>The middle button (the wheel).</summary>
    public const int Middle = 2;
}

/// <summary>
/// The pointer came over an element of a UI document: any element that takes the pointer (a control, a panel with a
/// background, an image), not only buttons. For tooltips, highlights and drop targets; <see cref="UiPointerExited"/>
/// follows when it leaves.
/// </summary>
/// <example>
/// <code>
/// [Handler] void OnEnter(in UiPointerEntered e) { if (e.Document == inventory) ShowTooltip(slot: e.Tag); }
/// [Handler] void OnExit(in UiPointerExited e) { if (e.Document == inventory) HideTooltip(); }
/// </code>
/// </example>
[Event("MultiEngine.UiPointerEntered")]
public partial struct UiPointerEntered : IEvent
{
    /// <summary>The document's .meui.</summary>
    public AssetRef Asset;
    /// <summary><see cref="Ui.SetTag"/> of the element or its nearest ancestor.</summary>
    public long Tag;
    /// <summary>The entity with the <see cref="UiDocument"/>.</summary>
    public EntityId Document;
    /// <summary>The element.</summary>
    public UiId Element;
}

/// <summary>The pointer left an element of a UI document (see <see cref="UiPointerEntered"/>).</summary>
[Event("MultiEngine.UiPointerExited")]
public partial struct UiPointerExited : IEvent
{
    /// <summary>The document's .meui.</summary>
    public AssetRef Asset;
    /// <summary><see cref="Ui.SetTag"/> of the element or its nearest ancestor.</summary>
    public long Tag;
    /// <summary>The entity with the <see cref="UiDocument"/>.</summary>
    public EntityId Document;
    /// <summary>The element.</summary>
    public UiId Element;
}

/// <summary>
/// A mouse button went down on an element of a UI document (any element that takes the pointer): the start of a drag,
/// a context menu on the right button. <see cref="UiPointerReleased"/> follows when the button goes up.
/// </summary>
[Event("MultiEngine.UiPointerPressed")]
public partial struct UiPointerPressed : IEvent
{
    /// <summary>The document's .meui.</summary>
    public AssetRef Asset;
    /// <summary><see cref="Ui.SetTag"/> of the element or its nearest ancestor.</summary>
    public long Tag;
    /// <summary>The entity with the <see cref="UiDocument"/>.</summary>
    public EntityId Document;
    /// <summary>The element.</summary>
    public UiId Element;
    /// <summary>The button (<see cref="UiPointerButton"/>).</summary>
    public int Button;
    /// <summary>The pointer in document units (as <see cref="Ui.GetRect"/>).</summary>
    public float X;
    /// <summary>The pointer in document units.</summary>
    public float Y;
}

/// <summary>
/// A mouse button went up over a UI document, or after it went down on it: the end of a drag. A document sends it
/// when the pointer is over one of its elements (<see cref="Over"/>: a drop there) and when the press began on it
/// (<see cref="Began"/>), also if the pointer is somewhere else by now (a drop outside the window).
/// </summary>
/// <example>
/// <code>
/// [Handler]
/// void OnRelease(in UiPointerReleased e)
/// {
///     if (e.Button != UiPointerButton.Left || !e.Began) return;
///     if (e.Over) Net.Send(new MoveItem(from: (int)e.PressedTag, to: (int)e.Tag));   // dropped on another slot
///     else Net.Send(new DropItem((int)e.PressedTag));                                // dropped outside the window
/// }
/// </code>
/// </example>
[Event("MultiEngine.UiPointerReleased")]
public partial struct UiPointerReleased : IEvent
{
    /// <summary>The document's .meui.</summary>
    public AssetRef Asset;
    /// <summary><see cref="Ui.SetTag"/> of <see cref="Element"/> or its nearest ancestor (with <see cref="Over"/>).</summary>
    public long Tag;
    /// <summary><see cref="Ui.SetTag"/> of <see cref="PressedElement"/> or its nearest ancestor (with <see cref="Began"/>).</summary>
    public long PressedTag;
    /// <summary>The entity with the <see cref="UiDocument"/>.</summary>
    public EntityId Document;
    /// <summary>The element under the pointer (with <see cref="Over"/>).</summary>
    public UiId Element;
    /// <summary>The element the button went down on (with <see cref="Began"/>).</summary>
    public UiId PressedElement;
    /// <summary>The button (<see cref="UiPointerButton"/>).</summary>
    public int Button;
    /// <summary>The pointer in document units.</summary>
    public float X;
    /// <summary>The pointer in document units.</summary>
    public float Y;
    /// <summary>The pointer is over <see cref="Element"/>; false: over nothing of this document.</summary>
    public bool Over;
    /// <summary>The button went down on <see cref="PressedElement"/> of this document.</summary>
    public bool Began;
}
