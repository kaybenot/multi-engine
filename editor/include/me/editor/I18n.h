#pragma once
// Editor UI translations. Source strings are English; tr() returns the text in the current
// language (English when a translation is missing).
//
// Languages are JSON files, so adding one needs no code and no rebuild:
//
//   editor/locales/de.json          the editor's texts
//   packages/<id>/locales/de.json   texts of a package's editor part
//
// Every package has its own translation domain, so the same English text can be translated
// differently by the editor and by a package ("Edit": the Edit menu vs a graph's Edit button).
// tr() in a package's editor library (compiled with ME_I18N_DOMAIN="<id>" by me_add_package())
// looks in that package's strings first, then in the editor's, then in the other packages'.
// tr() in the editor looks in the editor's strings first, then in the packages' (texts a package
// hands to the editor to show: menu items, settings fields).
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

// A folder of <code>.json files and the domain its strings belong to: "" = the editor, a package id.
struct LocaleFolder {
    std::string domain;
    std::filesystem::path folder;
};

// Reads every <code>.json in the folders (later folders of the same domain add to / override
// earlier ones). English is always there. Call before the first tr().
void loadLanguages(const std::vector<LocaleFolder>& folders);
const std::vector<LanguageInfo>& languages();

// Unknown codes fall back to English.
void setLanguage(std::string_view code);
const std::string& language();  // code of the current language

// The language of the operating system if the editor has it, else "en".
std::string systemLanguage();

// The translation of `english` in a domain ("" = the editor; see the top of this file).
const char* trIn(const char* domain, const char* english);

#ifdef ME_I18N_DOMAIN
// A package's editor library: its own domain. Internal linkage, so every library keeps its own.
namespace {
inline const char* tr(const char* english) { return trIn(ME_I18N_DOMAIN, english); }
}  // namespace
#else
const char* tr(const char* english);
#endif

// Internal linkage: they call the tr() of the library they are compiled into.
namespace {
// tr() + std::format with runtime arguments: trf("{} entities", n)
template <class... Args>
std::string trf(const char* fmt, Args&&... args) {
    return std::vformat(tr(fmt), std::make_format_args(args...));
}

inline std::string windowTitle(const char* english, const char* id) { return std::string(tr(english)) + "###" + id; }
}  // namespace

// Marks a string for translation where it is defined but translated later with tr()
// (tables of names): static const char* kShapes[] = {TR_NOOP("Box"), TR_NOOP("Sphere")};
#define TR_NOOP(text) text

// Translation tooling: every English string used with tr / trf / windowTitle in the sources
// under `sourceFolders` (*.cpp, *.h). Each domain has its own sources and file: the editor's
// editor/ -> editor/locales, a package's packages/<id>/editor -> packages/<id>/locales.
std::vector<std::string> collectSourceStrings(const std::vector<std::filesystem::path>& sourceFolders);
// Writes <folder>/<code>.json with all `keys` (existing translations kept, missing ones empty).
// Returns how many keys still need a translation.
size_t writeLanguageTemplate(const std::filesystem::path& folder, const std::string& code, const std::string& name,
                             const std::string& englishName, const std::vector<std::string>& keys, std::string* error = nullptr);

}  // namespace me::editor
