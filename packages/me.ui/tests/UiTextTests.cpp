// UI text tests: localization by keys (string tables, "@key" texts, keys in bindings, localized strings that hold
// bindings, language fallback), rich text and multi-line text fields.
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/testing/Check.h"
#include "me/ui/UiInstance.h"
#include "me/ui/UiLocalization.h"
#include "me/ui/UiRichText.h"
#include "UiTestSupport.h"

using namespace me::ui;
using namespace me::ui::testing;

namespace {

StringTable table(const char* code, std::vector<std::pair<std::string, std::string>> strings) {
    StringTable t;
    t.code = code;
    for (auto& [k, v] : strings) t.strings[k] = v;
    return t;
}

void testLocalization() {
    Localization& loc = Localization::instance();
    loc.setTables({table("en", {{"menu.play", "Play"}, {"menu.quit", "Quit"}, {"hud.hp", "HP {Health.current}"}, {"opt.low", "Low"}, {"ph", "Name"}}),
                   table("pl", {{"menu.play", "Graj"}, {"hud.hp", "PŻ {Health.current}"}, {"opt.low", "Niska"}}),
                   table("pt-BR", {{"menu.play", "Jogar"}})});
    loc.setLanguage("pl-PL");  // no table for the region: the language
    CHECK(loc.fallback() == "en");
    CHECK(loc.get("menu.play") == "Graj");
    CHECK(loc.get("menu.quit") == "Quit");  // not translated: the fallback
    CHECK(loc.get("menu.missing") == "menu.missing");
    CHECK(std::find(loc.missing().begin(), loc.missing().end(), "menu.missing") != loc.missing().end());
    CHECK(localize("@menu.play") == "Graj" && localize("@@menu") == "@menu" && localize("plain") == "plain" && localize("@") == "@");
    loc.setLanguage("pt");  // only a regional table
    CHECK(loc.get("menu.play") == "Jogar");

    // the file format
    StringTable read;
    std::string error;
    CHECK(fromJson(ojson::parse(R"({"code": "de", "name": "Deutsch", "strings": {"a": "B", "n": 3}})"), read, &error));
    CHECK(read.code == "de" && read.name == "Deutsch" && read.strings.size() == 1 && read.strings["a"] == "B");
    CHECK(!fromJson(ojson::parse(R"({"code": "de"})"), read, &error) && !error.empty());
    StringTable back;
    CHECK(fromJson(toJson(read), back) && back.strings == read.strings);

    // documents: keys in texts, bindings, options, placeholders, code
    loc.setLanguage("pl");
    TestResources res;
    auto doc = parse(R"({"root": {"type": "Panel", "name": "Root", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
        {"type": "Button", "name": "Play", "text": "@menu.play"},
        {"type": "Text", "name": "Hp", "text": "@hud.hp"},
        {"type": "Text", "name": "Mixed", "bind": {"text": "{@menu.play}: {$n}"}},
        {"type": "Text", "name": "Pick", "bind": {"text": "{$won ? @menu.play : @menu.quit}"}},
        {"type": "Text", "name": "At", "text": "@@home"},
        {"type": "Dropdown", "name": "Quality", "options": ["@opt.low", "High"]},
        {"type": "InputField", "name": "Field", "text": "@not.a.key", "placeholder": "@ph"}
      ]}})");
    UiInstance ui;
    ui.load(doc, res);
    ui.setView(1920, 1080);
    MapScope game;
    game.values["Health.current"] = Value::num(42);
    ui.setVar("n", Value::num(3));
    ui.update(0.0f, &game);
    auto text = [&](const char* name) { return ui.node(ui.find(name)).text; };
    CHECK(text("Play") == "Graj");
    CHECK(text("Hp") == "PŻ 42");  // a localized string with a binding
    CHECK(text("Mixed") == "Graj: 3");
    CHECK(text("Pick") == "Quit");
    CHECK(text("At") == "@home");
    CHECK(ui.displayText(ui.find("Quality")) == "Niska");
    CHECK(text("Field") == "@not.a.key");  // what a player types is never a key
    game.values["Health.current"] = Value::num(41);
    ui.update(0.0f, &game);
    CHECK(text("Hp") == "PŻ 41");

    // another language: every text follows at the next update
    loc.setLanguage("en");
    ui.update(0.0f, &game);
    CHECK(text("Play") == "Play" && text("Hp") == "HP 41" && ui.displayText(ui.find("Quality")) == "Low");
    CHECK(ui.layoutDirty());  // widths change with the language

    // from code: a key follows the language, a plain text stops following it
    const int play = ui.find("Play");
    ui.setText(play, "@menu.quit");
    CHECK(text("Play") == "Quit");
    loc.setLanguage("pl");
    ui.update(0.0f, &game);
    CHECK(text("Play") == "Quit");  // pl has no menu.quit: the fallback
    ui.setText(play, "Start");
    loc.setLanguage("en");
    ui.update(0.0f, &game);
    CHECK(text("Play") == "Start");

    // C# Loc.Get with values
    loc.setTables({table("en", {{"shop.price", "Costs {$gold} gold ({@shop.tax})"}, {"shop.tax", "tax {$tax:%}"}})});
    CHECK(formatLocalized("shop.price", {{"gold", "30"}, {"tax", "0.05"}}) == "Costs 30 gold (tax 5%)");
    loc.clear();
    loc.setLanguage("");
}

// Glyphs are half the font size wide (TestResources), lines as high as the font.
void testRichTextLayout() {
    TestResources res;
    res.images[7] = {64, 32};  // a 2:1 icon
    TextLayoutParams p;
    p.size = 20.0f;
    p.rich = true;
    p.token = [](std::string_view name, Color& out) {
        if (name != "accent") return false;
        out = {0, 0, 1, 1};
        return true;
    };
    p.icon = [](std::string_view name) -> AssetId { return name == "coin" ? 7 : 0; };
    TextLayout l;

    layoutText("a <b>bold</b> <color=#ff0000>red</color> <color=$accent>tok</color>", p, res, l);
    CHECK(l.text == "a bold red tok");
    CHECK(l.lines.size() == 1 && near(l.size.x, 14 * 10 + 20 * 0.04f));  // 14 characters; faux bold is a little wider
    bool bold = false, red = false, token = false;
    for (const TextRun& r : l.runs) {
        const std::string t = l.text.substr(r.begin, r.end - r.begin);
        if (t == "bold") bold = (r.flags & kRunFauxBold) != 0 && (r.flags & kRunBold) != 0;
        if (t == "red") red = r.hasColor && r.color.r == 1.0f;
        if (t == "tok") token = r.hasColor && r.color.b == 1.0f;
    }
    CHECK(bold && red && token);

    // literal '<', unknown tags, unclosed and stray tags
    layoutText("1 << 2, <3, <wave>x</wave>, </b>, <color=nope>c", p, res, l);
    CHECK(l.text == "1 < 2, <3, <wave>x</wave>, </b>, <color=nope>c");
    CHECK(stripRichText("<i>it<u>al</u></i>ic<<") == "italic<");
    CHECK(escapeRichText("<b>x") == "<<b>x");

    // sizes: absolute and relative; the line is as high as its biggest run and they share a baseline
    layoutText("x<size=40>Y</size><size=50%>z</size>", p, res, l);
    CHECK(l.runs.size() == 3 && l.runs[1].size == 40.0f && l.runs[2].size == 10.0f);
    CHECK(near(l.lines[0].height, 40.0f) && near(l.lines[0].baseline, 32.0f));
    CHECK(near(l.runs[1].x, 10.0f) && near(l.runs[2].x, 30.0f));

    // icons: as high as the text, their own width; by name or by id; unknown ones show nothing
    layoutText("50<icon=coin> <icon=0000000000000007><icon=nothing>", p, res, l);
    CHECK(l.runs.size() >= 3);
    int icons = 0;
    for (const TextRun& r : l.runs)
        if (r.icon == 7) {
            ++icons;
            CHECK(near(r.iconSize.x, 40.0f) && near(r.iconSize.y, 20.0f));
        }
    CHECK(icons == 2);
    CHECK(near(l.size.x, 20 + 40 + 10 + 40));

    // wrapping across styles: "<b>He</b>llo" is one word
    p.wrapWidth = 80.0f;
    layoutText("abcd <b>He</b>llo", p, res, l);
    CHECK(l.lines.size() == 2);
    CHECK(l.text.substr(l.lines[1].begin, l.lines[1].end - l.lines[1].begin) == "Hello");
    CHECK(near(l.lines[0].width, 40.0f));  // the blank after "abcd" does not count
    p.wrapWidth = 70.0f;
    // a word longer than a line breaks between characters
    layoutText("abcdefghij", p, res, l);
    CHECK(l.lines.size() == 2 && l.lines[0].end == 7);
    // '\n' breaks, empty lines keep their height
    p.wrapWidth = 0.0f;
    layoutText("one\n\nthree", p, res, l);
    CHECK(l.lines.size() == 3 && near(l.size.y, 60.0f) && l.lines[2].begin == 5);
    // line spacing and alignment
    p.lineSpacing = 1.5f;
    p.align = TextAlign::Right;
    p.alignWidth = 100.0f;
    layoutText("ab\nabcd", p, res, l);
    CHECK(near(l.size.y, 60.0f) && near(l.lines[0].x, 80.0f) && near(l.lines[1].x, 60.0f));
    CHECK(near(l.lines[1].baseline, 30.0f + 5.0f + 16.0f));
    p.lineSpacing = 1.0f;
    p.align = TextAlign::Left;
    p.alignWidth = 0.0f;

    // carets and links
    layoutText("go <link=north>north</link> now", p, res, l);
    CHECK(l.links.size() == 1 && l.links[0] == "north");
    CHECK(l.linkAt({35, 10}) == 0 && l.linkAt({5, 10}) == -1 && l.linkAt({35, 30}) == -1);
    CHECK(near(l.caretX(4, res), 40.0f));
    CHECK(l.caretAt({41, 5}, res) == 4 && l.caretAt({44, 5}, res) == 4 && l.caretAt({46, 5}, res) == 5);
    CHECK(l.caretAt({500, 5}, res) == static_cast<uint32_t>(l.text.size()));

    // plain text: tags are text
    p.rich = false;
    layoutText("<b>x</b>", p, res, l);
    CHECK(l.text == "<b>x</b>" && l.runs.size() == 1 && l.runs[0].flags == 0);
}

void testRichTextElements() {
    TestResources res;
    res.images[7] = {32, 32};
    auto sheet = std::make_shared<StyleSheetDesc>();
    sheet->icons.push_back({"coin", 7});
    res.sheets[3] = sheet;
    auto doc = parse(R"({"styleSheets": ["0000000000000003"], "tokens": {"link": "#00ff00"},
      "root": {"type": "Panel", "name": "Root", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
        {"type": "Text", "name": "Rich", "richText": true, "text": "<b>Gold</b> <icon=coin>", "layout": {"position": [0, -300], "size": ["auto", "auto"]},
         "style": {"fontSize": 20}},
        {"type": "Text", "name": "Chat", "richText": true, "bind": {"text": "<b>{$player}</b>: {$line}"}},
        {"type": "Text", "name": "Plain", "bind": {"text": "{$line}"}},
        {"type": "Text", "name": "Quest", "richText": true, "text": "Go to <link=bridge>the bridge</link>.",
         "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "size": [400, 40]}, "style": {"fontSize": 20, "verticalAlign": "top"}}
      ]}})");
    // round trip of the new fields
    ojson j = toJson(*doc);
    DocumentDesc back;
    CHECK(fromJson(j, back) && back == *doc && back.root.children[0].richText);
    StyleSheetDesc sheetBack;
    CHECK(fromJson(toJson(*sheet), sheetBack) && sheetBack.icons == sheet->icons);

    UiInstance ui;
    Recorder rec;
    ui.setHost(&rec);
    ui.load(doc, res);
    ui.setView(1920, 1080);
    ui.setVar("player", Value::str("<i>Mallory"));
    ui.setVar("line", Value::str("a < b"));
    ui.update(0.0f, nullptr);
    ui.layout();
    // auto size from the rich layout: "Gold" (faux bold) + blank + a square icon as high as the text
    const Rect rich = rectOf(ui, "Rich");
    CHECK(near(rich.w, 5 * 10 + 20 * 0.04f + 20) && near(rich.h, 20));
    CHECK(ui.icon("coin") == 7);
    // what bindings insert cannot add tags in rich text; plain text stays as it is
    CHECK(ui.node(ui.find("Chat")).text == "<b><<i>Mallory</b>: a << b");
    CHECK(ui.node(ui.find("Plain")).text == "a < b");
    Vec2 origin;
    const TextLayout& chat = ui.labelLayout(ui.find("Chat"), origin);
    CHECK(chat.text == "<i>Mallory: a < b");

    // a link: hover, then a click on it sends its id
    const int quest = ui.find("Quest");
    const TextLayout& q = ui.labelLayout(quest, origin);
    CHECK(q.links.size() == 1 && near(origin.x, 0) && near(origin.y, 0));
    UiInputFrame f = at(80, 10);  // over "the bridge" (x 60..160)
    ui.processInput(f);
    CHECK(ui.hoveredLinkNode() == quest && ui.hoveredLink() == 0);
    f.pressed = f.down = true;
    UiInputResult r = ui.processInput(f);
    CHECK(r.pointerOver);
    f.pressed = f.down = false;
    f.released = true;
    ui.processInput(f);
    CHECK(rec.has("link bridge"));
    // pressed on the link, released elsewhere: nothing
    rec.log.clear();
    f = at(80, 10);
    f.pressed = f.down = true;
    ui.processInput(f);
    f = at(20, 10);
    f.released = true;
    ui.processInput(f);
    CHECK(!rec.has("link bridge") && ui.hoveredLinkNode() == -1);
}

// Multi-line text fields: Enter makes lines, Ctrl+Enter submits, lines wrap, Up / Down / Home / End by lines, the
// pointer places the caret and drags a selection, a double click selects a word, the wheel and the caret scroll.
void testMultilineField() {
    TestResources res;  // glyphs 10 wide at font size 20, lines 20 high
    auto doc = parse(R"({"scaler": {"mode": "constantSize", "scale": 1},
      "root": {"type": "Panel", "name": "Root", "layout": {"anchorMin": [0, 0], "anchorMax": [1, 1], "size": [0, 0]}, "children": [
        {"type": "InputField", "name": "Notes", "multiline": true, "style": {"fontSize": 20},
         "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "size": [100, 60]}},
        {"type": "InputField", "name": "Line", "style": {"fontSize": 20},
         "layout": {"anchorMin": [0, 0], "anchorMax": [0, 0], "pivot": [0, 0], "position": [0, 100], "size": [100, 40]}}
      ]}})");
    CHECK(doc && doc->root.children[0].multiline);
    Recorder rec;
    UiInstance ui;
    ui.setHost(&rec);
    ui.load(doc, res);
    ui.setView(800, 600);
    ui.layout();
    const int notes = ui.find("Notes");
    clickOn(ui, "Notes");
    CHECK(ui.focused() == notes);
    auto& n = ui.node(notes);
    UiInputFrame f;
    f.typed = "ab";
    ui.processInput(f);
    f = {};
    f.enter = true;  // a new line, not a submit
    ui.processInput(f);
    f = {};
    f.typed = "cdef";
    ui.processInput(f);
    CHECK(n.text == "ab\ncdef" && !rec.has("submit Notes"));
    f = {};
    f.enter = f.ctrl = true;
    ui.processInput(f);
    CHECK(rec.has("submit Notes") && n.text == "ab\ncdef");
    // pasted line breaks stay (CR LF too); tabs are blanks
    f = {};
    f.paste = true;
    f.clipboard = "\r\nx\ty";
    ui.processInput(f);
    CHECK(n.text == "ab\ncdef\nx y");
    // Up keeps the x it started at: from the end of "x y" (x 30) up to "cdef" (after "cde"), then to "ab" (its end)
    f = {};
    f.lineUp = true;
    ui.processInput(f);
    CHECK(n.caret == 6);
    ui.processInput(f);
    CHECK(n.caret == 2);
    f = {};
    f.lineDown = true;
    ui.processInput(f);
    CHECK(n.caret == 6);  // back to x 30, not x 20
    // Home / End: of the line; Ctrl: of the text
    f = {};
    f.home = true;
    ui.processInput(f);
    CHECK(n.caret == 3);
    f = {};
    f.end = f.shift = true;
    ui.processInput(f);
    CHECK(n.caret == 7 && n.anchor == 3);
    f = {};
    f.home = f.ctrl = true;
    ui.processInput(f);
    CHECK(n.caret == 0 && n.anchor == 0);
    // wrapping at the field's width: "0123456789abcdef" is 16 characters, 10 fit a line
    ui.setText(notes, "0123456789abcdef");
    ui.focus(-1);
    ui.focus(notes);
    Vec2 origin;
    const TextLayout& wrapped = ui.fieldLayout(notes, origin);
    CHECK(wrapped.lines.size() == 2 && wrapped.lines[1].begin == 10);
    // the pointer: a click on the second line, 3 characters in; a drag selects; Shift extends
    UiInputFrame p = at(30, 25);
    p.pressed = p.down = true;
    ui.processInput(p);
    CHECK(n.caret == 13 && n.anchor == 13);
    p = at(50, 5);
    p.down = true;
    ui.processInput(p);
    CHECK(n.caret == 5 && n.anchor == 13);
    p.down = false;
    p.released = true;
    ui.processInput(p);
    // a double click selects a word
    ui.setText(notes, "one two three");
    p = at(1, 1);
    p.dt = 1.0f;
    ui.processInput(p);
    for (int k = 0; k < 2; ++k) {
        UiInputFrame c = at(55, 5);  // inside "two"
        c.dt = 0.05f;
        c.pressed = c.down = true;
        ui.processInput(c);
        c.pressed = c.down = false;
        c.released = true;
        ui.processInput(c);
    }
    CHECK(n.anchor == 4 && n.caret == 7);
    // more lines than fit: the caret's line scrolls into view; the wheel scrolls
    ui.setText(notes, "1\n2\n3\n4\n5\n6");
    f = {};
    f.end = f.ctrl = true;
    ui.processInput(f);
    CHECK(near(n.scroll.y, 60.0f));  // 6 lines of 20 in a 60 high field
    UiInputFrame w = at(50, 30);
    w.wheel.y = 1.0f;
    ui.processInput(w);
    CHECK(near(n.scroll.y, 0.0f));

    // a one-line field: the caret keeps in view horizontally, a click maps through the scroll
    const int line = ui.find("Line");
    clickOn(ui, "Line");
    f = {};
    f.typed = "abcdefghijklmno";  // 150 wide in a 100 wide field
    ui.processInput(f);
    auto& l = ui.node(line);
    CHECK(near(l.scroll.x, 52.0f));
    p = at(8, 120);  // 8 + 52 = 60: after "abcdef"
    p.pressed = p.down = true;
    ui.processInput(p);
    CHECK(l.caret == 6);
    f = {};
    f.enter = true;
    ui.processInput(f);
    CHECK(rec.has("submit Line") && l.text.find('\n') == std::string::npos);
}

}  // namespace

void runTextTests() {
    testLocalization();
    testRichTextLayout();
    testRichTextElements();
    testMultilineField();
}
