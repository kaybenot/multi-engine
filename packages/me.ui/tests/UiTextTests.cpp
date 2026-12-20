// UI text tests: localization by keys (string tables, "@key" texts, keys in bindings, localized strings that hold
// bindings, language fallback), rich text and multi-line text fields.
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "me/testing/Check.h"
#include "me/ui/UiInstance.h"
#include "me/ui/UiLocalization.h"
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

}  // namespace

void runTextTests() { testLocalization(); }
