#pragma once
// Text localization by keys (package me.ui). A game's texts live in string tables, one per language:
// Assets/Localization/<code>.json, in the format of the engine's own UI translations:
//
//   {
//     "code": "pl",
//     "name": "Polski",
//     "strings": {
//       "menu.play": "Graj",
//       "hud.health": "PŻ {Health.current} / {Health.max}"
//     }
//   }
//
// Where a text starts with '@' it is a key: an element's text "@menu.play", a dropdown's option, a text
// field's placeholder, Ui.SetText(doc, el, "@menu.play") from code. Templates and expressions read keys
// as references: "{@hud.ammo}: {Weapon.ammo}", "$won ? @result.win : @result.lose". A localized string
// may hold bindings itself ("PŻ {Health.current}"), so word order can differ between languages. "@@" at the
// start is a literal '@'.
//
// A key is looked up in the current language ("pt-BR"), then its base language ("pt"), then the fallback
// language (English, or the first table when there is no English one). A key no table has shows as the key
// itself, so missing strings are easy to see.
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace me::ui {

struct StringTable {
    std::string code;     // "pl", "pt-BR"
    std::string name;     // in the language itself ("Polski"): what a language menu shows
    std::string englishName;
    std::unordered_map<std::string, std::string> strings;
};

// The string tables of the running game (one per process: every world and the editor's previews share it).
// Used from the main thread.
class Localization {
public:
    static Localization& instance();

    // Replaces every table (the project's files were read again). Keeps the current language when there is
    // still a table for it.
    void setTables(std::vector<StringTable> tables);
    void clear();
    const std::vector<StringTable>& tables() const { return tables_; }

    // The language texts are shown in ("" = the fallback). Any code is accepted: a game may pick a language
    // before its table is loaded.
    void setLanguage(std::string code);
    const std::string& language() const { return language_; }
    // The language used when the current one has no string for a key: "en", or the first table.
    const std::string& fallback() const { return fallback_; }

    // The string of a key (without the '@'), or null when no table in the chain has it.
    const std::string* find(std::string_view key) const;
    // find(), or the key itself (recorded in missing()).
    std::string get(std::string_view key) const;
    // Keys that were asked for and are in no table (tools show them), since the last setTables().
    const std::vector<std::string>& missing() const { return missing_; }

    // Grows whenever what keys resolve to may have changed (tables, language): documents compare it to know
    // when to resolve their texts again.
    uint64_t version() const { return version_; }

    // The operating system's UI language as a code ("pl-PL"; "" when unknown).
    static std::string systemLanguage();
    // The table among `tables` that best fits `code`: the code itself, then its base language.
    static int bestMatch(const std::vector<StringTable>& tables, std::string_view code);

private:
    void rebuildChain();

    std::vector<StringTable> tables_;
    std::string language_, fallback_;
    std::vector<const StringTable*> chain_;  // current, base, fallback
    mutable std::vector<std::string> missing_;
    uint64_t version_ = 1;
};

// A text as it is shown: "@key" -> the localized string (or the key), "@@x" -> "@x", anything else as is.
std::string localize(std::string_view text);
// Whether a text is a key ("@menu.play"; not "@@" or a lone "@"). `key` gets the part after the '@'.
bool isLocalizationKey(std::string_view text, std::string_view* key = nullptr);

class ExpressionScope;
struct Value;
// What a reference "@key" in a binding reads: the key's string, with the bindings a localized string holds
// ("PŻ {Health.current}") evaluated in `scope`. Always true (a missing key reads as the key).
bool lookupLocalized(std::string_view key, ExpressionScope& scope, Value& out);
// A key's string with {$name} values filled in (C# Loc.Get("shop.price", ("gold", 30)) and tools).
std::string formatLocalized(std::string_view key, const std::vector<std::pair<std::string, std::string>>& values);

// A string table file. False + error when it is not one; unknown keys are ignored.
bool fromJson(const nlohmann::ordered_json& j, StringTable& out, std::string* error = nullptr);
nlohmann::ordered_json toJson(const StringTable& table);
bool readStringTable(const std::filesystem::path& file, StringTable& out, std::string* error = nullptr);

}  // namespace me::ui
