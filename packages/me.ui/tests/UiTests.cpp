// UI tests (no window, no ImGui: text is measured with fixed-width glyphs): the file format
// round trip, expressions and text templates, the scaler, layout (anchors and stretching, rows,
// columns, grow, justify, grids, wrapping, auto sizes, scrolling), the style cascade (types,
// classes, sheets, tokens, states), input (hover, click, toggle, slider drag, dropdowns, text
// fields with selection and clipboard shortcuts, Tab, navigation, cancel, scroll wheel) and
// actions, bindings, templates and lists.
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <optional>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/core/Input.h"
#include "me/core/Performance.h"
#include "me/ui/UiChart.h"
#include "me/ui/UiExpression.h"
#include "me/ui/UiInstance.h"
#include "me/ui/UiModel.h"
#include "me/testing/Check.h"

using namespace me::ui;
using ojson = nlohmann::ordered_json;

namespace {

bool near(float a, float b, float eps = 0.01f) { return std::fabs(a - b) <= eps; }

// Every glyph is half the font size wide, lines are the font size high.
class TestResources final : public UiResources {
public:
    Vec2 measureText(AssetId, float size, std::string_view text, float wrapWidth) override {
        std::vector<std::string_view> lines;
        wrapLines(0, size, text, wrapWidth, lines);
        float w = 0;
        for (auto l : lines) w = std::max(w, size * 0.5f * static_cast<float>(l.size()));
        return {w, size * static_cast<float>(lines.size())};
    }
    void wrapLines(AssetId, float size, std::string_view text, float wrapWidth, std::vector<std::string_view>& out) override {
        out.clear();
        if (wrapWidth <= 0) {
            UiResources::wrapLines(0, size, text, 0, out);
            return;
        }
        const size_t perLine = std::max<size_t>(1, static_cast<size_t>(wrapWidth / (size * 0.5f)));
        for (size_t i = 0; i < text.size(); i += perLine) out.push_back(text.substr(i, perLine));
        if (out.empty()) out.push_back({});
    }
    float lineHeight(AssetId, float size) override { return size; }
    std::shared_ptr<const DocumentDesc> document(AssetId id) override {
        auto it = docs.find(id);
        return it == docs.end() ? nullptr : it->second;
    }
    std::shared_ptr<const StyleSheetDesc> styleSheet(AssetId id) override {
        auto it = sheets.find(id);
        return it == sheets.end() ? nullptr : it->second;
    }
    std::map<AssetId, std::shared_ptr<const DocumentDesc>> docs;
    std::map<AssetId, std::shared_ptr<const StyleSheetDesc>> sheets;
};

struct Recorder final : UiHost {
    std::vector<std::string> log;
    void emit(UiInstance& ui, int node, const ActionDesc& a, ExpressionScope*) override {
        log.push_back("emit " + a.value + " from " + ui.node(node).desc.name);
    }
    void close(UiInstance&) override { log.push_back("close"); }
    void signal(UiInstance& ui, SignalKind kind, int node) override {
        static const char* names[] = {"click", "change", "submit", "cancel"};
        log.push_back(std::string(names[static_cast<int>(kind)]) + " " + (node >= 0 ? ui.node(node).desc.name : std::string("-")));
    }
    void pointer(UiInstance& ui, const UiPointerEvent& e) override {
        auto name = [&](int n) { return n >= 0 ? ui.node(n).desc.name : std::string("-"); };
        switch (e.kind) {
            case PointerKind::Enter: log.push_back("enter " + name(e.node)); break;
            case PointerKind::Exit: log.push_back("exit " + name(e.node)); break;
            case PointerKind::Down: log.push_back("down" + std::to_string(e.button) + " " + name(e.node)); break;
            case PointerKind::Up: log.push_back("up" + std::to_string(e.button) + " " + name(e.node) + " from " + name(e.pressed)); break;
        }
    }
    bool has(const std::string& s) const { return std::find(log.begin(), log.end(), s) != log.end(); }
    int count(const std::string& s) const { return static_cast<int>(std::count(log.begin(), log.end(), s)); }
};

std::shared_ptr<DocumentDesc> parse(const char* json) {
    auto d = std::make_shared<DocumentDesc>();
    std::vector<std::string> warnings;
    if (!fromJson(ojson::parse(json), *d, &warnings)) return nullptr;
    for (const auto& w : warnings) std::printf("  warning: %s\n", w.c_str());
    return d;
}

Rect rectOf(const UiInstance& ui, const char* name) { return ui.node(ui.find(name)).rect; }

// A frame of input with the pointer at (x, y).
UiInputFrame at(float x, float y) {
    UiInputFrame f;
    f.hasPointer = true;
    f.pointer = {x, y};
    return f;
}

// A full click (press, then release) at the center of an element.
void clickOn(UiInstance& ui, const char* name) {
    const Vec2 c = rectOf(ui, name).center();
    UiInputFrame f = at(c.x, c.y);
    ui.processInput(f);
    f.pressed = f.down = true;
    ui.processInput(f);
    f.pressed = f.down = false;
    f.released = true;
    ui.processInput(f);
}

// ---------------------------------------------------------------- tests

void testColorsAndJson() {
    Color c;
    CHECK(parseColor("#ff8000", c) && near(c.r, 1) && near(c.g, 128 / 255.0f) && near(c.b, 0) && near(c.a, 1));
    CHECK(parseColor("#0f08", c) && near(c.g, 1) && near(c.a, 136 / 255.0f));
    CHECK(!parseColor("ff8000", c) && !parseColor("#12345", c));
    CHECK(colorToString(Color{1, 0, 0, 1}) == "#ff0000");
    CHECK(colorToString(Color{0, 0, 1, 0.5f}) == "#0000ff80");

    DocumentDesc d = DocumentDesc::make();
    d.scaler.reference = {1280, 720};
    d.tokens.push_back({"accent", Color{1, 0, 0, 1}});
    StyleClass cls;
    cls.name = "title";
    cls.rule.normal.fontSize = 48.0f;
    cls.rule.hover.color = ColorValue{{}, "accent"};
    d.classes.push_back(cls);
    d.navigation = true;
    d.onCancel.push_back({ActionKind::Close, "", "", 0.3f, {}});
    ElementDesc b = ElementDesc::make(ElementType::Button, "Play");
    b.classes = {"title"};
    b.layout.widthMode = SizeMode::Auto;
    b.layout.size.x = LayoutDesc{}.size.x;  // an auto width keeps no number
    b.onClick.push_back({ActionKind::Emit, "", "Game.Start", 0.3f, {{"Level", "2"}, {"Who", "$document"}}});
    b.onClick.push_back({ActionKind::Flash, "", "hit", 0.5f, {}});
    b.bind.text = "Play {$n}";
    b.bind.classIf = {{"low", "$n < 3"}};
    b.reactions.push_back({"Game.DamageTaken", {{"Entity", "$source"}}, {{ActionKind::Show, "Overlay", "", 0.3f, {}}}});
    b.navDown = "Quit";
    d.root.children.push_back(b);
    ElementDesc dd = ElementDesc::make(ElementType::Dropdown, "Quality");
    dd.value = 2;
    d.root.children.push_back(dd);

    const ojson j = toJson(d);
    DocumentDesc back;
    std::vector<std::string> warnings;
    CHECK(fromJson(j, back, &warnings));
    CHECK(warnings.empty());
    CHECK(back == d);
    // only what differs from the defaults is written
    CHECK(!j["root"]["children"][0]["layout"].contains("anchorMin"));
    CHECK(j["root"]["children"][0]["layout"]["size"][0] == "auto");
    CHECK(j["root"]["children"][0]["on"]["click"][0]["do"] == "emit");

    // bad values keep their defaults and are reported
    warnings.clear();
    DocumentDesc bad;
    CHECK(fromJson(ojson::parse(R"({"root": {"type": "Bogus", "layout": {"container": "spiral", "gap": "x"}, "style": {"background": "red"}}})"), bad,
                   &warnings));
    CHECK(bad.root.type == ElementType::Panel);
    CHECK(bad.root.layout.container == Container::None && bad.root.layout.gap == 0.0f);
    CHECK(warnings.size() >= 3);

    // files
    const auto file = std::filesystem::temp_directory_path() / "me_ui_test.meui";
    std::string error;
    CHECK(writeDocument(file, d, &error));
    DocumentDesc read;
    CHECK(readDocument(file, read, &error) && read == d);
    std::filesystem::remove(file);
}

struct MapScope final : ExpressionScope {
    std::map<std::string, Value> values;
    bool lookup(std::string_view ref, Value& out) override {
        auto it = values.find(std::string(ref));
        if (it == values.end()) return false;
        out = it->second;
        return true;
    }
};

void testExpressions() {
    MapScope s;
    s.values["Health.current"] = Value::num(75);
    s.values["Health.max"] = Value::num(100);
    s.values["$name"] = Value::str("Ana");
    auto eval = [&](const char* text) {
        Expression e;
        std::string err;
        if (!e.parse(text, &err)) std::printf("  parse error: %s\n", err.c_str());
        return e.evaluate(s);
    };
    CHECK(near(static_cast<float>(eval("Health.current / Health.max").number), 0.75f));
    CHECK(eval("1 + 2 * 3").number == 7);
    CHECK(eval("(1 + 2) * 3").number == 9);
    CHECK(eval("-2 + 5").number == 3);
    CHECK(eval("10 % 4").number == 2);
    CHECK(eval("Health.current < 20 ? 'low' : 'ok'").text == "ok");
    CHECK(eval("Health.current >= 75 && !(1 > 2)").number == 1);
    CHECK(eval("clamp(Health.current, 0, 50)").number == 50);
    CHECK(eval("min(3, 1, 2)").number == 1 && eval("max(3, 1, 2)").number == 3);
    CHECK(eval("round(2.345, 2)").number == 2.35 || near(static_cast<float>(eval("round(2.345, 2)").number), 2.35f));
    CHECK(eval("upper($name)").text == "ANA");
    CHECK(eval("'HP ' + Health.current").text == "HP 75");
    CHECK(eval("$name == 'Ana'").number == 1);
    CHECK(eval("Missing.value + 1").number == 1);  // unknown references are 0
    CHECK(eval("1 / 0").number == 0);             // never infinity
    Expression bad;
    std::string err;
    CHECK(!bad.parse("1 +", &err) && !err.empty());
    CHECK(!bad.parse("(1", &err));
    Expression refs;
    refs.parse("Health.current / Health.max + #Volume.value");
    CHECK(refs.references().size() == 3);

    TextTemplate t;
    CHECK(t.parse("HP {Health.current} / {Health.max}") && t.evaluate(s) == "HP 75 / 100");
    CHECK(t.parse("{Health.current / Health.max:%}") && t.evaluate(s) == "75%");
    CHECK(t.parse("{Health.current / 3:1}") && t.evaluate(s) == "25.0");
    CHECK(t.parse("{Health.current / 8}") && t.evaluate(s) == "9.38");
    CHECK(t.parse("{187:t}") && t.evaluate(s) == "3:07");
    CHECK(t.parse("{Health.current < 20 ? 'low' : 'ok'}!") && t.evaluate(s) == "ok!");
    CHECK(t.parse("{{literal}}") && t.evaluate(s) == "{literal}" && t.constant());
    CHECK(!t.parse("broken {1 +"));
    CHECK(formatNumber(3.0) == "3" && formatNumber(2.5) == "2.5" && formatNumber(1.0 / 3.0) == "0.33" && formatNumber(-0.0) == "0");
}

void testScaler() {
    ScalerDesc s;
    s.reference = {1920, 1080};
    s.match = 0.5f;
    CHECK(near(s.factor(1920, 1080), 1.0f));
    CHECK(near(s.factor(3840, 2160), 2.0f));
    CHECK(near(s.factor(960, 540), 0.5f));
    s.match = 0.0f;
    CHECK(near(s.factor(1920, 2160), 1.0f));  // width only
    s.match = 1.0f;
    CHECK(near(s.factor(1920, 2160), 2.0f));  // height only
    s.mode = ScalerDesc::Mode::ConstantSize;
    s.scale = 1.5f;
    CHECK(near(s.factor(800, 600), 1.5f));
}

void testAnchors() {
    TestResources res;
    auto doc = parse(R"({
      "scaler": {"mode": "scaleWithScreen", "reference": [1000, 500], "match": 0},
      "root": {"type": "Panel", "name": "Root", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
        {"type": "Panel", "name": "TopLeft", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [10, 20], "size": [100, 50]}},
        {"type": "Panel", "name": "Center", "layout": {"size": [200, 100]}},
        {"type": "Panel", "name": "BottomRight", "layout": {"anchorMin": [1, 1], "anchorMax": [1, 1], "pivot": [1, 1], "position": [-10, -10], "size": [100, 50]}},
        {"type": "Panel", "name": "TopBar", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 0], "pivot": [0.5, 0], "size": [0, 60], "margin": [20, 0, 20, 0]}},
        {"type": "Panel", "name": "Fill", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "margin": 50, "padding": 10}, "children": [
          {"type": "Panel", "name": "Inner", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}}]},
        {"type": "Panel", "name": "Square", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "size": [80, 10], "aspect": 1}},
        {"type": "Panel", "name": "Limited", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 0], "pivot": [0, 0], "size": [0, 10], "maxSize": [300, 0]}}
      ]}})");
    CHECK(doc != nullptr);
    UiInstance ui;
    ui.load(doc, res);
    ui.setView(2000, 1000);  // twice the reference: scale 2, the same layout
    CHECK(near(ui.scale(), 2.0f));
    CHECK(near(ui.size().x, 1000) && near(ui.size().y, 500));
    ui.layout();
    CHECK(rectOf(ui, "Root") == (Rect{0, 0, 1000, 500}));
    CHECK(rectOf(ui, "TopLeft") == (Rect{10, 20, 100, 50}));
    CHECK(rectOf(ui, "Center") == (Rect{400, 200, 200, 100}));
    CHECK(rectOf(ui, "BottomRight") == (Rect{890, 440, 100, 50}));
    CHECK(rectOf(ui, "TopBar") == (Rect{20, 0, 960, 60}));
    CHECK(rectOf(ui, "Fill") == (Rect{50, 50, 900, 400}));
    CHECK(rectOf(ui, "Inner") == (Rect{60, 60, 880, 380}));  // inside the padding
    CHECK(rectOf(ui, "Square").w == 80 && rectOf(ui, "Square").h == 80);
    CHECK(rectOf(ui, "Limited").w == 300);

    // a wider screen: stretched elements follow, anchored ones keep their size
    ui.setView(1600, 500);  // match 0 (width): scale 1.6
    ui.layout();
    CHECK(near(ui.size().x, 1000) && near(ui.size().y, 312.5f));
    CHECK(rectOf(ui, "BottomRight").y == 312.5f - 10 - 50);
    CHECK(rectOf(ui, "Center").y == (312.5f - 100) / 2);
}

void testContainers() {
    TestResources res;
    auto doc = parse(R"({
      "scaler": {"mode": "constantSize", "scale": 1},
      "root": {"type": "Panel", "name": "Root", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
        {"type": "Panel", "name": "Row", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "size": [500, 100],
            "container": "row", "gap": 10, "padding": 5, "align": "center"}, "children": [
          {"type": "Panel", "name": "A", "layout": {"size": [100, 40]}},
          {"type": "Panel", "name": "B", "layout": {"size": [50, 20], "grow": 1}},
          {"type": "Panel", "name": "C", "layout": {"size": [100, 40], "grow": 3, "alignSelf": "stretch"}},
          {"type": "Panel", "name": "Free", "layout": {"ignoreLayout": true, "anchorMin": [1, 1], "anchorMax": [1, 1], "pivot": [1, 1], "size": [10, 10]}}]},
        {"type": "Panel", "name": "Column", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [0, 200], "size": [200, 400],
            "container": "column", "gap": 4, "justify": "end"}, "children": [
          {"type": "Text", "name": "Label", "text": "abcdefghijklmnopqrst", "layout": {"size": [0, "auto"]}, "style": {"fontSize": 20}},
          {"type": "Panel", "name": "D", "layout": {"size": [80, 30], "alignSelf": "center", "margin": [0, 6, 0, 0]}}]},
        {"type": "Panel", "name": "Spread", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [600, 0], "size": [300, 50],
            "container": "row", "justify": "spaceBetween", "align": "start"}, "children": [
          {"type": "Panel", "name": "S1", "layout": {"size": [50, 50]}},
          {"type": "Panel", "name": "S2", "layout": {"size": [50, 50]}},
          {"type": "Panel", "name": "S3", "layout": {"size": [50, 50]}}]},
        {"type": "Panel", "name": "Grid", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [600, 100], "size": [320, 300],
            "container": "grid", "columns": 3, "gap": 10, "cellSize": [0, 50]}, "children": [
          {"type": "Panel", "name": "G1"}, {"type": "Panel", "name": "G2"}, {"type": "Panel", "name": "G3"}, {"type": "Panel", "name": "G4"}]},
        {"type": "Panel", "name": "Wrap", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [600, 500], "size": [250, 300],
            "container": "wrap", "gap": 10}, "children": [
          {"type": "Panel", "name": "W1", "layout": {"size": [100, 30]}}, {"type": "Panel", "name": "W2", "layout": {"size": [100, 40]}},
          {"type": "Panel", "name": "W3", "layout": {"size": [100, 30]}}]},
        {"type": "Button", "name": "AutoButton", "text": "OK", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [0, 700],
            "size": ["auto", "auto"], "padding": [16, 8, 16, 8]}, "style": {"fontSize": 20}},
        {"type": "Panel", "name": "Fit", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [200, 700],
            "size": ["auto", "auto"], "container": "column", "gap": 5, "padding": 10}, "children": [
          {"type": "Panel", "name": "F1", "layout": {"size": [60, 20]}}, {"type": "Panel", "name": "F2", "layout": {"size": [90, 20]}}]}
      ]}})");
    UiInstance ui;
    ui.load(doc, res);
    ui.setView(1000, 1000);
    ui.layout();
    // Row: 490 inner; A 100 + B 50 + C 100 + gaps 20 = 270, free 220 split 1:3 between B and C
    CHECK(rectOf(ui, "A") == (Rect{5, 30, 100, 40}));  // centered across: (90 - 40) / 2 + 5
    CHECK(near(rectOf(ui, "B").x, 115) && near(rectOf(ui, "B").w, 105));
    CHECK(near(rectOf(ui, "C").x, 230) && near(rectOf(ui, "C").w, 265) && near(rectOf(ui, "C").h, 90));
    CHECK(rectOf(ui, "Free") == (Rect{485, 85, 10, 10}));  // by its anchors, inside the padding
    // Column: the label stretches to 200 and wraps at 20 glyphs of 10 = one line of 200
    const Rect label = rectOf(ui, "Label");
    CHECK(near(label.w, 200) && near(label.h, 20));
    const Rect d = rectOf(ui, "D");
    CHECK(near(d.x, 60) && near(d.w, 80));
    CHECK(near(d.y + d.h, 600));  // justify end: at the bottom of 200..600
    CHECK(near(label.y, 600 - 30 - 6 - 4 - 20));
    // space between
    CHECK(near(rectOf(ui, "S1").x, 600) && near(rectOf(ui, "S2").x, 725) && near(rectOf(ui, "S3").x, 850));
    // grid: cells of (320 - 20) / 3 = 100
    CHECK(rectOf(ui, "G1") == (Rect{600, 100, 100, 50}));
    CHECK(rectOf(ui, "G3") == (Rect{820, 100, 100, 50}));
    CHECK(rectOf(ui, "G4") == (Rect{600, 160, 100, 50}));
    // wrap: two per line in 250
    CHECK(rectOf(ui, "W1") == (Rect{600, 500, 100, 30}));
    CHECK(rectOf(ui, "W2") == (Rect{710, 500, 100, 40}));
    CHECK(rectOf(ui, "W3") == (Rect{600, 550, 100, 30}));
    // auto sizes: "OK" = 20 wide + padding 32; one line of 20 + padding 16
    CHECK(near(rectOf(ui, "AutoButton").w, 52) && near(rectOf(ui, "AutoButton").h, 36));
    CHECK(near(rectOf(ui, "Fit").w, 110) && near(rectOf(ui, "Fit").h, 65));

    // hiding a child gives its room to the others
    ui.setVisible(ui.find("A"), false);
    ui.layout();
    CHECK(near(rectOf(ui, "B").x, 5));
}

void testScrollView() {
    TestResources res;
    auto doc = parse(R"({
      "scaler": {"mode": "constantSize", "scale": 1},
      "root": {"type": "Panel", "name": "Root", "ignorePointer": true, "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
        {"type": "ScrollView", "name": "List", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "size": [200, 100], "container": "column", "gap": 0}}]}})");
    auto item = std::make_shared<DocumentDesc>(DocumentDesc::make());
    item->root = ElementDesc::make(ElementType::Button, "Item");
    item->root.layout.size = {100, 40};
    res.docs[7] = item;
    UiInstance ui;
    ui.load(doc, res);
    ui.setView(800, 600);
    const int list = ui.find("List");
    for (int i = 0; i < 5; ++i) ui.instantiate(7, list, "Item" + std::to_string(i));
    ui.layout();
    CHECK(ui.node(list).children.size() == 5);
    CHECK(near(ui.node(list).contentSize.y, 200));
    Rect track, thumb;
    CHECK(ui.scrollbar(list, track, thumb));
    UiInputFrame wheel = at(50, 50);
    wheel.wheel = {0, -1};  // down
    ui.processInput(wheel);
    ui.layout();
    CHECK(near(ui.node(list).scroll.y, 60));
    CHECK(near(rectOf(ui, "Item0").y, -60));
    wheel.wheel = {0, -10};
    ui.processInput(wheel);
    ui.layout();
    CHECK(near(ui.node(list).scroll.y, 100));  // no further than the end
    // clipped: the first item is above the view and cannot be clicked
    CHECK(ui.hitTest({50, 5}) != ui.find("Item0"));
    // lists: find by path, handles for repeated names, destroy
    const int item3 = ui.find("List/Item3");
    CHECK(item3 >= 0 && ui.resolve(ui.idOf(item3)) == item3);
    ui.destroy(item3);
    CHECK(ui.find("Item3") < 0 && ui.node(list).children.size() == 4);
    ui.clearChildren(list);
    CHECK(ui.node(list).children.empty());
}

void testStyles() {
    TestResources res;
    auto sheet = std::make_shared<StyleSheetDesc>();
    sheet->tokens.push_back({"accent", Color{0, 1, 0, 1}});
    StyleClass button;
    button.name = "Button";  // every button
    button.rule.normal.radius = 12.0f;
    sheet->classes.push_back(button);
    StyleClass primary;
    primary.name = "primary";
    primary.rule.normal.background = ColorValue{{}, "accent"};
    primary.rule.hover.background = ColorValue{Color{1, 1, 1, 1}, ""};
    sheet->classes.push_back(primary);
    res.sheets[42] = sheet;
    auto doc = parse(R"({
      "styleSheets": ["000000000000002a"],
      "tokens": {"accent": "#0000ff"},
      "classes": {"big": {"fontSize": 40}},
      "root": {"type": "Panel", "name": "Root", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
        {"type": "Button", "name": "B", "classes": ["primary", "big"], "layout": {"size": [100, 40]}},
        {"type": "Button", "name": "Inline", "classes": ["primary"], "style": {"background": "#ff0000", "hover": {"color": "#000000"}}, "layout": {"position": [0, 100], "size": [100, 40]}}
      ]}})");
    UiInstance ui;
    ui.load(doc, res);
    ui.setView(1000, 1000);
    ui.update(0.0f, nullptr);
    ui.layout();
    const int b = ui.find("B");
    const ResolvedStyle& s = ui.node(b).target;
    CHECK(s.radius == 12.0f);               // the sheet's Button class
    CHECK(s.background == (Color{0, 0, 1, 1}));  // the document's token wins over the sheet's
    CHECK(s.fontSize == 40.0f);
    CHECK(s.textAlign == TextAlign::Center);  // built-in Button style
    CHECK(ui.node(ui.find("Inline")).target.background == (Color{1, 0, 0, 1}));
    // hover
    const Vec2 c = rectOf(ui, "B").center();
    ui.processInput(at(c.x, c.y));
    ui.update(0.016f, nullptr);
    CHECK(ui.node(b).state & kStateHover);
    CHECK(ui.node(b).target.background == (Color{1, 1, 1, 1}));
    // the transition (built-in 0.08 s) blends toward it
    CHECK(ui.node(b).shown.background != ui.node(b).target.background);
    for (int i = 0; i < 30; ++i) ui.update(0.016f, nullptr);
    CHECK(near(ui.node(b).shown.background.r, 1.0f, 0.02f));
    // disabled
    ui.setEnabled(b, false);
    ui.update(0.0f, nullptr);
    CHECK(near(ui.node(b).target.opacity, 0.45f));
    // classes added by code
    ui.removeClass(b, "big");
    ui.update(0.0f, nullptr);
    CHECK(ui.node(b).target.fontSize == 24.0f);
}

void testInputAndActions() {
    TestResources res;
    auto doc = parse(R"({
      "scaler": {"mode": "constantSize", "scale": 1},
      "variables": {"count": "0"},
      "root": {"type": "Panel", "name": "Root", "ignorePointer": true, "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
        {"type": "Button", "name": "Open", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "size": [100, 40]},
         "on": {"click": [{"do": "show", "target": "Menu"}, {"do": "setVar", "name": "count", "value": "$count + 1"},
                          {"do": "emit", "event": "Game.Opened"}, {"do": "flash", "class": "pulse", "seconds": 0.5}]}},
        {"type": "Panel", "name": "Menu", "visible": false, "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [0, 100], "size": [300, 300]},
         "style": {"background": "#000000"}, "children": [
          {"type": "Toggle", "name": "Music", "text": "Music", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "size": [200, 40]}},
          {"type": "Slider", "name": "Volume", "min": 0, "max": 10, "step": 1, "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [0, 50], "size": [220, 20]}},
          {"type": "Text", "name": "VolumeLabel", "bind": {"text": "Volume {#Volume.value}"}, "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [0, 80]}},
          {"type": "Button", "name": "Close", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [0, 200], "size": [100, 40]},
           "on": {"click": [{"do": "hide", "target": "Menu"}, {"do": "close"}]}}
        ]},
        {"type": "Text", "name": "Count", "bind": {"text": "Opened {$count} times", "classIf": {"many": "$count > 1"}},
         "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [400, 0], "size": [300, 40]}}
      ]}})");
    Recorder rec;
    UiInstance ui;
    ui.setHost(&rec);
    ui.load(doc, res);
    ui.setView(1000, 1000);
    ui.update(0.0f, nullptr);
    ui.layout();
    const int menu = ui.find("Menu");
    CHECK(!ui.isShown(menu));
    CHECK(ui.hitTest({50, 20}) == ui.find("Open"));
    CHECK(ui.hitTest({500, 500}) < 0);  // the root does not take the pointer
    clickOn(ui, "Open");
    CHECK(ui.isShown(menu));
    CHECK(rec.has("emit Game.Opened from Open") && rec.has("click Open"));
    CHECK(ui.hasClass(ui.find("Open"), "pulse"));
    ui.update(0.6f, nullptr);
    CHECK(!ui.hasClass(ui.find("Open"), "pulse"));  // the flash ran out
    CHECK(ui.node(ui.find("Count")).text == "Opened 1 times");
    clickOn(ui, "Open");
    ui.update(0.0f, nullptr);
    CHECK(ui.node(ui.find("Count")).text == "Opened 2 times" && ui.hasClass(ui.find("Count"), "many"));
    ui.layout();

    // toggle
    clickOn(ui, "Music");
    CHECK(ui.node(ui.find("Music")).checked && rec.has("change Music"));
    // slider: press at 75 %, drag to the end
    const Rect s = rectOf(ui, "Volume");
    UiInputFrame f = at(s.x + 10 + (s.w - 20) * 0.75f, s.center().y);
    f.pressed = f.down = true;
    ui.processInput(f);
    CHECK(near(ui.node(ui.find("Volume")).value, 8.0f));  // 7.5 snapped to the step
    f.pressed = false;
    f.pointer.x = s.right() + 50;
    ui.processInput(f);
    CHECK(near(ui.node(ui.find("Volume")).value, 10.0f));
    f.down = false;
    f.released = true;
    ui.processInput(f);
    ui.update(0.0f, nullptr);
    CHECK(ui.node(ui.find("VolumeLabel")).text == "Volume 10");
    // the clicks inside the menu panel are the UI's
    CHECK(ui.processInput(at(250, 350)).pointerOver);
    // close
    ui.layout();
    clickOn(ui, "Close");
    CHECK(!ui.isShown(menu) && rec.has("close"));
}

void testTextField() {
    TestResources res;
    auto doc = parse(R"({
      "scaler": {"mode": "constantSize", "scale": 1},
      "root": {"type": "Panel", "name": "Root", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
        {"type": "InputField", "name": "Name", "maxLength": 5, "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "size": [200, 40]},
         "on": {"submit": [{"do": "setText", "target": "Echo", "text": "Hi {#Name.text}"}]}},
        {"type": "InputField", "name": "Password", "password": true, "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [0, 50], "size": [200, 40]}},
        {"type": "Text", "name": "Echo", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [0, 100]}}
      ]}})");
    Recorder rec;
    UiInstance ui;
    ui.setHost(&rec);
    ui.load(doc, res);
    ui.setView(800, 600);
    ui.layout();
    clickOn(ui, "Name");
    const int name = ui.find("Name");
    CHECK(ui.focused() == name);
    UiInputFrame f;
    f.typed = "Zażółć";  // only 5 characters fit (whole UTF-8 characters)
    CHECK(ui.processInput(f).keyboardCaptured);
    CHECK(ui.node(name).text == "Zażół");
    f = {};
    f.backspace = true;
    ui.processInput(f);
    CHECK(ui.node(name).text == "Zażó");
    f = {};
    f.home = true;
    ui.processInput(f);
    f = {};
    f.del = true;
    ui.processInput(f);
    CHECK(ui.node(name).text == "ażó");
    f = {};
    f.enter = true;
    ui.processInput(f);
    CHECK(rec.has("submit Name") && ui.node(ui.find("Echo")).text == "Hi ażó");
    // Tab: the next field
    f = {};
    f.tab = true;
    ui.processInput(f);
    CHECK(ui.focused() == ui.find("Password"));
    f = {};
    f.typed = "abc";
    ui.processInput(f);
    CHECK(ui.displayText(ui.find("Password")) == "***");
    // Escape: no more typing
    f = {};
    f.escape = true;
    ui.processInput(f);
    CHECK(ui.focused() < 0);
    f = {};
    f.typed = "x";
    CHECK(!ui.processInput(f).keyboardCaptured);
}

// Selection, word jumps, the clipboard shortcuts and AltGr in a text field.
void testTextEditing() {
    TestResources res;
    auto doc = parse(R"({
      "scaler": {"mode": "constantSize", "scale": 1},
      "root": {"type": "Panel", "name": "Root", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
        {"type": "InputField", "name": "Free", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "size": [400, 40]}},
        {"type": "InputField", "name": "Short", "maxLength": 5, "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [0, 50], "size": [200, 40]}},
        {"type": "InputField", "name": "Password", "password": true, "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [0, 100], "size": [200, 40]}}
      ]}})");
    Recorder rec;
    UiInstance ui;
    ui.setHost(&rec);
    ui.load(doc, res);
    ui.setView(800, 600);
    ui.layout();
    // one frame of keys: send(ui, [](UiInputFrame& f) { f.left = true; })
    auto send = [&](auto setup) {
        UiInputFrame f;
        setup(f);
        return ui.processInput(f);
    };
    const int free = ui.find("Free");
    auto& n = ui.node(free);
    auto selected = [&] { return n.text.substr(static_cast<size_t>(std::min(n.anchor, n.caret)), static_cast<size_t>(std::abs(n.anchor - n.caret))); };

    clickOn(ui, "Free");
    send([](UiInputFrame& f) { f.typed = "Zażółć gęślą jaźń"; });
    CHECK(n.text == "Zażółć gęślą jaźń" && n.caret == n.anchor);

    // Shift + arrows select whole characters; arrows without Shift collapse the selection
    send([](UiInputFrame& f) { f.home = true; });
    for (int k = 0; k < 3; ++k) send([](UiInputFrame& f) { f.right = f.shift = true; });
    CHECK(selected() == "Zaż");
    CHECK(send([](UiInputFrame& f) { f.ctrl = f.copy = true; }).copied == std::optional<std::string>("Zaż"));
    send([](UiInputFrame& f) { f.left = true; });
    CHECK(n.caret == 0 && n.anchor == 0);
    send([](UiInputFrame& f) { f.end = f.shift = true; });
    CHECK(selected() == n.text);
    send([](UiInputFrame& f) { f.right = true; });
    CHECK(n.caret == static_cast<int>(n.text.size()) && n.anchor == n.caret);

    // Ctrl + arrows: words (Polish letters are word characters), the word and the spaces after it
    send([](UiInputFrame& f) { f.home = true; });
    send([](UiInputFrame& f) { f.right = f.ctrl = true; });
    CHECK(n.text.substr(0, static_cast<size_t>(n.caret)) == "Zażółć ");
    send([](UiInputFrame& f) { f.right = f.ctrl = true; });
    CHECK(n.text.substr(0, static_cast<size_t>(n.caret)) == "Zażółć gęślą ");
    send([](UiInputFrame& f) { f.right = f.ctrl = f.shift = true; });
    CHECK(selected() == "jaźń" && n.caret == static_cast<int>(n.text.size()));
    send([](UiInputFrame& f) { f.left = f.ctrl = true; });
    CHECK(n.text.substr(0, static_cast<size_t>(n.caret)) == "Zażółć gęślą " && n.anchor == n.caret);
    send([](UiInputFrame& f) { f.left = f.ctrl = f.shift = true; });
    CHECK(selected() == "gęślą ");
    send([](UiInputFrame& f) { f.left = f.ctrl = true; });
    CHECK(n.caret == 0 && n.anchor == 0);
    send([](UiInputFrame& f) { f.left = f.ctrl = true; });  // at the start: stays
    CHECK(n.caret == 0);

    // Ctrl+Backspace / Ctrl+Delete: a word
    send([](UiInputFrame& f) { f.end = true; });
    rec.log.clear();
    send([](UiInputFrame& f) { f.backspace = f.ctrl = true; });
    CHECK(n.text == "Zażółć gęślą " && rec.has("change Free"));
    send([](UiInputFrame& f) { f.backspace = f.ctrl = true; });
    CHECK(n.text == "Zażółć ");
    send([](UiInputFrame& f) { f.home = true; });
    send([](UiInputFrame& f) { f.del = f.ctrl = true; });
    CHECK(n.text.empty());

    // Ctrl+A, then typing replaces everything
    send([](UiInputFrame& f) { f.typed = "abc def"; });
    rec.log.clear();
    send([](UiInputFrame& f) { f.ctrl = f.selectAll = true; });
    CHECK(selected() == "abc def" && !rec.has("change Free"));
    send([](UiInputFrame& f) { f.typed = "x"; });
    CHECK(n.text == "x" && n.caret == 1 && n.anchor == 1);

    // cut, then paste somewhere else; line breaks and tabs paste as spaces
    send([](UiInputFrame& f) { f.typed = "hello world"; });  // "xhello world"
    send([](UiInputFrame& f) { f.home = true; });
    send([](UiInputFrame& f) { f.right = true; });
    send([](UiInputFrame& f) { f.right = f.ctrl = f.shift = true; });
    const UiInputResult cut = send([](UiInputFrame& f) { f.ctrl = f.cut = true; });
    CHECK(cut.copied && *cut.copied == "hello " && n.text == "xworld" && n.caret == 1 && n.anchor == 1);
    send([](UiInputFrame& f) { f.end = true; });
    const std::string clip = *cut.copied;
    send([&](UiInputFrame& f) {
        f.ctrl = f.paste = true;
        f.clipboard = clip;
    });
    CHECK(n.text == "xworldhello ");
    send([](UiInputFrame& f) {
        f.ctrl = f.paste = true;
        f.clipboard = "a\r\nb\tc\x01";
    });
    CHECK(n.text == "xworldhello a b c");
    // Backspace and Delete with a selection remove only the selection
    send([](UiInputFrame& f) { f.left = f.shift = true; });
    send([](UiInputFrame& f) { f.left = f.shift = true; });
    send([](UiInputFrame& f) { f.backspace = true; });
    CHECK(n.text == "xworldhello a b" && n.anchor == n.caret);
    send([](UiInputFrame& f) { f.home = true; });
    send([](UiInputFrame& f) { f.right = f.shift = true; });
    send([](UiInputFrame& f) { f.del = true; });
    CHECK(n.text == "worldhello a b" && n.caret == 0);

    // paste with maxLength: the selection makes room, whole characters only
    clickOn(ui, "Short");
    const int shortField = ui.find("Short");
    auto& s = ui.node(shortField);
    send([](UiInputFrame& f) { f.typed = "abcde"; });
    send([](UiInputFrame& f) {
        f.ctrl = f.paste = true;
        f.clipboard = "Z";
    });
    CHECK(s.text == "abcde");  // full
    send([](UiInputFrame& f) { f.left = f.shift = true; });
    send([](UiInputFrame& f) { f.left = f.shift = true; });
    send([](UiInputFrame& f) {
        f.ctrl = f.paste = true;
        f.clipboard = "żółw";
    });
    CHECK(s.text == "abcżó" && s.caret == static_cast<int>(s.text.size()) && s.anchor == s.caret);

    // a password is not copied; word jumps go to its start / end
    clickOn(ui, "Password");
    auto& p = ui.node(ui.find("Password"));
    send([](UiInputFrame& f) { f.typed = "tajne hasło"; });
    send([](UiInputFrame& f) { f.ctrl = f.selectAll = true; });
    CHECK(!send([](UiInputFrame& f) { f.ctrl = f.copy = true; }).copied);
    CHECK(!send([](UiInputFrame& f) { f.ctrl = f.cut = true; }).copied && p.text == "tajne hasło");
    send([](UiInputFrame& f) { f.end = true; });
    send([](UiInputFrame& f) { f.left = f.ctrl = true; });
    CHECK(p.caret == 0);
    send([](UiInputFrame& f) { f.right = f.ctrl = true; });
    CHECK(p.caret == static_cast<int>(p.text.size()));

    // AltGr comes as Ctrl+Alt: it types the character, no shortcut, no word movement
    clickOn(ui, "Free");
    const std::string before = n.text;
    send([](UiInputFrame& f) {
        f.ctrl = f.alt = f.selectAll = true;
        f.typed = "ą";
    });
    CHECK(n.text == before + "ą" && n.anchor == n.caret && n.caret == static_cast<int>(n.text.size()));
    send([](UiInputFrame& f) { f.ctrl = f.alt = f.backspace = true; });
    CHECK(n.text == before);
}

void testNavigationAndDropdown() {
    TestResources res;
    auto doc = parse(R"({
      "scaler": {"mode": "constantSize", "scale": 1},
      "navigation": true,
      "firstFocus": "Play",
      "onCancel": [{"do": "emit", "event": "Game.Back"}],
      "root": {"type": "Panel", "name": "Root", "ignorePointer": true, "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
        {"type": "Panel", "name": "Menu", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "size": [300, 400], "container": "column", "gap": 10}, "children": [
          {"type": "Button", "name": "Play", "layout": {"size": [200, 40]}},
          {"type": "Dropdown", "name": "Quality", "options": ["Low", "Medium", "High"], "layout": {"size": [200, 40]}},
          {"type": "Slider", "name": "Volume", "min": 0, "max": 1, "layout": {"size": [200, 40]}},
          {"type": "Button", "name": "Quit", "interactable": false, "layout": {"size": [200, 40]}},
          {"type": "Button", "name": "Credits", "layout": {"size": [200, 40]}}]}
      ]}})");
    Recorder rec;
    UiInstance ui;
    ui.setHost(&rec);
    ui.load(doc, res);
    ui.setView(800, 600);
    ui.update(0.0f, nullptr);
    ui.layout();
    UiInputFrame f;
    f.navDown = true;
    CHECK(ui.processInput(f).navigationUsed);
    CHECK(ui.focused() == ui.find("Play"));  // the first press focuses the first control
    ui.processInput(f);
    CHECK(ui.focused() == ui.find("Quality"));
    // open the dropdown, move, pick
    f = {};
    f.submit = true;
    ui.processInput(f);
    CHECK(ui.openDropdown() == ui.find("Quality"));
    f = {};
    f.navDown = true;
    ui.processInput(f);
    ui.processInput(f);
    f = {};
    f.submit = true;
    ui.processInput(f);
    CHECK(ui.openDropdown() < 0 && ui.node(ui.find("Quality")).value == 2.0f && ui.displayText(ui.find("Quality")) == "High");
    CHECK(rec.has("change Quality"));
    // the slider takes left / right
    f = {};
    f.navDown = true;
    ui.processInput(f);
    CHECK(ui.focused() == ui.find("Volume"));
    f = {};
    f.navRight = true;
    ui.processInput(f);
    CHECK(near(ui.node(ui.find("Volume")).value, 0.05f));
    // the disabled button is skipped
    f = {};
    f.navDown = true;
    ui.processInput(f);
    CHECK(ui.focused() == ui.find("Credits"));
    f = {};
    f.submit = true;
    ui.processInput(f);
    CHECK(rec.has("click Credits"));
    f = {};
    f.cancel = true;
    ui.processInput(f);
    CHECK(rec.has("emit Game.Back from Credits") && rec.has("cancel Credits"));
    // the pointer opens the dropdown, a click on an option picks it
    ui.layout();
    clickOn(ui, "Quality");
    CHECK(ui.openDropdown() == ui.find("Quality"));
    const Rect popup = ui.dropdownRect();
    const float itemH = ui.dropdownItemHeight();
    UiInputFrame p = at(popup.x + 10, popup.y + itemH * 0.5f);
    ui.processInput(p);
    p.pressed = p.down = true;
    ui.processInput(p);
    CHECK(ui.openDropdown() < 0 && ui.node(ui.find("Quality")).value == 0.0f);
}

void testTemplatesAndBindings() {
    TestResources res;
    auto card = std::make_shared<DocumentDesc>(DocumentDesc::make());
    card->classes.push_back({"card", {}});
    card->classes.back().rule.normal.borderWidth = 3.0f;
    card->root = ElementDesc::make(ElementType::Panel, "Card");
    card->root.classes = {"card"};
    card->root.layout.size = {100, 60};
    ElementDesc title = ElementDesc::make(ElementType::Text, "Title");
    title.bind.text = "{$title}";
    card->root.children.push_back(title);
    ElementDesc buy = ElementDesc::make(ElementType::Button, "Buy");
    buy.reactions.push_back({"Game.Sold", {{"Item", "$tag"}}, {{ActionKind::SetText, "", "Sold {event.Price}", 0.3f, {}}}});
    card->root.children.push_back(buy);
    res.docs[5] = card;
    auto doc = parse(R"({
      "variables": {"title": "Shop"},
      "root": {"type": "Panel", "name": "Root", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
        {"type": "Template", "name": "First", "template": "0000000000000005"},
        {"type": "ProgressBar", "name": "Hp", "bind": {"value": "Health.current / Health.max", "visible": "Health.max > 0", "text": "{Health.current}"}, "min": 0, "max": 1},
        {"type": "Template", "name": "Loop", "template": "0000000000000009"}
      ]}})");
    // a template that contains itself is refused
    auto loop = std::make_shared<DocumentDesc>(DocumentDesc::make());
    loop->root.type = ElementType::Template;
    loop->root.templateDocument = 9;
    res.docs[9] = loop;
    UiInstance ui;
    ui.load(doc, res);
    ui.setView(1920, 1080);
    CHECK(ui.find("First/Card/Title") >= 0);
    CHECK(!ui.problems().empty());
    MapScope game;
    game.values["Health.current"] = Value::num(30);
    game.values["Health.max"] = Value::num(120);
    ui.update(0.0f, &game);
    const int hp = ui.find("Hp");
    CHECK(near(ui.node(hp).value, 0.25f) && ui.node(hp).text == "30" && ui.isShown(hp));
    CHECK(ui.node(ui.find("Title")).text == "Shop");
    CHECK(ui.node(ui.find("Card")).target.borderWidth == 3.0f);  // the template's class came along
    game.values["Health.max"] = Value::num(0);
    ui.update(0.0f, &game);
    CHECK(!ui.isShown(hp));

    // a list of cards: names repeat, ids are handles, tags tell them apart
    const int root = ui.root();
    std::vector<int> cards;
    for (int i = 0; i < 3; ++i) {
        cards.push_back(ui.instantiate(5, root, "Item" + std::to_string(i)));
        ui.node(cards.back()).tag = 100 + i;
    }
    const int buy1 = ui.find("Item1/Buy");
    CHECK(buy1 >= 0 && ui.tagOf(buy1) == 101);
    CHECK((ui.idOf(buy1) & UiInstance::kHandleBit) != 0);  // "Buy" is not unique any more
    CHECK(ui.resolve(ui.idOf(buy1)) == buy1);
    CHECK(ui.resolve(elementHash("Item2")) == cards[2]);
    // reactions of every copy are known
    size_t sold = 0;
    for (const auto& r : ui.reactions())
        if (ui.reaction(r).event == "Game.Sold") ++sold;
    CHECK(sold == 4);
}

}  // namespace

// A click in a game client: its InputState lives on between frames, and while the UI has the pointer it takes
// the held button away from the game (UiWorld). The release must still reach the UI, and the UI must keep the
// press until then: frames as UiWorld runs them (UiPointerHold), with the window's events (InputState::mouseButton).
static void testClickWithHiddenButton() {
    TestResources res;
    auto doc = parse(R"({"scaler": {"mode": "constantSize", "scale": 1}, "root": {"type": "Panel", "name": "Root", "ignorePointer": true,
      "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
        {"type": "Button", "name": "Guest", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "size": [100, 40]}}]}})");
    Recorder rec;
    UiInstance ui;
    ui.setHost(&rec);
    ui.load(doc, res);
    ui.setView(1000, 1000);
    ui.update(0.0f, nullptr);
    ui.layout();
    me::InputState in;
    in.clear();
    UiPointerHold hold;
    auto frame = [&] {  // what UiWorld::processInput does with the left button
        const bool pressed = in.mousePressed & 1u, released = in.mouseReleased & 1u;
        UiInputFrame f = at(50, 20);
        f.pressed = pressed;
        f.released = released;
        f.down = hold.down((in.mouseButtons & 1u) != 0, pressed, released);
        const UiInputResult r = ui.processInput(f);
        if (r.pointerCaptured && (in.mouseButtons & 1u)) {
            in.mouseButtons &= ~1u;  // hidden from the game
            hold.hidden();
        }
        in.endFrame();
    };
    in.mouseButton(0, true);   // down
    frame();
    CHECK(!(in.mouseButtons & 1u) && !rec.has("click Guest"));  // the game does not see it, no click yet
    frame();                   // held for a few frames
    frame();
    in.mouseButton(0, false);  // up: a release edge although the state no longer had the button
    CHECK(in.mouseReleased & 1u);
    frame();
    CHECK(rec.has("click Guest"));
}

// Every UI document and style sheet in the samples of the engine's packages loads without warnings
// (samples are copied into projects as they are: a typo there is the first thing a user meets).
static void testSampleDocuments() {
    namespace fs = std::filesystem;
    int documents = 0;
    std::error_code ec;
    for (const auto& entry : fs::recursive_directory_iterator(ME_UI_PACKAGES_DIR, fs::directory_options::skip_permission_denied, ec)) {
        const std::string path = entry.path().generic_string();
        if (path.find("/Samples~/") == std::string::npos) continue;
        std::string error;
        if (entry.path().extension() == ".meui") {
            DocumentDesc doc;
            std::vector<std::string> warnings;
            const bool ok = readDocument(entry.path(), doc, &error, &warnings);
            if (!ok || !warnings.empty()) std::printf("  %s: %s %s\n", path.c_str(), error.c_str(), warnings.empty() ? "" : warnings[0].c_str());
            CHECK(ok && warnings.empty());
            ++documents;
        } else if (entry.path().extension() == ".meuss") {
            StyleSheetDesc sheet;
            const bool ok = readStyleSheet(entry.path(), sheet, &error);
            if (!ok) std::printf("  %s: %s\n", path.c_str(), error.c_str());
            CHECK(ok);
            ++documents;
        }
    }
    CHECK(documents >= 5);  // me.ui's and me.auth's samples
}

// Charts: the file format, series bound to performance metrics by name (also ones registered later),
// values pushed or set by code, the window, the element's data in a live document, editor previews.
static void testCharts() {
    ElementDesc e = ElementDesc::make(ElementType::Chart, "FrameChart");
    e.chart.kind = ChartKind::StackedBars;
    e.chart.series = {{"CPU", "Test UI: cpu", {}}, {"Code", "", {Color{1, 0, 0, 1}, ""}}, {"Themed", "", {{}, "chart3"}}};
    e.chart.thresholds = {{16.7f, {}, "60 FPS"}, {33.3f, {{}, "bad"}, ""}};
    e.chart.range = ChartRange::Fixed;
    e.chart.min = 1;
    e.chart.max = 40;
    e.chart.window = 50;
    e.chart.legend = true;
    e.chart.unit = "ms";
    const ojson j = toJson(e);
    CHECK(j["type"] == "Chart" && j["chart"]["kind"] == "stackedBars" && j["chart"]["series"][2]["color"] == "$chart3");
    ElementDesc back;
    std::vector<std::string> warnings;
    CHECK(fromJson(j, back, &warnings) && warnings.empty() && back == e);
    ElementDesc bad;
    CHECK(fromJson(ojson::parse(R"({"type": "Chart", "chart": {"kind": "pie", "window": 99999}})"), bad, &warnings));
    CHECK(bad.chart.window == 1024 && !warnings.empty());
    // series data: a ring of `window` values, the newest last
    ChartData data;
    data.configure(e.chart);
    CHECK(data.series.size() == 3 && data.window == 50 && data.series[0].metric == me::perf::kNoMetric);
    for (int i = 0; i < 60; ++i) data.series[1].push(static_cast<float>(i));
    CHECK(data.series[1].count == 50 && data.series[1].at(0) == 10.0f && data.series[1].at(49) == 59.0f && data.series[1].last == 59.0f);
    const float values[] = {1, 2, 3};
    data.series[2].setData(values);
    CHECK(data.series[2].count == 3 && data.series[2].at(0) == 1.0f && data.series[2].at(2) == 3.0f);
    CHECK(data.find("Code") == 1 && data.find("Missing") == -1 && data.find("New", true) == 3);
    // a metric registered after the document: found on refresh, its newest values copied
    const auto m = me::perf::metric("Test UI: cpu", me::perf::Unit::Milliseconds, me::perf::Kind::Value, "Tests");
    for (int i = 0; i < 5; ++i) {
        me::perf::set(m, i * 2.0);
        me::perf::frame();
    }
    data.refresh();
    CHECK(data.series[0].metric == m && data.series[0].count == 5 && data.series[0].at(4) == 8.0f && data.series[0].at(0) == 0.0f);
    // configure again (an edit in the UI Builder): series made by code stay
    data.configure(e.chart);
    CHECK(data.series.size() == 4 && data.find("New") == 3);
    // in a live document
    auto doc = std::make_shared<DocumentDesc>(DocumentDesc::make());
    doc->root.children.push_back(e);
    TestResources res;
    UiInstance ui;
    ui.load(doc, res);
    const int node = ui.find("FrameChart");
    CHECK(node >= 0 && ui.chart(node) != nullptr && ui.chart(ui.root()) == nullptr);
    ui.update(0.016f, nullptr);
    CHECK(ui.chart(node)->series[0].count == 5);  // bound: refreshed by update()
    CHECK(ui.chart(node)->series[1].count == 0);  // code fills it
    ui.setPreview(true);
    ui.update(0.016f, nullptr);
    CHECK(ui.chart(node)->series[1].count == 50);  // the editor shows sample values
}

// Pointer events (enter / exit, every button down / up with where it began) and layout from code: what a slot
// inventory with drag and drop, tooltips and a dragged icon needs.
static void testPointerEventsAndLayoutFromCode() {
    TestResources res;
    auto doc = parse(R"({
      "scaler": {"mode": "constantSize", "scale": 1},
      "root": {"type": "Panel", "name": "Root", "ignorePointer": true, "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
        {"type": "Panel", "name": "Bag", "style": {"background": "#202020"},
         "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "size": [200, 100]}, "children": [
          {"type": "Button", "name": "A", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "size": [50, 50]}},
          {"type": "Button", "name": "B", "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [60, 0], "size": [50, 50]}}
        ]},
        {"type": "Panel", "name": "Drag", "ignorePointer": true, "style": {"background": "#ffffff"},
         "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [10, 10], "size": [20, 20]}}
      ]}})");
    Recorder rec;
    UiInstance ui;
    ui.setHost(&rec);
    ui.load(doc, res);
    ui.setView(1000, 1000);
    ui.update(0.0f, nullptr);
    ui.layout();
    auto frame = [&](float x, float y, const std::function<void(UiInputFrame&)>& set = {}) {
        UiInputFrame f = at(x, y);
        if (set) set(f);
        ui.processInput(f);
    };

    // enter / exit: any element that takes the pointer (a button, a panel with a background), not one that ignores it
    frame(25, 25);
    CHECK(rec.has("enter A") && ui.pointerNode() == ui.find("A"));
    frame(26, 26);
    CHECK(rec.count("enter A") == 1);  // moving inside an element says nothing
    frame(85, 25);
    CHECK(rec.has("exit A") && rec.has("enter B"));
    frame(150, 80);
    CHECK(rec.has("exit B") && rec.has("enter Bag"));
    frame(500, 500);
    CHECK(rec.has("exit Bag") && ui.pointerNode() < 0);
    Vec2 p;
    CHECK(ui.pointer(p) && p.x == 500 && p.y == 500);

    // a drag with the left button: down on A, up on B (no click: the button went up elsewhere)
    rec.log.clear();
    frame(25, 25, [](UiInputFrame& f) { f.pressed = f.down = true; });
    frame(85, 25, [](UiInputFrame& f) { f.down = true; });
    frame(85, 25, [](UiInputFrame& f) { f.released = true; });
    CHECK(rec.has("down0 A") && rec.has("up0 B from A") && !rec.has("click A") && !rec.has("click B"));
    // a plain click still clicks, with its down and up
    rec.log.clear();
    clickOn(ui, "A");
    CHECK(rec.has("click A") && rec.has("down0 A") && rec.has("up0 A from A"));

    // the right and middle buttons: events, never a click
    rec.log.clear();
    frame(85, 25, [](UiInputFrame& f) { f.otherPressed = 2; });
    frame(85, 25, [](UiInputFrame& f) { f.otherReleased = 2; });
    frame(150, 80, [](UiInputFrame& f) { f.otherPressed = 4; });
    frame(25, 25, [](UiInputFrame& f) { f.otherReleased = 4; });
    CHECK(rec.has("down1 B") && rec.has("up1 B from B") && rec.has("down2 Bag") && rec.has("up2 A from Bag") && !rec.has("click B"));

    // dropped outside everything, and outside the document's view: the press that began here still ends here
    rec.log.clear();
    frame(25, 25, [](UiInputFrame& f) { f.pressed = f.down = true; });
    frame(500, 500, [](UiInputFrame& f) { f.released = true; });
    CHECK(rec.has("up0 - from A"));
    rec.log.clear();
    frame(25, 25, [](UiInputFrame& f) { f.pressed = f.down = true; });
    frame(2000, 25, [](UiInputFrame& f) {
        f.hasPointer = false;
        f.released = true;
    });
    CHECK(rec.has("up0 - from A"));
    Vec2 outside;
    CHECK(!ui.pointer(outside) && outside.x == 2000);
    // a drop here of something dragged from elsewhere: up without a down; a release over nothing says nothing
    rec.log.clear();
    frame(85, 25, [](UiInputFrame& f) { f.released = true; });
    CHECK(rec.has("up0 B from -"));
    rec.log.clear();
    frame(500, 500, [](UiInputFrame& f) { f.released = true; });
    CHECK(rec.count("up0 - from -") == 0);
    // a press without the pointer (another document has it) is not this document's
    frame(25, 25, [](UiInputFrame& f) {
        f.hasPointer = false;
        f.pressed = f.down = true;
    });
    CHECK(!rec.has("down0 A"));

    // the document is hidden / the pointer leaves the view: what it was over is left
    frame(25, 25);
    rec.log.clear();
    ui.resetPointer();
    CHECK(rec.has("exit A") && ui.pointerNode() < 0);

    // layout from code: an element placed by its anchors follows SetPosition / SetSize
    const int drag = ui.find("Drag");
    CHECK(rectOf(ui, "Drag") == (Rect{10, 10, 20, 20}));
    ui.setPosition(drag, {300, 40});
    ui.setSize(drag, {64, 32});
    CHECK(ui.layoutDirty());
    ui.layout();
    CHECK(rectOf(ui, "Drag") == (Rect{300, 40, 64, 32}));
    ui.setPosition(drag, {300, 40});
    ui.setSize(drag, {64, 32});
    CHECK(!ui.layoutDirty());  // the same values: nothing to lay out again
    ui.setSize(drag, {-5, 10});
    ui.layout();
    CHECK(rectOf(ui, "Drag").w == 0 && rectOf(ui, "Drag").h == 10);
    // the dragged icon ignores the pointer: what is under it gets the events
    ui.setPosition(drag, {20, 20});
    ui.setSize(drag, {20, 20});
    ui.layout();
    rec.log.clear();
    frame(25, 25);
    CHECK(rec.has("enter A"));
}

int main() {
    testSampleDocuments();
    testColorsAndJson();
    testExpressions();
    testScaler();
    testAnchors();
    testContainers();
    testScrollView();
    testStyles();
    testInputAndActions();
    testClickWithHiddenButton();
    testPointerEventsAndLayoutFromCode();
    testTextField();
    testTextEditing();
    testNavigationAndDropdown();
    testTemplatesAndBindings();
    testCharts();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
