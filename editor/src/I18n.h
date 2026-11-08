#pragma once
// Editor UI translations. Source strings are English; tr() returns the text in the current
// language (falls back to English when a translation is missing). Add a language by adding
// a table in I18n.cpp.
//
// Window titles use a stable ImGui id after "###", so the dock layout survives switching
// languages:   ImGui::Begin(windowTitle("Hierarchy", "Hierarchy").c_str())
#include <format>
#include <string>
#include <string_view>

namespace me::editor {

enum class Language { English = 0, Polish = 1 };
inline constexpr int kLanguageCount = 2;

void setLanguage(Language language);
Language language();
const char* languageCode(Language language);       // "en", "pl"
const char* languageNativeName(Language language);  // "English", "Polski"
Language languageFromCode(std::string_view code);

const char* tr(const char* english);

// tr() + std::format with runtime arguments: trf("{} entities", n)
template <class... Args>
std::string trf(const char* fmt, Args&&... args) {
    return std::vformat(tr(fmt), std::make_format_args(args...));
}

inline std::string windowTitle(const char* english, const char* id) { return std::string(tr(english)) + "###" + id; }

}  // namespace me::editor
