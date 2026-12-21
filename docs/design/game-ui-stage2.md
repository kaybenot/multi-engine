# Game UI, stage 2 (the me.ui package)

Design note for the second stage of the game UI (roadmap item 12): text localisation by keys, rich text, multi-line
text fields, animations, and virtualised long lists. UI rendered to textures in the world and shaped masks stay for
later (see [Open questions](#open-questions)). User documentation: the package page
(`packages/me.ui/Documentation~/en/index.md`).

## 1. Starting state

- `UiInstance` holds a document's live elements (layout, styles with state transitions, input), `UiRender` draws them
  with ImGui draw lists, `UiWorld` connects documents to a client world (bindings to components, events on the
  EventBus), the UI Builder edits `.meui` / `.meuss` files and previews them with the same `UiInstance`.
- Text was one plain string per element, measured and wrapped through `UiResources`. Text fields were single-line
  with keyboard-only caret movement. A style could blend colors on state changes, but nothing moved or played over
  time. Lists were built from code with `Ui.Instantiate`, one element tree per item.

## 2. Decisions and approaches considered

**Localisation.** Keys are written in the texts themselves (`@menu.play`) instead of a separate "key" field: a text
field in the UI Builder, `setText` actions, `Ui.SetText` and bindings all take them without new API, and `@@` escapes
the rare text that starts with `@`. String tables are one JSON file per language in `Assets/Localization`, read
through the asset system (so they reload while playing and ship in builds like any text asset). Rejected: gettext
style (English source text as the key), because a changed English text would orphan every translation. A localised
string can hold bindings (`"HP {Health.current}"`): its template is compiled once per language version and cached.

**Rich text.** A small tag language (`<b>`, `<color=…>`, `<size=…>`, `<icon=…>`, `<link=…>`), not HTML or BBCode:
tags close by name, `<<` is a literal `<`. Layout (`UiRichText`) is separate from drawing (`UiTextDraw`) so that
the logic is tested without ImGui (`ui_tests`) and the drawing on a CPU rasteriser (`chart_tests`). Bold and italic
use the style's fonts when given and otherwise a faux bold (drawn twice, offset) and a vertex shear. Values put into
a rich text by bindings are escaped, so player names cannot inject tags.

**Multi-line text fields.** The same `TextLayout` as rich text lays out a field's text (wrapped at its width), so caret
positions, selection rectangles and pointer hits come from one place. Enter inserts a line, Ctrl+Enter submits.

**Animations.** Keyframes of a small set of visual properties (opacity, translate, scale, colors), not of every
style property: these are what UI animations use, they never change layout (so playing one costs no relayout), and
they compose (opacity and scale multiply, translate adds, colors replace). Rejected: animating layout values (size,
position), which would relayout every frame, and CSS-like `@keyframes` on classes, which would mix animation state
with the style cascade. An element keeps three styles: `target` (the cascade), `shown` (blended toward the target by
transitions) and `look` (shown with the playing animations), which is what is drawn and hit-tested.

Translate and scale are applied when drawing by moving the vertices the element's subtree emitted (and its draw
commands' clip rects), so every element type, text included, transforms without its own code. While drawing a
transformed subtree the clip is the outer clip mapped back, so after the move it is where it was. Hit testing maps
the pointer through the inverse transforms from the root down.

Hide animations keep the element visible but mark it `hiding`: it takes no input and no focus, bindings and code see
it hidden (`wantsVisible`), and it hides when the animation ends. A document's `close` action and `Ui.Hide` play the
root's hide animation first (`UiWorld::Doc::closing`).

**Long lists.** `ListView` makes rows from a template (its first child, or another document) only for the rows in
view plus one, and gives them other items while scrolling. Item data is a list of fields per item set by code
(`Ui.SetListItem`); rows read it in bindings as `item.X`, so a row needs no code. Rows rebind (their bindings
evaluated) at the moment they get another item, before they are laid out, so a scrolled row never shows the old
item for a frame. Rejected: a C# callback per visible row (`OnBindRow`), which would call managed code during layout;
and recycling arbitrary children made by `Ui.Instantiate`, which cannot know their data.

## 3. Design

| Part | Where |
|---|---|
| String tables, language choice and fallback, `@key` lookups, cached localised templates | `UiLocalization.h/.cpp` |
| Rich text layout (runs, lines, links, icons, caret positions) | `UiRichText.h/.cpp` |
| Drawing a `TextLayout` with ImGui | `UiTextDraw.h/.cpp` |
| Animation model (`AnimationDesc`, keys, easing, built-in animations), JSON | `UiModel.h/.cpp` |
| Playing animations, show / hide, transforms in hit tests, ListView rows | `UiInstance.h/.cpp` |
| Drawing transforms | `UiRender.cpp` (`Painter::node`) |
| C# | `Loc.cs`, `Ui.cs` (`Play`, `Tween`, `SetListItem`, ...), `UiEvents.cs` (`UiLinkClicked`) |
| Tests | `tests/UiTextTests.cpp`, `UiAnimationTests.cpp`, `UiListTests.cpp`, `ChartImageTests.cpp` (rich text drawing) |

## 4. Stages

1. Localisation by keys (string tables, `@key` texts, keys in bindings, `Loc` in C#).
2. Rich text (tags, icons, links and `UiLinkClicked`).
3. Multi-line text fields (caret by pointer, word selection, drag selection, scrolling).
4. Animations (keyframes, show / hide animations, translate and scale in styles, tweens from C#, the UI Builder's
   animation editor).
5. ListView (virtualised rows, item data, selection, columns, row documents).

## 5. What changed during implementation

- `ResolvedStyle` gained `translate` and `scale`, and transitions blend them too: a hover style can now grow a button
  without an animation.
- Rows a list creates during layout are styled at once (`resolveStyle` sets `look` the first time), otherwise a new
  row was invisible to hit tests and drawing until the next update.
- The editor preview shows eight sample rows for a list without items, so the row template can be designed.

## Open questions

- UI rendered to textures in the world (in-game screens) and arbitrarily shaped masks (roadmap item 12) are not part
  of this stage.
- ListView rows are recycled: state code puts on a row's elements (classes, texts set with `Ui.SetText`) moves with
  the row to other items. Rows should be styled through bindings (`item.X`, `classIf`); a per-row "reset" hook may be
  needed later.
- Animations cannot rotate (axis-aligned clip rects stay correct only for translate and scale).
- The UI Builder has no timeline for animations; keys are edited as a list with a preview button.
