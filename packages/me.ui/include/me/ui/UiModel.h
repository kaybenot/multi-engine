#pragma once
// What UI files contain (package me.ui), as plain data: a document (.meui) is a tree of elements
// with layout, style, content, bindings, events and reactions; a style sheet (.meuss) holds color
// tokens and style classes shared by documents. Both are JSON, written with keys in a fixed order
// and only the values that differ from the defaults, so they diff well in git:
//
//   {
//     "version": 1,
//     "scaler": {"mode": "scaleWithScreen", "reference": [1920, 1080], "match": 0.5},
//     "styleSheets": ["3fa1c0d2e4b59a10"],
//     "tokens": {"accent": "#4a90e2"},
//     "classes": {"title": {"color": "#ffffff", "fontSize": 48}},
//     "root": {"type": "Panel", "name": "Root", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1]},
//              "children": [{"type": "Button", "name": "Play", "text": "Play",
//                            "on": {"click": [{"do": "emit", "event": "Game.StartMatch"}]}}]}
//   }
//
// The runtime (UiInstance.h) turns a DocumentDesc into live elements; the editor's UI Builder edits
// a DocumentDesc and writes it back.
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace me::ui {

using AssetId = uint64_t;

struct Vec2 {
    float x = 0.0f, y = 0.0f;
    bool operator==(const Vec2&) const = default;
};

// Left, top, right, bottom (margins, paddings, 9-slice borders).
struct Edges {
    float left = 0.0f, top = 0.0f, right = 0.0f, bottom = 0.0f;
    bool operator==(const Edges&) const = default;
    float horizontal() const { return left + right; }
    float vertical() const { return top + bottom; }
};

// Straight (not premultiplied) RGBA, 0..1, sRGB like the rest of the UI.
struct Color {
    float r = 0.0f, g = 0.0f, b = 0.0f, a = 0.0f;
    bool operator==(const Color&) const = default;
    static Color rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) { return {r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f}; }
};
// "#rgb", "#rrggbb", "#rrggbbaa" (false for anything else).
bool parseColor(std::string_view text, Color& out);
std::string colorToString(const Color& c);  // "#rrggbb" or "#rrggbbaa"
Color lerp(const Color& a, const Color& b, float t);

// A color as written in a file: a value, or a token of the document / its style sheets ("$accent").
struct ColorValue {
    Color color;
    std::string token;  // without the '$'; empty = `color`
    bool operator==(const ColorValue&) const = default;
};

// ============================================================================ elements

enum class ElementType : uint8_t {
    Panel,        // a box: background, border, children (the general container)
    Text,         // a label
    Image,        // a texture (style.image), stretched, fitted, filled or 9-sliced
    Button,       // clickable: on.click
    Toggle,       // a check box with a label: `checked`, on.change
    Slider,       // a value between min and max, dragged: on.change
    ProgressBar,  // shows a value between min and max (health, loading)
    InputField,   // one line of text typed by the player: on.change, on.submit (Enter)
    ScrollView,   // children larger than the view scroll (wheel, drag, scrollbar)
    Dropdown,     // one of `options`: `value` is the index, on.change
    Template,     // an instance of another document (`template`): reusable widgets
    Spacer,       // empty room in rows and columns (usually with grow)
    Chart,        // values over time: lines, areas, bars, stacked bars, a histogram, a sparkline (`chart`)
    ListView,     // a long list that scrolls: rows made from its first child (or `template`) only for what is in view,
                  // each showing one item that game code gives (item.X in bindings); `value` is the selected item
    Joystick,     // a stick for a thumb on a touch screen: plays `action` with where it is pushed (`joystick`)
    Count
};
const char* elementTypeName(ElementType type);  // "Button"
bool parseElementType(std::string_view name, ElementType& out);

// How children are placed inside an element.
enum class Container : uint8_t {
    None,    // each child by its anchors (free placement)
    Row,     // left to right
    Column,  // top to bottom
    Grid,    // cells, `columns` per row
    Wrap,    // left to right, wrapping into the next line when full
};
enum class Align : uint8_t { Start, Center, End, Stretch, Auto };  // Auto (alignSelf): the container's
enum class Justify : uint8_t { Start, Center, End, SpaceBetween, SpaceAround };
enum class SizeMode : uint8_t { Fixed, Auto };  // Auto: fits the content (text, children, image)

struct LayoutDesc {
    // Anchors: where the element hangs on its parent (0..1 of the parent's inner rect). The same
    // min and max on an axis: a point (size and position are used); different: the element
    // stretches between them (margin insets it). Used when the parent's container is None, or
    // for children with ignoreLayout.
    Vec2 anchorMin{0.5f, 0.5f};
    Vec2 anchorMax{0.5f, 0.5f};
    Vec2 pivot{0.5f, 0.5f};    // the element's own point that sits at position (0..1)
    Vec2 position;             // offset from the anchor point (units of the reference resolution)
    Vec2 size{100.0f, 100.0f};
    SizeMode widthMode = SizeMode::Fixed;
    SizeMode heightMode = SizeMode::Fixed;
    Vec2 minSize;              // 0 = no limit
    Vec2 maxSize;              // 0 = no limit
    float aspect = 0.0f;       // > 0: height = width / aspect (keeps images square, 16:9, ...)
    Edges margin;              // outside: space to siblings / insets when stretched
    Edges padding;             // inside: space around the content and children
    // As a container
    Container container = Container::None;
    float gap = 0.0f;          // between children
    Align align = Align::Stretch;    // children across the main axis (Row: vertically)
    Justify justify = Justify::Start;  // children along the main axis
    int columns = 2;           // Grid
    Vec2 cellSize;             // Grid: fixed cells (0 = width / columns, height of the content)
    // As a child of a container
    float grow = 0.0f;         // share of the free room along the parent's main axis
    Align alignSelf = Align::Auto;
    bool ignoreLayout = false; // placed by its anchors even inside a Row / Column / Grid
    bool clip = false;         // children are cut at the element's edges (ScrollView always)
    bool operator==(const LayoutDesc&) const = default;
};

enum class ImageMode : uint8_t { Stretch, Sliced, Fit, Fill };
enum class TextAlign : uint8_t { Left, Center, Right };
enum class VerticalAlign : uint8_t { Top, Middle, Bottom };

// Visual properties. Every one is optional: an element shows the first value found in its inline
// style, then its classes (last first), then the style of its type ("Button"), then the built-in
// defaults. States (hover, pressed, ...) layer on top in the same order.
struct StyleProps {
    std::optional<ColorValue> background;
    std::optional<ColorValue> borderColor;
    std::optional<float> borderWidth;
    std::optional<float> radius;
    std::optional<ColorValue> color;       // text, check marks, carets
    std::optional<AssetId> font;           // a .ttf / .otf asset (0 = the default font)
    std::optional<AssetId> boldFont;       // rich text <b> (0 / none: the font drawn thicker)
    std::optional<AssetId> italicFont;     // rich text <i> (0 / none: the font slanted)
    std::optional<float> fontSize;
    std::optional<float> lineSpacing;      // times the font's line height (1 = as the font says)
    std::optional<TextAlign> textAlign;
    std::optional<VerticalAlign> verticalAlign;
    std::optional<bool> wrap;              // text wraps at the element's width
    std::optional<float> opacity;          // multiplies everything inside (children too)
    std::optional<AssetId> image;          // a texture asset
    std::optional<ImageMode> imageMode;
    std::optional<Edges> slice;            // 9-slice borders, in texture pixels
    std::optional<ColorValue> tint;        // multiplies the image
    std::optional<ColorValue> fillColor;   // the filled part of sliders, progress bars, toggles
    std::optional<ColorValue> handleColor; // slider handles, scrollbars
    std::optional<ColorValue> shadowColor;
    std::optional<float> shadowSize;       // how far the soft shadow reaches
    std::optional<Vec2> shadowOffset;
    std::optional<Vec2> translate;         // moves the element as drawn (document units), not its layout
    std::optional<Vec2> scale;             // scales it as drawn around its pivot (1 = as laid out)
    std::optional<float> transition;       // seconds to blend colors, opacity, translate and scale when the state changes
    bool operator==(const StyleProps&) const = default;
    bool empty() const { return *this == StyleProps{}; }
    // Copies every value `over` has into this one.
    void overlay(const StyleProps& over);
};

// State bits of an element (see StyleRule).
enum UiState : uint32_t {
    kStateHover = 1u << 0,
    kStatePressed = 1u << 1,
    kStateFocused = 1u << 2,
    kStateDisabled = 1u << 3,
    kStateSelected = 1u << 4,  // a checked toggle, an open dropdown
};

struct StyleRule {
    StyleProps normal;
    StyleProps hover, pressed, focused, disabled, selected;
    bool operator==(const StyleRule&) const = default;
    bool empty() const { return *this == StyleRule{}; }
    // normal + the state overrides that apply, in the order hover, focused, selected, pressed, disabled.
    StyleProps resolve(uint32_t state) const;
    StyleProps* forState(std::string_view state);  // "normal", "hover", ...: nullptr if unknown
};
inline constexpr const char* kStateNames[] = {"normal", "hover", "pressed", "focused", "disabled", "selected"};

// What happens on a click, a change, a submit or a reaction.
enum class ActionKind : uint8_t {
    Emit,         // value: event type name ("Game.StartMatch"); args: its fields
    Show,         // target: element name ("" = this one)
    Hide,
    Toggle,       // show / hide
    AddClass,     // value: class name
    RemoveClass,
    ToggleClass,
    Flash,        // value: class name, added for `seconds` (hit effects, highlights)
    SetText,      // value: text with {bindings}
    SetVar,       // target: variable name, value: an expression
    Focus,        // target
    Close,        // hides the document (UiDocument flags: hidden)
    Play,         // target, value: an animation's name
    Stop,         // target, value: an animation's name ("" = every one)
    Count
};
const char* actionKindName(ActionKind kind);  // "emit"
bool parseActionKind(std::string_view name, ActionKind& out);

struct ActionDesc {
    ActionKind kind = ActionKind::Emit;
    std::string target;
    std::string value;
    float seconds = 0.3f;  // Flash
    // Emit: field = value. Values: numbers, true / false, text, x,y,z, and $document, $source,
    // $element, $value, $checked, $text, $tag (see UiInstance).
    std::vector<std::pair<std::string, std::string>> args;
    bool operator==(const ActionDesc&) const = default;
};

// "When <event> happens (and its fields match `where`), do <actions>" - e.g. flash the health bar
// red on Game.DamageTaken whose Entity is the document's source.
struct ReactionDesc {
    std::string event;
    std::vector<std::pair<std::string, std::string>> where;
    std::vector<ActionDesc> actions;
    bool operator==(const ReactionDesc&) const = default;
};

// Values computed every frame from the game (UiExpression.h): components of the document's
// source entity (Health.current), document variables ($gold), other elements (#Volume.value).
struct BindingDesc {
    std::string text;     // a template: "HP {Health.current} / {Health.max}"
    std::string value;    // an expression: "Health.current / Health.max"
    std::string visible;  // shown while not 0
    std::string enabled;  // interactable while not 0
    std::string checked;
    std::vector<std::pair<std::string, std::string>> classIf;  // class -> expression
    bool operator==(const BindingDesc&) const = default;
    bool empty() const { return *this == BindingDesc{}; }
};

// ============================================================================ charts

enum class ChartKind : uint8_t {
    Line,         // one line per series
    Area,         // lines filled down to the axis
    Bars,         // a bar per value (frame times); colored by thresholds when colorByThreshold
    StackedBars,  // the series' values on top of each other (CPU / GPU / waiting)
    Histogram,    // how often each range of values occurs (the first series)
    Sparkline,    // a small line without axes, to put next to a text
};
enum class ChartRange : uint8_t {
    Auto,         // the visible values
    Fixed,        // min .. max
    AutoWithMin,  // the visible values, but at least up to max (a frame-time chart that starts at 33.3 ms)
};

// One series of values. `source` binds it to a performance statistic or metric by name ("Frame time",
// "Ping", a game's "AI"): it fills itself every frame, no code needed. Without a source game code
// gives the values (C#: chart.Series("Gold").Push(v) / SetData).
struct ChartSeriesDesc {
    std::string name;    // the legend, and how code finds the series
    std::string source;  // a statistic / metric name, or empty
    ColorValue color;    // empty token and alpha 0: the palette ($chart1 .. $chart6, else built-in colors)
    bool operator==(const ChartSeriesDesc&) const = default;
};

// A horizontal line at a value (16.7 ms, 33.3 ms). With colorByThreshold, bars over it take its color.
struct ChartThresholdDesc {
    float value = 0.0f;
    ColorValue color;    // empty: $chartGood / $chartWarn / $chartBad by position
    std::string label;   // shown at the line's end ("30 FPS")
    bool operator==(const ChartThresholdDesc&) const = default;
};

struct ChartDesc {
    ChartKind kind = ChartKind::Line;
    std::vector<ChartSeriesDesc> series;
    ChartRange range = ChartRange::Auto;
    float min = 0.0f, max = 0.0f;  // Fixed: the range; AutoWithMin: max is the least top
    std::vector<ChartThresholdDesc> thresholds;
    bool colorByThreshold = false;  // bars (and a line's points) in the color of the highest threshold they pass
    int window = 120;               // values shown: the newest on the right, older ones slide left
    int bins = 20;                  // Histogram
    bool grid = true;               // horizontal lines at the axis labels
    bool axisLabels = true;         // values on the left
    bool legend = false;            // series names and their last values, top left
    bool hoverValue = true;         // the values under the pointer
    std::string unit;               // after the values ("ms"); empty: the bound metric's unit
    float lineWidth = 1.5f;
    bool operator==(const ChartDesc&) const = default;
};
const char* chartKindName(ChartKind kind);  // "line"
bool parseChartKind(std::string_view name, ChartKind& out);

// A mask: the element and its children show only inside a shape (round avatars, a circular minimap, a hexagon, a
// star). Unlike layout.clip it follows any outline, and clicks outside the shape go to what is below (UiMask.h).
enum class MaskShape : uint8_t {
    None,
    Rounded,  // the element's rect with its style's radius (corners cut round, also for images and children)
    Ellipse,  // the ellipse inside the rect (a circle when it is square)
    Polygon,  // `points`: any outline whose edges do not cross (concave too), 0..1 of the rect from its top-left corner
    Image,    // `image`: shows as much as the picture's alpha (or brightness) says, over the rect
    Count
};
const char* maskShapeName(MaskShape shape);  // "ellipse"
bool parseMaskShape(std::string_view name, MaskShape& out);

struct MaskDesc {
    MaskShape shape = MaskShape::None;
    std::vector<Vec2> points;  // Polygon
    float feather = 0.0f;      // shapes: the width of a soft edge inwards from the outline, document units (0: a sharp edge)
    AssetId image = 0;         // Image: a texture (or render texture)
    ImageMode imageMode = ImageMode::Stretch;  // Image: how it fills the rect (Stretch, Fit, Fill)
    bool luminance = false;    // Image: its brightness instead of its alpha (pictures without transparency)
    bool invert = false;       // Image: shows where the picture is not
    // Drawn as a picture through the mask on the GPU (UiRender.cpp); otherwise triangles are cut on the CPU (UiMask.h).
    bool soft() const { return shape == MaskShape::Image || (shape != MaskShape::None && feather > 0.0f); }
    bool operator==(const MaskDesc&) const = default;
};

// A Joystick: where its base is while a finger holds it.
enum class JoystickMode : uint8_t {
    Fixed,      // in the middle of the element
    Floating,   // where the finger came down in the element, which is then a large area (the left half of the screen)
    Following,  // like Floating, and it moves along when the finger goes past its edge
    Count
};
const char* joystickModeName(JoystickMode mode);  // "floating"
bool parseJoystickMode(std::string_view name, JoystickMode& out);

struct JoystickDesc {
    JoystickMode mode = JoystickMode::Fixed;
    float size = 0.0f;        // the base's diameter, document units; 0 = the element's shorter side
    float handleSize = 0.45f; // the handle's diameter, a part of the base's
    float deadZone = 0.1f;    // 0..1 of the way to the edge that reads as nothing
    bool operator==(const JoystickDesc&) const = default;
};

struct ElementDesc {
    ElementType type = ElementType::Panel;
    std::string name;  // unique in the document: how code and actions find it
    std::vector<std::string> classes;
    LayoutDesc layout;
    StyleRule style;   // inline style (wins over classes)
    // content
    std::string text;         // Text, Button, Toggle (label), InputField (its text), Dropdown (shown with no option)
    std::string placeholder;  // InputField, shown while empty
    bool password = false;    // InputField: shown as dots
    bool multiline = false;   // InputField: Enter starts a new line (Ctrl+Enter submits), lines wrap at the width
    int maxLength = 0;        // InputField: 0 = no limit (characters)
    float value = 0.0f;       // Slider, ProgressBar; Dropdown: the option's index
    float min = 0.0f, max = 1.0f;
    float step = 0.0f;        // Slider: 0 = continuous
    bool checked = false;     // Toggle
    std::vector<std::string> options;  // Dropdown
    bool richText = false;    // Text, Button, Toggle: tags in the text (<b>, <color=...>, <icon=...>, UiRichText.h)
    bool scrollHorizontal = false, scrollVertical = true;  // ScrollView
    float itemSize = 48.0f;   // ListView: the height of a row (document units); layout.gap is the space between rows
    int columns = 1;          // ListView: items per row (a grid of slots)
    AssetId templateDocument = 0;     // Template: a .meui
    // Joystick, Button: the input action they play ("Player/Jump" or "Jump", Project Settings > Input) while held, by
    // any number of fingers at once. A button gives actionValue (x; a Vector2 action also y, + up: a d-pad of buttons).
    std::string action;
    Vec2 actionValue{1.0f, 0.0f};
    JoystickDesc joystick;            // Joystick
    ChartDesc chart;                  // Chart
    bool visible = true;
    bool interactable = true;
    bool ignorePointer = false;  // clicks go through to what is below (and to the game)
    MaskDesc mask;               // shows itself and its children only inside a shape
    BindingDesc bind;
    std::vector<ActionDesc> onClick, onChange, onSubmit;
    std::vector<ReactionDesc> reactions;
    std::string navUp, navDown, navLeft, navRight;  // focus moves (gamepad / arrows): element names, "" = nearest
    // animations (by name) played when the element appears (also when its document opens) and before it hides:
    // it stays until the hide animation ends
    std::string showAnimation, hideAnimation;
    std::vector<ElementDesc> children;

    bool operator==(const ElementDesc&) const = default;
    // What a new element of `type` looks like in the editor (size, padding, sample text).
    static ElementDesc make(ElementType type, std::string name);
};

// ============================================================================ animations

// How time runs through an animation (t 0..1 -> 0..1).
enum class Easing : uint8_t {
    Linear,
    In,          // slow start (cubic)
    Out,         // slow end
    InOut,
    InBack,      // pulls back first
    OutBack,     // overshoots, then settles (pop-ins)
    OutBounce,   // bounces at the end
    OutElastic,  // springs around the end
    Count
};
const char* easingName(Easing easing);  // "outBack"
bool parseEasing(std::string_view name, Easing& out);
float ease(Easing easing, float t);

// Values at one moment of an animation; what a key does not set comes from the keys around it.
struct AnimationKey {
    float time = 0.0f;  // 0..1 of the duration
    std::optional<float> opacity;    // multiplies the element's opacity
    std::optional<Vec2> translate;   // added to the style's translate
    std::optional<Vec2> scale;       // multiplies the style's scale
    std::optional<ColorValue> background, color, tint, borderColor, fillColor;  // replace the style's
    bool operator==(const AnimationKey&) const = default;
};

// A named animation of an element's look (keyframes): played by actions ("play"), as an element's show / hide
// animation, or from code (Ui.Play). A document's animations win over its style sheets'; a few are built in
// (builtinAnimation).
struct AnimationDesc {
    std::string name;
    float duration = 0.3f;  // seconds
    float delay = 0.0f;     // seconds before it starts (the first key shows meanwhile)
    Easing easing = Easing::Out;
    int repeat = 1;         // times it plays; 0 = forever
    bool alternate = false; // every other time backwards (a pulse)
    bool hold = false;      // keeps the last key when it ends (otherwise the element looks as before)
    std::vector<AnimationKey> keys;  // by time
    bool operator==(const AnimationDesc&) const = default;
};
// Built in, used when no document or style sheet has an animation of that name: fadeIn, fadeOut, popIn, popOut,
// slideInUp, slideInDown, slideInLeft, slideInRight, slideOutUp, slideOutDown, slideOutLeft, slideOutRight, pulse,
// shake, blink. Null for any other name.
const AnimationDesc* builtinAnimation(std::string_view name);
std::vector<std::string> builtinAnimationNames();

// ============================================================================ documents

// How the document's units become pixels.
struct ScalerDesc {
    enum class Mode : uint8_t {
        ScaleWithScreen,  // the reference resolution is scaled to the screen: same layout on every screen
        ConstantSize,     // one unit = `scale` view units (pixels at 100 % DPI)
    };
    Mode mode = Mode::ScaleWithScreen;
    Vec2 reference{1920.0f, 1080.0f};
    float match = 0.5f;  // 0: follows the width, 1: the height, between: both (log average)
    float scale = 1.0f;  // ConstantSize
    bool operator==(const ScalerDesc&) const = default;
    // Units -> view units for a view of this size.
    float factor(float viewWidth, float viewHeight) const;
};

struct StyleClass {
    std::string name;
    StyleRule rule;
    bool operator==(const StyleClass&) const = default;
};

struct DocumentDesc {
    int version = 1;
    ScalerDesc scaler;
    std::vector<AssetId> styleSheets;                        // .meuss, applied in order (later wins)
    std::vector<std::pair<std::string, Color>> tokens;       // "accent" -> color
    std::vector<StyleClass> classes;                         // the document's own classes (win over sheets)
    std::vector<std::pair<std::string, AssetId>> icons;      // rich text <icon=name> -> a texture (win over sheets)
    std::vector<AnimationDesc> animations;                   // by name (win over sheets and built-in ones)
    std::vector<std::pair<std::string, std::string>> variables;  // initial values of $variables
    bool navigation = false;   // gamepad / arrow keys move the focus between controls (menus)
    std::string firstFocus;    // the element focused first when navigation starts
    std::vector<ActionDesc> onCancel;  // Escape / gamepad East while the document has the focus
    ElementDesc root;

    bool operator==(const DocumentDesc&) const = default;
    // A new document: a full-screen root panel without a background.
    static DocumentDesc make();
    // Depth-first search by name (nullptr if missing).
    const ElementDesc* find(std::string_view name) const;
};

struct StyleSheetDesc {
    int version = 1;
    std::vector<std::pair<std::string, Color>> tokens;
    std::vector<StyleClass> classes;
    std::vector<std::pair<std::string, AssetId>> icons;  // rich text <icon=name>: gamepad buttons, currencies
    std::vector<AnimationDesc> animations;
    bool operator==(const StyleSheetDesc&) const = default;
};

// ============================================================================ files

nlohmann::ordered_json toJson(const DocumentDesc& doc);
nlohmann::ordered_json toJson(const StyleSheetDesc& sheet);
nlohmann::ordered_json toJson(const ElementDesc& element);
nlohmann::ordered_json toJson(const StyleProps& style);
nlohmann::ordered_json toJson(const AnimationDesc& animation);
bool fromJson(const nlohmann::ordered_json& j, AnimationDesc& out, std::vector<std::string>* warnings = nullptr);
// Unknown keys are ignored, bad values keep their defaults; `warnings` gets what was wrong.
bool fromJson(const nlohmann::ordered_json& j, DocumentDesc& out, std::vector<std::string>* warnings = nullptr);
bool fromJson(const nlohmann::ordered_json& j, StyleSheetDesc& out, std::vector<std::string>* warnings = nullptr);
bool fromJson(const nlohmann::ordered_json& j, ElementDesc& out, std::vector<std::string>* warnings = nullptr);
bool fromJson(const nlohmann::ordered_json& j, StyleProps& out, std::vector<std::string>* warnings = nullptr);

bool readDocument(const std::filesystem::path& file, DocumentDesc& out, std::string* error = nullptr, std::vector<std::string>* warnings = nullptr);
bool writeDocument(const std::filesystem::path& file, const DocumentDesc& doc, std::string* error = nullptr);
bool readStyleSheet(const std::filesystem::path& file, StyleSheetDesc& out, std::string* error = nullptr);
bool writeStyleSheet(const std::filesystem::path& file, const StyleSheetDesc& sheet, std::string* error = nullptr);

// FNV-1a of an element name: what UiClicked.element and the generated C# constants hold.
uint32_t elementHash(std::string_view name);

// The look of every type before any class (Button: a gray box with centered white text, ...).
const StyleRule& builtinTypeStyle(ElementType type);

}  // namespace me::ui
