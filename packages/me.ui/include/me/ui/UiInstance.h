#pragma once
// A live UI document (package me.ui): the elements of a DocumentDesc with their state - text and
// values that change, hover / press / focus, classes added by code, scroll positions - their
// layout and resolved styles, and the handling of pointer, keyboard and gamepad input.
//
// It knows nothing about worlds, entities or drawing: UiWorld (UiSystem.h) connects it to a game
// world (bindings to components, events on the EventBus), UiRender draws it with ImGui, and the
// editor's UI Builder previews it. Everything is in document units (the scaler's reference
// resolution); setView() gives the size of the area it fills.
//
// Elements are addressed by index (stable while the document lives; destroyed ones are never
// reused) or by an id: the FNV-1a hash of a name (what UiClicked.element holds and the generated
// C# constants are), or a handle from find() (index | kHandleBit) for elements whose names repeat
// (list items made from a template).
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "me/ui/UiChart.h"
#include "me/ui/UiExpression.h"
#include "me/ui/UiModel.h"
#include "me/ui/UiRichText.h"

namespace me::ui {

// The number of UTF-8 code points (characters) in s.
size_t utf8Count(std::string_view s);

struct Rect {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    bool contains(Vec2 p) const { return p.x >= x && p.y >= y && p.x < x + w && p.y < y + h; }
    float right() const { return x + w; }
    float bottom() const { return y + h; }
    Vec2 center() const { return {x + w * 0.5f, y + h * 0.5f}; }
    bool operator==(const Rect&) const = default;
};

// What a document needs from outside: measuring text, image sizes, other documents (templates)
// and style sheets. The runtime implements it with ImGui fonts and the project's assets; tests
// with fixed-size glyphs.
class UiResources {
public:
    virtual ~UiResources() = default;
    // Size of `text` at `size` units in `font` (0 = default), wrapped at wrapWidth (<= 0: one line
    // per '\n'). Height: the lines times the line height.
    virtual Vec2 measureText(AssetId font, float size, std::string_view text, float wrapWidth) = 0;
    // The lines the text breaks into at wrapWidth (views into `text`). Default: split at '\n'.
    virtual void wrapLines(AssetId font, float size, std::string_view text, float wrapWidth, std::vector<std::string_view>& out);
    virtual float lineHeight(AssetId /*font*/, float size) { return size * 1.2f; }
    // From a line's top to its baseline (rich text with several sizes lines them up on it).
    virtual float ascent(AssetId /*font*/, float size) { return size * 0.8f; }
    // The pixel size of a texture asset (false: unknown / not loaded).
    virtual bool imageSize(AssetId /*image*/, Vec2& /*out*/) { return false; }
    virtual std::shared_ptr<const DocumentDesc> document(AssetId /*id*/) { return nullptr; }
    virtual std::shared_ptr<const StyleSheetDesc> styleSheet(AssetId /*id*/) { return nullptr; }
};

// Visual values of an element in its current state, after types, classes, inline style, states,
// tokens and transitions.
struct ResolvedStyle {
    Color background, borderColor;
    Color color{1, 1, 1, 1};
    Color tint{1, 1, 1, 1};
    Color fillColor{0.29f, 0.56f, 0.89f, 1.0f};
    Color handleColor{0.88f, 0.9f, 0.93f, 1.0f};
    Color shadowColor;
    float borderWidth = 0.0f, radius = 0.0f, fontSize = 24.0f, opacity = 1.0f, shadowSize = 0.0f, transition = 0.0f;
    float lineSpacing = 1.0f;
    Vec2 shadowOffset;
    Vec2 translate;            // drawn moved by (document units), around the layout
    Vec2 scale{1.0f, 1.0f};    // drawn scaled around the element's center
    AssetId font = 0, image = 0, boldFont = 0, italicFont = 0;
    ImageMode imageMode = ImageMode::Stretch;
    Edges slice;
    TextAlign textAlign = TextAlign::Left;
    VerticalAlign verticalAlign = VerticalAlign::Middle;
    bool wrap = true;
};

enum class SignalKind : uint8_t { Click, Change, Submit, Cancel };

// What the pointer did to an element of a document: for tooltips, drag and drop, context menus (game code gets
// these as UiPointerEntered / Exited / Pressed / Released). Any element that takes the pointer counts, not only
// controls: a panel with a background, an image.
enum class PointerKind : uint8_t {
    Enter,  // the pointer came over `node`
    Exit,   // ...and left it
    Down,   // a button went down on `node`
    Up,     // a button went up: `node` is what is under the pointer now, `pressed` where it went down
};
struct UiPointerEvent {
    PointerKind kind = PointerKind::Enter;
    int node = -1;     // Up: -1 when the pointer is over nothing of this document
    int pressed = -1;  // Up: -1 when the button did not go down on this document
    int button = 0;    // 0 left, 1 right, 2 middle
    Vec2 position;     // document units
};

class UiInstance;

// Where a document's effects leave it: events for the game, closing the document. Optional.
class UiHost {
public:
    virtual ~UiHost() = default;
    // An "emit" action of `node`.
    virtual void emit(UiInstance& /*ui*/, int /*node*/, const ActionDesc& /*action*/, ExpressionScope* /*extra*/) {}
    // A "close" action.
    virtual void close(UiInstance& /*ui*/) {}
    // A rich text link (<link=id>) was clicked.
    virtual void link(UiInstance& /*ui*/, int /*node*/, const std::string& /*link*/) {}
    // A click, change, submit (node >= 0) or cancel (node = the focused one or -1), after the element's own actions ran.
    virtual void signal(UiInstance& /*ui*/, SignalKind /*kind*/, int /*node*/) {}
    // The pointer came over / left an element, or a mouse button went down / up (see UiPointerEvent).
    virtual void pointer(UiInstance& /*ui*/, const UiPointerEvent& /*event*/) {}
};

// One frame of input for a document, in document units.
// The left button as a game's UI sees it (UiWorld). While the UI has the pointer it hides the held button from the
// game (InputState::mouseButtons), so a click on a button does not also attack; the UI keeps the press itself until
// the release, instead of reading back the state it just changed. Without this a button never got its click in a
// game client, whose InputState lives on between frames.
struct UiPointerHold {
    bool held = false;
    // This frame's button for the UI, from the game's state and its edges.
    bool down(bool stateDown, bool pressed, bool released) {
        if (pressed) held = false;  // a new press: the state has it
        if (released) held = false;
        return stateDown || held;
    }
    // The UI took the pointer and cleared the button in the game's state: it stays down for the UI.
    void hidden() { held = true; }
};

struct UiInputFrame {
    bool hasPointer = false;  // the pointer is over this document (and not over one on top of it)
    Vec2 pointer;
    bool down = false, pressed = false, released = false;  // the primary button (left mouse)
    // The other buttons' edges, for pointer events only (bit 1: right, bit 2: middle; controls use the primary one).
    uint32_t otherPressed = 0, otherReleased = 0;
    Vec2 wheel;               // + up / right
    // keyboard (pressed or auto-repeated this frame) and typed text
    std::string_view typed;
    bool backspace = false, del = false, left = false, right = false, home = false, end = false;
    bool lineUp = false, lineDown = false, pageUp = false, pageDown = false;  // arrow keys up / down, Page Up / Down (multi-line text fields)
    bool enter = false, escape = false, tab = false, shift = false, ctrl = false, alt = false;
    // text field shortcuts (Ctrl+A / C / X / V, not with Alt: AltGr is Ctrl+Alt)
    bool selectAll = false, copy = false, cut = false, paste = false;
    std::string_view clipboard;  // the text to paste (read only when paste is set)
    // navigation (gamepad d-pad / stick, arrow keys): only for documents with navigation
    bool navUp = false, navDown = false, navLeft = false, navRight = false, submit = false, cancel = false;
    float dt = 0.0f;
};

struct UiInputResult {
    bool pointerOver = false;      // the pointer is over something of this document that blocks it
    bool pointerCaptured = false;  // a press that started on it is held (dragging a slider, ...)
    bool keyboardCaptured = false; // a text field has the keyboard
    bool navigationUsed = false;   // it took the navigation input this frame
    bool wantsText = false;        // turn on text input (a text field has focus)
    std::optional<std::string> copied;  // copy / cut: the text for the clipboard
};

class UiInstance {
public:
    static constexpr uint32_t kHandleBit = 0x80000000u;

    struct Node {
        ElementDesc desc;  // without children (they are nodes too)
        int parent = -1;
        std::vector<int> children;
        uint32_t nameHash = 0;
        bool alive = true;
        // runtime state
        std::vector<std::string> classes;
        std::vector<std::pair<std::string, float>> flashes;  // class -> seconds left
        uint32_t state = 0;     // UiState bits
        bool visible = true;
        bool enabled = true;    // interactable and the enabled binding
        std::string text;
        float value = 0.0f;
        bool checked = false;
        int caret = 0;          // InputField: byte offset
        int anchor = 0;         // InputField: the other end of the selection (none when == caret)
        float caretGoal = -1.0f;  // InputField: the x Up / Down keep to (-1: the caret's)
        Vec2 scroll;            // ScrollView; InputField: how far its text is scrolled
        Vec2 contentSize;       // ScrollView: the size of its children
        Vec2 stick;             // Joystick: where it is pushed, -1..1 (+ right / up, the dead zone taken out)
        Vec2 stickHandle;       // ...and the handle from the base's center, document units (+ down)
        Vec2 stickCenter;       // ...and that center while it is held (Floating, Following)
        bool stickHeld = false;
        int64_t tag = 0;        // set by game code (Ui.SetTag): UiClicked.tag
        std::shared_ptr<ChartData> chart;  // Chart: its series (bound ones refreshed by update())
        // the text laid out (rich text, multi-line fields), kept while text, width and style stay the same
        struct TextCache {
            TextLayout layout;
            std::string source;
            float wrap = -1.0f, align = -1.0f;
            uint64_t style = 0, tokens = 0;
        };
        std::shared_ptr<TextCache> textCache;
        Rect rect;              // layout result, document units
        ResolvedStyle target;   // where the style is going (state changes)
        ResolvedStyle shown;    // the style blended toward target (transitions)
        ResolvedStyle look;     // what is drawn: shown with the playing animations
        // playing animations (in order: later ones apply over earlier ones)
        struct Animation {
            std::shared_ptr<const AnimationDesc> desc;
            float time = 0.0f;   // seconds since it started (the delay included)
            bool hide = false;   // the hide animation: the element hides when it ends
            bool done = false;   // ended and holds its last key
            bool paused = false; // seek(): stays at `time` (the UI Builder's timeline)
        };
        std::vector<Animation> animations;
        bool hiding = false;    // a hide animation plays: still drawn, no longer takes input
        // ListView: the item template, the items game code gave and the rows that show them (only what is in view)
        struct ListData {
            std::shared_ptr<const ElementDesc> row;  // the template of a row
            int count = 0;
            std::vector<std::vector<std::pair<std::string, Value>>> items;  // item.X values by item
            std::vector<int> rows;                   // row nodes, reused while scrolling
        };
        std::shared_ptr<ListData> list;
        int listIndex = -1;     // a ListView's row: the item it shows now
        bool styled = false;
        uint32_t styleState = ~0u;
        uint64_t styleVersion = 0;
        // compiled bindings
        TextTemplate bindText;
        TextTemplate keyText;   // the text is a localization key ("@menu.play"): resolved every frame like a binding
        Expression bindValue, bindVisible, bindEnabled, bindChecked;
        std::vector<std::pair<std::string, Expression>> classIf;
        bool hasBindings = false;
    };

    UiInstance();
    ~UiInstance();
    UiInstance(const UiInstance&) = delete;
    UiInstance& operator=(const UiInstance&) = delete;

    // Builds the elements. Templates, style sheets and image sizes come from `resources` (kept).
    void load(std::shared_ptr<const DocumentDesc> doc, UiResources& resources);
    bool loaded() const { return doc_ != nullptr; }
    const DocumentDesc& document() const { return *doc_; }
    std::shared_ptr<const DocumentDesc> documentPtr() const { return doc_; }
    // Binding / template problems found while loading (shown by the editor).
    const std::vector<std::string>& problems() const { return problems_; }
    void setHost(UiHost* host) { host_ = host; }

    // ---- frame
    // The area the document fills (view units): computes the scale and the root's size.
    void setView(float width, float height);
    // A fixed root size in document units (world-space documents: the reference resolution).
    void setFixedSize(Vec2 size, float scale);
    float scale() const { return scale_; }
    Vec2 size() const { return size_; }
    // Lays out what changed (everything after setView changed the size).
    void layout();
    bool layoutDirty() const { return layoutDirty_; }
    void markLayoutDirty() { layoutDirty_ = true; }
    // Bindings (game: components and events; may be null), style transitions, flash timers.
    void update(float dt, ExpressionScope* game);
    // Pointer, keys, navigation. Runs actions and calls the host.
    UiInputResult processInput(const UiInputFrame& in);
    // Forgets hover / press (the pointer left the view, the document was hidden).
    void resetPointer();

    // ---- controls that play input actions: a Joystick, a Button with an action. Fingers hold them (each its own, next
    // to the pointer of processInput, which holds them too: the mouse). Points in document units.
    int controlAt(Vec2 p) const;        // the one under a point, or -1
    bool takesPointer(Vec2 p);          // something that keeps a press there from the game (an open dropdown, a link too)
    void holdControl(int i, uint32_t finger, Vec2 p);
    void moveControl(uint32_t finger, Vec2 p);
    // Lifted: a button is clicked when the finger is still on it (canceled: not).
    void releaseControl(uint32_t finger, Vec2 p, bool canceled = false);
    void releaseControls();             // every finger, without clicks
    struct ControlValue {
        int node = -1;
        Vec2 value;
    };
    // What the held controls play this frame, once a frame: a tap that began and ended within it is here too.
    void controlValues(std::vector<ControlValue>& out);
    // Joystick: its base's center (document units; where it rests while nobody holds it) and radius.
    Vec2 joystickCenter(int i) const;
    float joystickRadius(int i) const;

    // ---- elements
    size_t nodeCount() const { return nodes_.size(); }
    Node& node(int i) { return nodes_[static_cast<size_t>(i)]; }
    const Node& node(int i) const { return nodes_[static_cast<size_t>(i)]; }
    int root() const { return nodes_.empty() ? -1 : 0; }
    // By name or path ("Inventory/Slot3/Icon": each part a descendant of the previous). -1 if none.
    int find(std::string_view nameOrPath) const;
    // By id: a name hash or a handle. -1 if none.
    int resolve(uint32_t id) const;
    static uint32_t handleOf(int index) { return kHandleBit | static_cast<uint32_t>(index); }
    // The id code sees for a node: its name's hash, or a handle when its name is not unique.
    uint32_t idOf(int index) const;
    bool isAlive(int i) const { return i >= 0 && static_cast<size_t>(i) < nodes_.size() && nodes_[static_cast<size_t>(i)].alive; }
    // Visible including every ancestor.
    bool isShown(int i) const;
    // The nearest tag set on the node or an ancestor (0 = none).
    int64_t tagOf(int i) const;
    // The element under a point (the deepest that takes the pointer), or -1.
    int hitTest(Vec2 p) const;

    // Changes from code (Ui.* in C#) and actions. Layout / style are updated as needed.
    // A text that starts with '@' is a localization key (UiLocalization.h), except in a text field.
    void setText(int i, std::string text);
    void setValue(int i, float value, bool notify = false);
    void setChecked(int i, bool checked, bool notify = false);
    // Hiding plays the element's hide animation first (when it has one); showing plays its show animation.
    void setVisible(int i, bool visible);
    // Visible as code and bindings see it: false once it is told to hide, while its hide animation still plays.
    bool wantsVisible(int i) const { return isAlive(i) && nodes_[static_cast<size_t>(i)].visible && !nodes_[static_cast<size_t>(i)].hiding; }
    void setEnabled(int i, bool enabled);
    void setImage(int i, AssetId image);
    // Layout from code: the offset from the anchor point and the fixed size (LayoutDesc::position / size), for
    // elements placed by their anchors (the parent's container is None, or ignoreLayout): a dragged item following
    // the pointer, things of several cells laid over a grid.
    void setPosition(int i, Vec2 position);
    void setSize(int i, Vec2 size);
    // Where the pointer was at the last processInput (document units); false while it is not over this document's view.
    bool pointer(Vec2& out) const {
        out = pointer_;
        return hasPointer_;
    }
    // The element the pointer is over (the one pointer events name), or -1.
    int pointerNode() const { return pointerNode_; }
    void setOptions(int i, std::vector<std::string> options);
    bool hasClass(int i, std::string_view cls) const;
    void addClass(int i, const std::string& cls);
    void removeClass(int i, std::string_view cls);
    void flash(int i, const std::string& cls, float seconds);
    void focus(int i);  // -1: nothing
    int focused() const { return focused_; }
    int hovered() const { return hovered_; }
    int pressed() const { return pressed_; }
    // Dropdown popup: the open dropdown (-1) and its options' rects.
    int openDropdown() const { return dropdown_; }
    Rect dropdownRect() const { return dropdownRect_; }
    int dropdownHover() const { return dropdownHover_; }
    float dropdownItemHeight() const;
    // New elements from another document's root (a template), under `parent`. Returns the index.
    int instantiate(AssetId templateDocument, int parent, const std::string& name);
    int instantiate(const ElementDesc& element, int parent, const std::string& name);
    void destroy(int i);
    void clearChildren(int i);

    // ---- animations (AnimationDesc)
    // Plays an animation by name (the document's, its style sheets', or a built-in one) from its start; false if
    // there is none. Playing one that already plays restarts it.
    bool play(int i, std::string_view name);
    // Plays an animation that is not in the document (tweens from code). Its name lets stop() find it.
    void play(int i, std::shared_ptr<const AnimationDesc> animation);
    // Stops an animation by name ("" = every one); the element looks as without it. A stopped hide animation
    // hides the element at once.
    void stop(int i, std::string_view name = {});
    bool isPlaying(int i, std::string_view name = {}) const;
    // Shows an animation at one moment, `seconds` from its start (its delay included) and paused there: the UI Builder's
    // timeline scrubs with it. Seeking it again moves it (with the animation's latest keys); stop() ends it.
    void seek(int i, std::shared_ptr<const AnimationDesc> animation, float seconds);
    // An animation by name, as play() finds it (null if none).
    std::shared_ptr<const AnimationDesc> animation(std::string_view name) const;
    // Point p (document units) in element i's own units: undoes the translate and scale of i and its ancestors.
    Vec2 toLocal(int i, Vec2 p) const;

    // ---- lists (ListView)
    // How many items a list has; the values of one item's fields (item.name in the row's bindings). Setting a field
    // of an item past the count adds items.
    void setListCount(int list, int count);
    int listCount(int list) const;
    void setListItem(int list, int item, const std::string& field, Value value);
    // Scrolls the list so that an item is in view.
    void scrollToItem(int list, int item);
    // The item a row (or an element inside one) shows, and its list; -1 outside lists.
    int itemOf(int i, int* list = nullptr) const;

    // ---- variables ($name in bindings)
    void setVar(const std::string& name, Value value);
    bool var(std::string_view name, Value& out) const;

    // Runs actions as if `node` triggered them. `extra`: values of an event for reactions (event.X).
    void runActions(int node, const std::vector<ActionDesc>& actions, ExpressionScope* extra = nullptr);
    // Every reaction of the document (for whoever delivers the events).
    struct Reaction {
        int node;
        size_t index;  // into the node's desc.reactions
    };
    const std::vector<Reaction>& reactions() const { return reactions_; }
    const ReactionDesc& reaction(const Reaction& r) const { return node(r.node).desc.reactions[r.index]; }
    // Where bindings and actions look up what the document itself does not have (components,
    // event fields). Set by the owner around update() / processInput(); null = nothing.
    void setGameScope(ExpressionScope* scope) { game_ = scope; }
    // ScrollView: its vertical scrollbar (false when everything fits).
    bool scrollbar(int i, Rect& track, Rect& thumb) const;

    // Lookups of bindings for one node ($vars, #Element.prop, self.prop), others to `outer`.
    class Scope final : public ExpressionScope {
    public:
        Scope(const UiInstance& ui, int node, ExpressionScope* outer) : ui_(ui), node_(node), outer_(outer) {}
        bool lookup(std::string_view reference, Value& out) override;
        bool escapesMarkup() const override { return node_ >= 0 && ui_.isRichText(node_); }

    private:
        const UiInstance& ui_;
        int node_;
        ExpressionScope* outer_;
    };

    // Text shown by an element (password dots, a dropdown's option).
    std::string displayText(int i) const;
    // Whether an element's label is rich text, and its layout at a width (wrapWidth <= 0: no wrapping; alignWidth:
    // the width lines are aligned in, 0 = the widest line). Kept until the text, the widths or the style change.
    bool isRichText(int i) const;
    const TextLayout& textLayout(int i, std::string_view text, float wrapWidth, float alignWidth);
    // The layout of a label as it is drawn (Text, Button, Toggle) and the top left corner it is drawn at.
    const TextLayout& labelLayout(int i, Vec2& origin);
    // A text field's text as it is drawn (password dots, wrapped when multi-line) and the top left corner it is
    // drawn at (scrolling included). Caret positions in it: shownOffset / textOffset convert (password dots).
    const TextLayout& fieldLayout(int i, Vec2& origin);
    uint32_t shownOffset(int i, int textByte) const;
    int textOffset(int i, uint32_t shownByte) const;
    // A rich text icon by name (document, then style sheets; 0 = none).
    AssetId icon(std::string_view name) const;
    // The link under the pointer (rich text): its element and index into the layout's links, or -1.
    int hoveredLinkNode() const { return linkNode_; }
    int hoveredLink() const { return link_; }
    // Value 0..1 of sliders and progress bars.
    float normalizedValue(int i) const;
    uint64_t version() const { return version_; }  // bumps on every change (editor previews)
    // Chart: its data (null for other elements).
    ChartData* chart(int i) { return isAlive(i) ? nodes_[static_cast<size_t>(i)].chart.get() : nullptr; }
    // Editor previews: charts show sample values in series that have none (code fills them in the game).
    void setPreview(bool on) { preview_ = on; }
    bool preview() const { return preview_; }
    // A color token of the document or its style sheets ("chart1"); false if none has it.
    bool token(std::string_view name, Color& out) const;

private:
    struct Measured {
        float w, h;
    };
    int addNode(const ElementDesc& e, int parent);
    int build(const ElementDesc& e, int parent, int depth);
    void mergeStyles(const DocumentDesc& doc, bool front);
    void compileBindings(Node& n);
    void resolveStyle(Node& n, float dt);
    StyleProps cascade(const Node& n, uint32_t state) const;
    bool enabledChain(int i) const;
    Color resolveColor(const ColorValue& c) const;
    Vec2 measure(int i, float maxWidth);
    Vec2 baseSize(int i, Vec2 available);
    void layoutNode(int i, const Rect& r);
    Rect anchored(int i, const Rect& parent);
    void layoutLinear(int i, const Rect& inner, bool row);
    void layoutGrid(int i, const Rect& inner);
    void layoutWrap(int i, const Rect& inner);
    void clampSize(const Node& n, float& w, float& h) const;
    int hitNode(int i, Vec2 p) const;
    int interactiveAncestor(int i) const;
    int scrollAncestor(int i) const;
    bool focusable(int i) const;
    int navigate(int from, int dx, int dy) const;
    void click(int i);
    void change(int i);
    void submit(int i);
    void cancel();
    void setDropdown(int i);
    void sliderFromPointer(int i, Vec2 p);
    bool playsAction(int i) const;
    void stickFromPointer(int i, Vec2 p, bool start);
    void letGo(int i);  // no finger and no pointer holds a control any more: its pressed look and stick go back
    void editText(Node& n, const UiInputFrame& in, UiInputResult& r);
    int targetOf(int node, const std::string& name) const;
    void touched() { ++version_; }
    void assignText(int i, std::string text);
    void hideNow(int i);
    void bind(int i);           // evaluates element i's bindings
    void layoutList(int i, const Rect& inner);
    void releaseInside(int i);  // hover, press, focus and an open dropdown leave element i and what is in it
    void animate(Node& n, float dt);
    static Vec2 unTransform(const Node& n, Vec2 p);
    std::unordered_map<std::string, std::shared_ptr<const AnimationDesc>> animations_;  // the document's and its sheets'


    std::shared_ptr<const DocumentDesc> doc_;
    std::vector<std::shared_ptr<const DocumentDesc>> templates_;  // kept alive (their descs are copied, styles referenced)
    std::vector<std::shared_ptr<const StyleSheetDesc>> sheets_;
    UiResources* resources_ = nullptr;
    UiHost* host_ = nullptr;
    ExpressionScope* game_ = nullptr;
    std::vector<Node> nodes_;
    std::unordered_map<uint32_t, int> byHash_;   // first node with that name hash
    std::unordered_map<uint32_t, int> nameCount_;
    // style classes: name -> rules in increasing priority (sheets in order, then documents)
    std::unordered_map<std::string, std::vector<const StyleRule*>> classes_;
    std::vector<std::pair<std::string, Color>> tokens_;  // later wins
    std::vector<std::pair<std::string, AssetId>> icons_;  // later wins
    std::vector<std::pair<std::string, Value>> vars_;
    std::vector<Reaction> reactions_;
    std::vector<std::string> problems_;
    uint64_t styleVersion_ = 1;
    uint64_t localization_ = 0;  // Localization::version() the texts were resolved for
    uint64_t version_ = 1;
    bool preview_ = false;
    float scale_ = 1.0f;
    Vec2 size_;
    Vec2 view_;
    bool fixedSize_ = false;
    bool layoutDirty_ = true;
    // interaction
    int hovered_ = -1, pressed_ = -1, focused_ = -1, dropdown_ = -1, dropdownHover_ = -1;
    Rect dropdownRect_;
    // pointer events (UiPointerEvent): the element under the pointer, where each button went down, the last pointer
    int pointerNode_ = -1;
    int downNode_[3] = {-1, -1, -1};
    Vec2 pointer_;
    bool hasPointer_ = false;
    int linkNode_ = -1, link_ = -1;          // the rich text link under the pointer
    int linkDownNode_ = -1, linkDown_ = -1;  // where the left button went down on a link
    int linkUnder(int node, Vec2 p);
    void scrollToCaret(int i);
    UiResources& measurer();  // resources_, or an estimate when there are none
    int caretFromPointer(int i, Vec2 p);
    float clickClock_ = 0.0f, lastClick_ = -1.0f;  // double clicks in text fields
    Vec2 lastClickAt_;
    int lastClickNode_ = -1;
    void pointerButton(int button, bool pressed, bool released, int over, const UiInputFrame& in);
    struct Hold {
        uint32_t finger = 0;
        int node = -1;
        bool fresh = true;    // controlValues did not see it yet
        bool lifted = false;  // it went up before that: gone after the next controlValues
    };
    std::vector<Hold> holds_;
    int tapped_ = -1;        // the control the pointer went down on this frame
    int scrollDrag_ = -1;    // a ScrollView whose scrollbar is dragged
    float scrollGrab_ = 0.0f;
    float caretTime_ = 0.0f;
    bool navigating_ = false;  // navigation moved the focus (focus outlines show)

public:
    float caretTime() const { return caretTime_; }
    bool navigating() const { return navigating_; }
};

}  // namespace me::ui
