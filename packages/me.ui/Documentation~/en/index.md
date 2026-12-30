# UI

The game's interface: menus, HUDs, inventories, dialogs, name plates over characters. It does not lay pages out like a web browser (HTML / CSS with a cascade). Elements hang on **anchors** on their parent, simple **containers** (row, column, grid, wrap) place things side by side where needed, styles are **classes without a selector cascade** plus named **color tokens**, and the UI talks to the game through the engine's **EventBus** and **bindings** to components.

| Where | What happens |
|---|---|
| editor | the **UI Builder** window (Window → UI → UI Builder): hierarchy, a canvas at any resolution (presets, or drag the frame's corner), move / resize with the mouse, anchor markers, an inspector for everything; a document preview in the inspector; the Game view shows UI in edit mode too |
| client | a `UiSystem` in every client world: before game code it takes clicks, typing and navigation (the game no longer sees them), after game code it updates bindings and reactions; drawn over the scene |
| server | nothing: UI is client-side, like cameras. UI entities are `ClientOnly` |

## Files

| File | What it is |
|---|---|
| `Assets/UI/*.meui` | a **UI document**: a tree of elements with layout, style, content, bindings, events and reactions; also a template (a list row, an item card) |
| `Assets/UI/*.meuss` | a **style sheet**: color tokens and classes shared by documents (the game's theme) |
| `Assets/Fonts/*.ttf`, `*.otf` | fonts (the style's *Font*) |

They are JSON with keys in a fixed order and only what differs from the defaults, so they diff well in git. Create them from the *Create* menu (Project window): **UI Document**, **UI Style Sheet** (with a starter theme). Double-click opens the UI Builder.

## Elements

`Panel` (a box: background, border, shadow, children), `Text`, `Image` (stretched, *Fit*, *Fill* or **9-slice**), `Button`, `Toggle`, `Slider`, `ProgressBar`, `InputField` (one line or *Multi-line*, password, length limit, Tab moves on), `ScrollView` (mouse wheel, scrollbar), `Dropdown`, `Template` (another document used as a widget), `Spacer` (empty room in rows and columns), `Chart` (values over time, see *Charts*), `ListView` (a long list that makes rows only for what is in view, see *Long lists*) and `Joystick` (a stick for a touch screen, see *Touch controls*).

Every element has a **name**: code, actions and bindings (`#Volume.value`) find it by it. Keep names unique in a document (the UI Builder warns about repeats).

Keys in an `InputField`:

| Keys | What they do |
|---|---|
| ← / →, Home / End | move the caret (with a selection, ← / → go to its edge) |
| Shift + ← / → / Home / End | select |
| Ctrl + ← / → | jump a word (with Shift: select words) |
| Backspace / Delete | delete a character or the selection |
| Ctrl + Backspace / Delete | delete a word |
| Ctrl + A | select all |
| Ctrl + C / X / V | copy / cut / paste (the system clipboard; line breaks and tabs paste as spaces) |
| Enter / Escape / Tab | submit / leave the field / next control |
| ↑ / ↓, Page Up / Page Down | *Multi-line*: the line above / below (keeping the column), a page |
| Enter, Ctrl + Enter | *Multi-line*: a new line, submit |
| click, double-click, drag | place the caret (Shift: select to it), select a word, select |

Typing or pasting replaces the selection, and `maxLength` counts it as free room. A *Multi-line* field wraps its text, keeps pasted line breaks, Home / End go to the line's start / end (with Ctrl: the text's) and the mouse wheel scrolls it. A password field is never copied or cut, and Ctrl + ← / → go to its start / end. AltGr (Ctrl + Alt, e.g. Polish ą, ę) types characters and is never a shortcut.

## Layout and resizing

- **Anchors** (*Anchor min / max*) say where an element hangs on its parent (0..1 of its inner rect). With min = max on an axis the element keeps its size and a *Position* from the anchor point (*Pivot* is the element's own point that sits there); with min ≠ max it stretches and *Margin* insets it. The inspector has a 4 × 4 grid of presets (left / center / right / stretch × top / middle / bottom / stretch; Shift also sets the position).
- **Containers** place children: *Row*, *Column* (with *Gap*, *Align* across and *Justify* along), *Grid* (columns, fixed or fitted cells), *Wrap* (into the next line when full). A child can *Grow* (share of the free room), *Align self* or *Ignore layout* (back on anchors).
- **Auto** fits the width or height to the content: text (with wrapping), image, children. *Min / max size* and *Aspect ratio* (1 = square) limit it.
- **Scaling** (Document → *Scaling*): a document is designed at a reference resolution (1920 × 1080 by default) and scales to other screens (*Match*: 0 follows the width, 1 the height, 0.5 a log average). *Constant size* keeps a fixed size in points.

The quickest check is the UI Builder: drag the canvas frame's corner, or pick a preset (4K, 21:9, phone, portrait); the layout follows immediately.

## Styles

An element shows the first value found for every property, in this order: its **own** (inline) style, its **classes** (the later one wins; a document's classes win over the style sheets'), a class named like its **type** (`Button` styles every button), the type's built-in style.

Properties: background, border color and width, corner radius, opacity (children inherit it), text color, font, size, horizontal and vertical alignment, wrapping, an image with its mode and 9-slice borders, image tint, fill color (sliders, bars, toggles), handle color, a shadow (color, size, offset), **translate** and **scale** (how the element is drawn moved and scaled around its center; its layout and its neighbours stay put), *line spacing*, *bold* and *italic* fonts for rich text, and a **transition** time (colors, opacity, translate and scale blend when the state changes).

**States** layer on top: *hover*, *pressed*, *focused*, *disabled*, *selected* (a checked toggle, an open dropdown). A color can be a **token** (`$accent`): changing the token in the style sheet changes the theme of the whole game.

## Rich text

*Rich text* (Text, Button, Toggle) reads tags in the text:

| Tag | What it does |
|---|---|
| `<b>`, `<i>`, `<u>`, `<s>` | bold, italic, underlined, struck through (the style's *Bold font* / *Italic font*; without them a faux bold and slant) |
| `<color=#ff4040>`, `<color=$accent>` | a color or a token |
| `<size=32>`, `<size=150%>` | a size in units or of the element's size; lines line up on the baseline |
| `<icon=gold>` | an image from the document's or style sheet's *Icons* (gamepad buttons, currencies) sized to the text |
| `<link=quest42>...</link>` | a clickable part: hovered it brightens, a click sends `UiLinkClicked` with `Link = "quest42"` |

Close a tag with `</b>`, `</color>` ...; `<<` writes a `<`. Values bindings put into a rich text are escaped (a player named `<b>Bob` shows as written); for texts from code use `Ui.EscapeRichText`.

## Localization

Texts are translated by **keys**: a text that starts with `@` (`@menu.play`) is looked up in string tables, `Assets/Localization/<code>.json`:

```json
{ "code": "pl", "name": "Polski", "englishName": "Polish",
  "strings": { "menu.play": "Graj", "hud.hp": "PŻ {Health.current}", "shop.price": "Cena: {$price}" } }
```

- Keys work in texts, dropdown options, placeholders, `setText` actions and `Ui.SetText` (`"@shop.title"`), and inside bindings: `"{@menu.play}: {$n}"`, `"{$won ? @end.win : @end.lose}"`. A translated string may hold bindings of its own (`{Health.current}`). `@@` writes a text that starts with `@`.
- The language: the player's system language at the start (`pl-PL` uses `pl`, then the fallback), `Loc.Language = "de"` from code; a key missing in a language comes from `en` (or the first table), a key missing everywhere shows as the key. Every text follows when the language changes (at once) or a table file changes (within a second).
- From C#: `Loc.Get("shop.price", ("price", 30))`, `Loc.Has`, `Loc.Languages` (for a language menu), `Loc.Version` (changes with the language).
- The UI Builder's toolbar picks the language the canvas shows.

## Animations

An **animation** is a named set of keyframes of an element's look: *opacity* (multiplies), *translate* (added), *scale* (multiplies) and colors (*background*, *text color*, *tint*, *border*, *fill*, replacing the style's). It has a *duration*, *delay*, *easing* (linear, slow start / end, pull back, overshoot, bounce, spring), *repeat* (0 = forever), *alternate* (every other time backwards) and *hold* (keep the last key when it ends; otherwise the element looks as before). The style itself is never changed.

- Documents and style sheets define them (Document → *Animations*, edited on a timeline: see [UI Builder](#ui-builder)); a document's win over the style sheets', and these over the built-in ones: `fadeIn`, `fadeOut`, `popIn`, `popOut`, `slideInUp` / `Down` / `Left` / `Right`, `slideOutUp` / `Down` / `Left` / `Right`, `pulse`, `shake`, `blink`.
- An element's **show animation** plays when it appears (and when its document opens); its **hide animation** plays before it hides: meanwhile it is drawn but takes no input and code sees it hidden. A document closed by a `close` action or `Ui.Hide` waits for its root's hide animation.
- Actions `play` / `stop` (*Events*), and from C#: `Ui.Play(doc, element, "shake")`, `Ui.Stop`, `Ui.IsPlaying`, and `Ui.Tween` for one value from code (`Ui.Tween(doc, gold, UiTweenProperty.Scale, new(1.4f, 1.4f, 0, 0), new(1, 1, 0, 0), 0.3f, UiEasing.OutBack)`).

What an animation moves or scales is hit-tested where it is drawn.

## Masks

An element's **mask** shows it and its children only inside a shape (*Layout* → *Mask* in the UI Builder, under *Clip children*):

- *Rounded corners*: the element's own rectangle with its style's corner radius (round portraits with a radius of half the size).
- *Ellipse*: the ellipse inside the element (minimaps, round buttons).
- *Polygon*: points in 0..1 of the element from its top-left corner, convex or not, but its edges must not cross. *Preset...* starts from a triangle, diamond, pentagon, hexagon, octagon, star or arrow; the canvas outlines the selected element's mask.
- *Image*: a texture (or render texture). The element shows as much as the picture is opaque there: brush strokes, torn paper, a vignette. *Use brightness* takes black and white instead, for pictures without transparency, *Invert* shows the element where the picture is not, and *Image mode* stretches, fits or fills.

**Soft edge** (`feather`) fades a shape out over that many document units, inwards from its outline; 0 is a sharp edge.

In a `.meui`: `"mask": "ellipse"` or `"mask": {"shape": "polygon", "points": [[0.5, 0], [1, 1], [0, 1]]}`, with a soft edge `{"shape": "ellipse", "feather": 24}`, and `{"shape": "image", "image": "<texture id>", "imageMode": "fit", "luminance": true, "invert": true}`.

Clicks outside the shape go to what is below it: a soft edge takes clicks up to its outline, an image mask in the element's whole rectangle. Masks work inside other masks, scroll views and animations.

Sharp shapes cost only the CPU time to cut triangles. A soft or image mask is drawn as a picture of its own first, so its cost grows with its size on the screen: fine for dozens of portraits, worth a thought for many full-screen ones.

## Long lists (ListView)

A `ListView` shows any number of items while it makes rows only for what is in view (a screenful plus one): scrolling gives the same rows other items, so a list of 10 000 costs what one of 10 does. Its first child is the **row template** (or *Row document*: another `.meui`); every row is *Row height* high, *Gap* apart, and *Columns* > 1 makes a grid of slots (inventories).

Game code gives the items; the row's bindings read them as `item.<field>`, plus `item.index` and `item.selected`:

```csharp
Ui.SetListCount(_shop, UiDocuments.Shop.Items, offers.Count);
for (int i = 0; i < offers.Count; i++)
    Ui.SetListItem(_shop, UiDocuments.Shop.Items, i, ("name", offers[i].Name), ("price", offers[i].Price));
```

A press on a row selects its item: the list's value is the index (`UiValueChanged`, `Ui.GetValue`, `-1` = none) and the row gets the *selected* state. A button in a row sends `UiClicked` with `Tag` = the item's index. `Ui.ScrollToItem` brings an item into view. Rows are reused, so keep a row's look in bindings (`classIf`, `item.X`), not in classes added from code.

## Connected to the game (ECS)

**Game → UI: bindings**, expressions evaluated every frame:

```
Text:        HP {Health.current} / {Health.max}         ({x:%} percent, {x:1} one decimal, {x:t} time m:ss)
Value:       Health.current / Health.max                (slider, progress bar, dropdown)
Visible:     $inventoryOpen
Enabled:     $gold >= 100
Class while: danger  ←  Health.current < 20
```

`Component.field` reads a component of the document's **source entity**: the document itself, the local player (*Bind to the local player*) or any entity (`UiDocument.source`, `Ui.Open(..., source: e)`). The component can be short (`Health` for `Game.Health`), field names ignore case, `Transform.position.y` reads a vector's axis. `$name` is a document variable (`Ui.SetVar`, the *Set variable* action), `#Element.value | checked | text | visible` another element. `+ - * / %`, comparisons, `&& || !`, `?:` and `min max clamp round floor ceil abs lerp upper lower len` work.

**UI → game: events on the EventBus.** Every button click, change of a toggle, slider, dropdown or text field, Enter in a text field and cancel (Escape / gamepad East) is an event of the client's world. Handle them like any event:

```csharp
[Handler]
void OnClick(in UiClicked e)
{
    if (e.Element == UiDocuments.MainMenu.Play) StartMatch();
    if (e.Element == UiDocuments.Shop.Buy) Buy(e.Tag);       // Tag: Ui.SetTag on the list row
}

[Handler] void OnVolume(in UiValueChanged e) { if (e.Element == UiDocuments.Settings.Volume) SetVolume(e.Value); }
[Handler] void OnChat(in UiSubmitted e) => Net.Send(new Say(Ui.GetText(e.Document, e.Element)));
```

Plus **actions** set in the UI Builder (*Events*): *Send event* emits any event of the game (`Game.StartMatch`) with fields (`$value`, `$tag`, `$document`, `$source`, `=expression`), *Show / Hide / Show-hide*, *Add / Remove / Toggle / Flash class*, *Set text*, *Set variable*, *Focus*, *Close document*. Many menus need no code at all.

**Reactions** (*Reactions*) go the other way: "when `Game.DamageTaken` comes with `Entity = $source`, flash class `hit`". The event's fields are `{event.Amount}` in actions.

**Input.** The UI gets the input before game code: a click on a button never shoots in the game, typing in a text field does not walk the character, and a *Modal* document (a pause menu) takes all input from the game. `Ui.PointerOverUi` and `Ui.Typing` tell game code. In a document with **navigation** on, gamepad and arrow keys move the focus between controls (the nearest one that way, or the ones set in *Navigation*), Enter / South presses, Escape / East cancels; sliders take left / right, dropdowns up / down.

## Touch controls

A `Joystick`, and a `Button` with an **Input action**, play an action of the project (*Project Settings → Input*) while a finger holds them. Game code reads `Input.Action("Move").Vector` and `Input.Action("Jump").Triggered` as with a keyboard or gamepad and needs no changes; holds, taps and *Network* actions work too.

- **Joystick**: *Input action* is a `Vector2` action (`Player/Move`). *Base* says where the stick is: **Fixed** (in the middle of the element), **Where the finger lands** (make the element a large area, such as the left half of the screen, and set a *Base size*), or **Follows the finger** (the base also moves along when the thumb goes past its edge). *Dead zone* is the part of the way that does nothing, *Handle size* a part of the base. Its style: *Background* and *Border* (or an *Image*) for the base, *Handle color* for the handle, *Pressed* for while it is held.
- **Button**: *Input action* is held while the button is. For an `Axis` or `Vector2` action *Action value* is what it gets, so four buttons make a d-pad ((0, 1) is up); buttons of one action pressed together add up. *On click* still works.

Any number of fingers hold controls at once, each its own. A finger stays with what it first touched: one on a control or other UI never reaches the game, and the others are the game's `Input.Touches`. The first of those is the primary touch, so a `Touch/Delta` binding on `Look` turns the camera with one thumb while the other is on the stick. Ordinary buttons work with any finger, not only the first. The mouse plays the controls as well, for trying them out.

The *Only for touch* flag (`UiFlags.TouchOnly`) shows a document only while the player uses the touch screen (`Input.LastDevice`). In a split screen the document's **player** says whom its controls play. Open the document under the menus (a lower *Order*): a *Modal* menu above it takes the controls away too. The **Touch Controls** sample has a stick and two buttons ready to copy.

## Game code

A source generator writes the **`UiDocuments`** class: for every `.meui` a class with its `Asset` and constants for every named element (in Game.Client, refreshed when scripts build), so a renamed element is a compile error, not a silent bug.

```csharp
public sealed class HudSystem : ClientSystem
{
    EntityId _hud;

    public override void OnStart() =>
        _hud = Ui.Open(UiDocuments.Hud.Asset, flags: UiFlags.SourcePlayer | UiFlags.PassThrough);

    void ShowInventory(Item[] items)
    {
        Ui.ClearChildren(_hud, UiDocuments.Hud.Items);
        foreach (var item in items)
        {
            UiId row = Ui.Instantiate(_hud, UiDocuments.ItemRow.Asset, UiDocuments.Hud.Items);
            Ui.SetText(_hud, Ui.Find(_hud, row, "Name"), item.Name);
            Ui.SetImage(_hud, Ui.Find(_hud, row, "Icon"), item.Icon);
            Ui.SetTag(_hud, row, item.Id);
        }
    }
}
```

Also: `Ui.Close`, `Show` / `Hide` / `IsShown` (a whole document), `Play` / `Stop` / `IsPlaying` / `Tween` (animations), `SetListCount` / `SetListItem` / `ScrollToItem` (ListView), `EscapeRichText`, `SetVisible`, `SetEnabled`, `SetValue` / `GetValue`, `SetChecked`, `AddClass` / `RemoveClass` / `ToggleClass` / `Flash`, `Focus`, `SetOptions` (dropdowns), `SetVar`, `Destroy`, `Children`, `GetRect`, `Ui.Attach(entity, document)` (a panel at an entity in the 3D world).

### The pointer: tooltips, drag and drop, context menus

Every element that takes the pointer (a control, a panel with a background, an image; not one with *Ignore pointer*) reports what the pointer does to it, as events game code handles like `UiClicked`:

| Event | When | Fields |
|---|---|---|
| `UiPointerEntered` / `UiPointerExited` | the pointer came over the element / left it | `Document`, `Element`, `Tag` |
| `UiPointerPressed` | a mouse button went down on it | + `Button` (`UiPointerButton.Left` / `Right` / `Middle`), `X`, `Y` (document units) |
| `UiPointerReleased` | a button went up over the document (`Over`: on `Element`), or after it went down on it (`Began`: on `PressedElement`, `PressedTag`), wherever the pointer is by then | + `Button`, `X`, `Y` |

`Tag` is `Ui.SetTag` of the element or its nearest ancestor, so a slot's data comes with the event. Code places elements itself with `Ui.SetPosition` and `Ui.SetSize` (elements placed by their anchors: the parent's container is *None*, or *Ignore layout*); `Ui.TryGetPointer` gives the pointer in the document's units and `Ui.ElementAt` the element at a point.

```csharp
// a slot inventory: drag an item from slot to slot, drop it outside to throw it away
[Handler]
void OnPress(in UiPointerPressed e)
{
    if (e.Document != _bag || e.Button != UiPointerButton.Left) return;
    Ui.SetImage(_bag, UiDocuments.Bag.Drag, IconOf(slot: e.Tag));   // "Drag": anchor and pivot top left, ignores the pointer
    Ui.SetVisible(_bag, UiDocuments.Bag.Drag, true);
}

public override void OnTick(float dt)
{
    if (Ui.TryGetPointer(_bag, out float x, out float y)) Ui.SetPosition(_bag, UiDocuments.Bag.Drag, x - 32, y - 32);
}

[Handler]
void OnRelease(in UiPointerReleased e)
{
    if (e.Document != _bag || e.Button != UiPointerButton.Left || !e.Began) return;
    Ui.SetVisible(_bag, UiDocuments.Bag.Drag, false);
    if (e.Over) Net.Send(new MoveItem((int)e.PressedTag, (int)e.Tag));
    else Net.Send(new DropItem((int)e.PressedTag));
}
```

A click still arrives as `UiClicked` (a press and a release on the same button element). The right and middle buttons only make these events; over the UI the game does not see their presses either.

## Charts

A `Chart` element draws values over time: **Line**, **Area**, **Bars** (one bar per value, e.g. every frame's time), **Stacked bars** (parts of a whole: CPU and waiting), **Histogram** (how often each range of values occurs) and **Sparkline** (a small line without axes, next to a text). It has anchors, containers and classes like every element and resizes with its parent.

- **Series** (up to 8): a name (legend, code) and a **source**: the name of a performance statistic or metric (`Frame time`, `FPS`, `CPU main thread`, `Ping`, `C# heap`, or a metric a package or the game registered, see `Performance` in the scripting manual). A bound series fills itself every frame, no code needed; the UI Builder lists the names. Without a source, code fills it.
- **Range**: *Automatic* (the visible values), *Fixed* (Min .. Max), *Automatic, at least* (automatic, but the top at least Max: a frame-time chart that always shows 33.3 ms).
- **Thresholds**: dashed lines at values (16.7 ms = 60 FPS, 33.3 ms = 30 FPS) with labels; with **Color by threshold** bars and lines take the color of the highest threshold they pass.
- **Window** (values shown; the newest on the right, older ones slide left), *Bins* (histogram), *Grid*, *Axis labels*, *Legend* (names and newest values), *Value under the pointer*, *Unit*, *Line width*.
- **Style**: the element's background, `borderColor` (the grid), `color` and `fontSize` (labels), `fillColor` (the first series). Color tokens `chart1` .. `chart6` (the series palette) and `chartGood` / `chartWarn` / `chartBad` (by threshold) make a theme in a `.meuss`; a series or a threshold can have its own color or token.

In the UI Builder a chart shows sample values in series that code fills, and the editor's own statistics in bound ones.

From code (no allocations when updating every frame):

```csharp
var chart = Ui.Chart(_hud, UiDocuments.Hud.Economy);
var gold = chart.Series("Gold");             // a series of the document, or a new one
gold.Push(player.Gold);                      // the newest value
chart.Series("Prices").SetData(prices);      // a whole array (ReadOnlySpan<float>)
chart.SetWindow(600);                        // how many values are shown
```

Charts are drawn with the rest of the UI into the same draw list (lines, quads, text of the UI's font): no texture or pass of their own, on every renderer tier and graphics API.

## Debug HUD

`DebugHud` draws text, values, metrics and graphs in a corner of the game's view without a document, for quick checks. Call it every frame from a client system:

```csharp
DebugHud.Value("Enemies", enemies.Count);
DebugHud.Metric(ai);                                    // AI 1.2 ms  avg 1.1  p99 2.4
DebugHud.Graph("Frame", Stat.FrameTime, ChartKind.Bars, max: 33.3f, warn: 16.7f, bad: 33.3f);
DebugHud.Graph("Ping", Stat.Ping);
DebugHud.SetCorner(HudCorner.TopRight);
```

It is always there in the editor. In a game build only with **Project Settings → Player → Debug HUD in builds**, or when the client starts with `--debug-hud`; otherwise its calls do nothing (`DebugHud.Available`).

## Documents in the 3D world

*World space* draws the document above its entity (`worldOffset`, 2 m up by default): name plates, enemies' health bars, labels over NPCs. The size follows the distance (`worldScale`: meters per document unit) or stays the same (*Constant size*); beyond `maxDistance` it is hidden. Bindings read the components of that entity, so one `NamePlate.meui` with `{Name.text}` and `{Health.current}` serves every enemy.

## Documents in render textures

A `UiDocument` with a **Target Texture** (a `.rendertexture`) draws into that texture instead of the screen: monitors, terminals, control panels and signs in the world. The document is laid out at the texture's size in pixels (its scaling applies as on a screen of that size), drawn before the cameras, and any material can show the texture.

The mouse and fingers reach it on **every mesh whose material shows the texture**: a plane, a curved monitor, one part of an imported model, a tablet in a character's hands (skinned meshes in their current pose). The place of the texture that is seen under the pointer is the point of the document, so buttons, sliders and text fields work like on the screen. Nothing needs to be set up, the `UiDocument` can be on any entity, and several meshes may show the same document. With split screen the pointer works in every player's part. *Mouse passes through* and *Modal* apply as on the screen.

- The pointer follows the material. A Shader Graph that scrolls, tiles, turns, bends or otherwise changes the UVs of the texture (nodes, Custom Function code, values of the entity's `MaterialValues`) moves what is pressed along with the picture. A texture that repeats is the document in every copy; past the edge of a clamped one there is nothing to press. When a material reads the texture several times (color fringes), the first read counts. Two things are not followed: a distortion that comes from another texture's picture, and vertices moved by the graph.
- Several entities can share one material and show different documents: put the render texture into each entity's `MaterialValues`.
- **What the player sees is what they press.** When screens overlap, the nearest one takes the pointer. A wall, a character, terrain, a tree of the vegetation package or any other solid model in front of a screen takes it too, and so do buttons and panels over the screen. Glass and other transparent materials let it through, and so do grass, `Foliage`, particles and water. Two switches change that: *Pointer passes through* on a `Model` (`Model.FlagPointerPasses`) for what is always in front of the camera, such as the player's own hands or weapon, and *Reached through objects* on the document (`UiFlags.ThroughObjects`). How far a player can reach is up to the game: check the distance and switch the document's root panel off (`Ui.SetEnabled(doc, root, false)`).
- **A press stays with its screen until it is lifted.** Dragged past the screen's edge, or while something walks through the picture, a slider still follows and reaches its end, and a stick keeps its direction. Lifted outside the screen it is no click.
- A material shows a texture when one of its texture properties has it. If no `Model` does (a decal, a texture set by an effect), the pointer uses the rectangle the built-in Plane would cover on the document's entity.

**On a touch screen** in-game screens work like the UI over the screen: buttons, sliders and text fields take a finger, and sticks and buttons with an [action](#touch-controls) play it. Every document has a pointer of its own, so one finger can hold a slider on one screen while another presses a button on the next, or two players use their halves of a split screen. A finger that comes down on an object in front of a screen is the game's.

**Drawing less often.** *Render Interval* (`UiDocument.RenderInterval`) says how often the document draws into its texture: 1, the default, is every frame, 4 every fourth, 0 only when game code asks. The texture keeps its last picture in between, and documents with the same interval take turns.

```csharp
ref var sign = ref World.Get<UiDocument>(board);
sign.RenderInterval = 0;      // a departure board: drawn once...
sign.RequestRender();         // ...and again when its text changed
```

While the pointer or the keyboard is on a document it draws every frame, so hovering, dragging and typing stay smooth. It also draws at once when it is first shown, reloaded, or its texture's size changes. Bindings, animations and events run every frame either way; only the drawing waits.

## Split screen

With several local players at one screen, each player's camera has a part of it (`Camera.SetViewport`). A document with a **camera** (`UiDocument.Camera`, *Screen Part Of* in the inspector) is laid out in that camera's part as if the part were the whole screen (anchors, scaling), so one `Hud.meui` serves every player; a world-space document with a camera is seen through that camera only. Without a camera a screen-space document covers the whole screen (a shared pause menu), and world-space documents (name plates) are seen through every player's camera. A document whose camera does not draw this frame (a player who has not joined) is not shown.

A document's **player** (`UiDocument.Player`, *Local Player*) gives its menu navigation to that local player's gamepad (gamepad slot `Player`, see `Input.Player(i)`; player 0 also navigates with the keyboard). -1, the default, takes every gamepad and the keyboard. Each player's menu moves on its own: player 2 pressing down does not move player 1's focus, and a press a menu used does not reach that player's game actions.

```csharp
// each player's HUD in their half of the screen, navigated by their gamepad
Ui.ForPlayer(Ui.Open(UiDocuments.Hud.Asset, flags: UiFlags.SourcePlayer | UiFlags.PassThrough), player, playerCamera);
```

## UI Builder

- **Toolbar**: save (Ctrl+S; a saved file reloads everywhere at once, also in a running play mode), undo / redo (Ctrl+Z / Ctrl+Y), resolution (presets, custom), *Fit* / *100%*, **Try it** (the preview takes clicks, typing and the wheel like the game does, without events), element outlines, *Add to scene* (an entity with `UiDocument` and `ClientOnly`), *Document* (settings of the whole document), the language `@key` texts show in (when the project has string tables).
- **Hierarchy**: add (the *Add* button or right-click), drag to reorder and reparent, right-click: duplicate (Ctrl+D), wrap in a group, move, copy / paste as JSON, delete (Delete).
- **Canvas**: click selects, dragging moves (Ctrl: steps of 8, arrows: 1, Shift: 10), handles resize (margins when stretched), yellow triangles show the anchors; the wheel zooms, the middle button pans, the frame's corner changes the resolution.
- **Inspector**: *Content*, *Layout* (anchor presets, clipping, masks with soft edges and pictures), *Style* (state tabs; checked properties are the element's own, the others show the inherited value), *Bindings* (syntax errors shown), *Events*, *Reactions*, *Navigation*. The document's settings: scaling, style sheets, tokens, animations, rich text icons, classes, variables, navigation and cancel actions.
- **Animations** (Document → *Animations*): a timeline with one lane per animated property. Drag key diamonds in time, drag in the ruler to scrub, play / pause / stop on the selected element; *+ key* adds a key at the playhead with what the animation shows there, *+ property* adds a lane, double-click a lane adds a key, right-click a key duplicates or deletes it or removes one property from it. The selected key's values are edited under the timeline; *Delete* removes it.
- A `.meuss` opens in the same window: tokens and classes, previewed on sample controls.

The `UiDocument` component in the inspector has its flags as checkboxes (*Not shown*, *World space*, *Constant size*, *Bind to the local player*, *Mouse passes through*, *Only for touch*, *Reached through objects*, *Modal*) and *Open in UI Builder*; *Target Texture* picks a render texture to draw into, *Render Interval* how often; Entity → UI creates a screen or a world-space plate.

## AI assistants

MCP tools: `ui_document` (read / write a whole `.meui` / `.meuss`, with the format described, normalized, with problems such as binding errors) and `ui_status` (the documents shown in the Game view: the element tree with rectangles, texts, values, focus and hover).

## Drawing

UI is drawn with Dear ImGui's draw lists over the scene image: rounded boxes, borders, soft shadows, images, and text in any font. ImGui 1.92+ bakes glyphs at the size needed, so text is sharp at every scale. The same path runs in the game client, the editor's Game view and the UI Builder, so the preview looks like the game. Soft and image masks are drawn by the renderer into a picture that the draw list shows.

## Samples

Package Manager → UI → Samples → **Main Menu and HUD**: a main menu with gamepad navigation and a settings panel (a toggle, a slider with a bound label, a dropdown, a text field), a HUD with a health bar bound to a component and a reaction to a damage event, a shared style sheet, and the C# system that opens them. After importing, build the scripts (Ctrl+R) and play (F5).

**Performance Overlay**: an overlay to copy and change. A key (the input action `Debug/PerformanceOverlay`, players can rebind it; without it F2) cycles *off → FPS → compact → full*, Shift + the key moves it to the next corner. The full view has frame-time bars colored by thresholds, where the frame goes (CPU and the waits stacked), ping, memory and the last spikes with what caused them. The charts are bound to statistics in `PerformancePanel.meui`; `PerformanceOverlaySystem.cs` only switches levels and corners and writes the text lines. The tutorial *Your own performance overlay* builds a smaller one step by step.

**Loading Screen**: the game's own [loading screen](loading-screens.md): a tip, the current step and a progress bar, chosen in Project Settings → Player → Loading screen.

**Engine Logo**: the picture *Made with Multi Engine* for dark and light backgrounds, and `EngineLogo.meui` with it in the corner. For the main menu of a game that [turns the engine's start screen off](engine-logo.md): add a *Template* element with this document to your menu, or an *Image* with one of the pictures.

**Touch Controls**: a stick that appears under the left thumb, *Jump* and *Fire* buttons for the right one, playing `Player/Move`, `Player/Jump` and `Player/Fire`, shown only on a touch screen (see *Touch controls*). *Fire* also rumbles the gamepad of a player who uses one.
