#pragma once
// Editor UI translations. Source strings are English; tr() returns the text in the current
// language (English when a translation is missing).
//
// Languages are JSON files, so adding one needs no code and no rebuild:
//
//   editor/locales/de.json          the editor's texts
//   modules/<module>/locales/de.json  texts of a module's editor part (merged in)
//
//   { "code": "de", "name": "Deutsch", "englishName": "German",
//     "strings": { "Save scene": "Szene speichern", "{} entities": "{} Entitäten", ... } }
//
// Keys are the exact English strings used in the code; {} placeholders must stay, in the same
// order. Edit > Preferences > Language can write a file with every key for a new language
// (or add the missing ones to an existing file).
//
// Window titles use a stable ImGui id after "###", so the dock layout survives switching
// languages:   ImGui::Begin(windowTitle("Hierarchy", "Hierarchy").c_str())
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace me::editor {

struct LanguageInfo {
    std::string code;         // "pl"
    std::string name;         // in the language itself: "Polski"
    std::string englishName;  // "Polish"
    size_t translated = 0;    // number of translated strings
};

// Reads every <code>.json in the folders (later folders add to / override earlier ones).
// English is always there. Call before the first tr().
void loadLanguages(const std::vector<std::filesystem::path>& folders);
const std::vector<LanguageInfo>& languages();

// Unknown codes fall back to English.
void setLanguage(std::string_view code);
const std::string& language();  // code of the current language

// The language of the operating system if the editor has it, else "en".
std::string systemLanguage();

const char* tr(const char* english);

// tr() + std::format with runtime arguments: trf("{} entities", n)
template <class... Args>
std::string trf(const char* fmt, Args&&... args) {
    return std::vformat(tr(fmt), std::make_format_args(args...));
}

inline std::string windowTitle(const char* english, const char* id) { return std::string(tr(english)) + "###" + id; }

// Marks a string for translation where it is defined but translated later with tr()
// (tables of names): static const char* kShapes[] = {TR_NOOP("Box"), TR_NOOP("Sphere")};
#define TR_NOOP(text) text

// Translation tooling: every English string used with tr / trf / windowTitle in the sources
// under `sourceFolders` (*.cpp, *.h).
std::vector<std::string> collectSourceStrings(const std::vector<std::filesystem::path>& sourceFolders);
// Writes <folder>/<code>.json with all `keys` (existing translations kept, missing ones empty).
// Returns how many keys still need a translation.
size_t writeLanguageTemplate(const std::filesystem::path& folder, const std::string& code, const std::string& name,
                             const std::string& englishName, const std::vector<std::string>& keys, std::string* error = nullptr);

}  // namespace me::editor
