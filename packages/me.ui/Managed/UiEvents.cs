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
