#include "me/editor/I18n.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <memory>
#include <regex>
#include <sstream>
#include <unordered_map>

#include <SDL3/SDL_locale.h>
#include <nlohmann/json.hpp>

#include "me/core/Log.h"

namespace me::editor {
namespace fs = std::filesystem;

namespace {

struct Domain {
    std::unordered_map<std::string, std::string> strings;    // English -> translation (node-based: stable)
    std::unordered_map<std::string_view, const char*> lookup;  // views of `strings` (non-empty translations)
};

struct Table {
    LanguageInfo info;
    std::map<std::string, Domain> domains;                     // "" = the editor, else a package id
    std::vector<std::string> domainOrder;                      // packages in load order (the fallback's order)
    std::unordered_map<std::string_view, const char*> packages;  // every package's strings (first loaded wins)
};

struct State {
    std::map<std::string, std::unique_ptr<Table>> tables;  // by code
    std::vector<LanguageInfo> list;
    const Table* current = nullptr;  // nullptr = English
    std::string code = "en";
};

State& state() {
    static State s;
    return s;
}

void rebuildLookup(Table& t) {
    std::unordered_map<std::string_view, bool> distinct;
    t.packages.clear();
    for (auto& [name, d] : t.domains) {
        d.lookup.clear();
        for (const auto& [en, text] : d.strings) {
            if (text.empty()) continue;
            d.lookup.emplace(en, text.c_str());
            distinct.emplace(en, true);
        }
    }
    for (const std::string& name : t.domainOrder)
        for (const auto& [en, text] : t.domains[name].lookup) t.packages.emplace(en, text);
    t.info.translated = distinct.size();
}

const char* find(const std::unordered_map<std::string_view, const char*>& lookup, const char* english) {
    auto it = lookup.find(english);
    return it == lookup.end() ? nullptr : it->second;
}

bool readFile(const fs::path& file, nlohmann::json& out) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    out = nlohmann::json::parse(in, nullptr, false);
    return !out.is_discarded() && out.is_object();
}

}  // namespace

void loadLanguages(const std::vector<LocaleFolder>& folders) {
    State& s = state();
    s.tables.clear();
    s.current = nullptr;
    for (const auto& [domain, folder] : folders) {
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(folder, ec)) {
            if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
            nlohmann::json j;
            if (!readFile(entry.path(), j)) {
                logWarn("translations: cannot read {}", entry.path().string());
                continue;
            }
            std::string code = j.value("code", entry.path().stem().string());
            if (code.empty() || code == "en") continue;  // English is the source language
            auto& table = s.tables[code];
            if (!table) table = std::make_unique<Table>();
            table->info.code = code;
            if (j.contains("name")) table->info.name = j.value("name", code);
            if (j.contains("englishName")) table->info.englishName = j.value("englishName", code);
            if (table->info.name.empty()) table->info.name = code;
            if (!domain.empty() && std::find(table->domainOrder.begin(), table->domainOrder.end(), domain) == table->domainOrder.end())
                table->domainOrder.push_back(domain);
            auto& strings = table->domains[domain].strings;
            if (auto it = j.find("strings"); it != j.end() && it->is_object())
                for (const auto& [en, text] : it->items())
                    if (text.is_string() && (!text.get<std::string>().empty() || !strings.count(en))) strings[en] = text.get<std::string>();
        }
    }
    s.list.clear();
    s.list.push_back({"en", "English", "English", 0});
    for (auto& [code, table] : s.tables) {
        rebuildLookup(*table);
        s.list.push_back(table->info);
    }
    setLanguage(s.code);
}

const std::vector<LanguageInfo>& languages() {
    State& s = state();
    if (s.list.empty()) s.list.push_back({"en", "English", "English", 0});
    return s.list;
}

void setLanguage(std::string_view code) {
    State& s = state();
    auto it = s.tables.find(std::string(code));
    s.current = it == s.tables.end() ? nullptr : it->second.get();
    s.code = s.current ? std::string(code) : std::string("en");
}

const std::string& language() { return state().code; }

std::string systemLanguage() {
    int count = 0;
    SDL_Locale** locales = SDL_GetPreferredLocales(&count);
    std::string result = "en";
    if (locales) {
        for (int i = 0; i < count && locales[i]; ++i) {
            std::string lang = locales[i]->language ? locales[i]->language : "";
            if (lang == "en") break;
            if (state().tables.count(lang)) {
                result = lang;
                break;
            }
        }
        SDL_free(locales);
    }
    return result;
}

const char* trIn(const char* domain, const char* english) {
    const Table* t = state().current;
    if (!t || !english) return english;
    if (domain && *domain)
        if (auto d = t->domains.find(domain); d != t->domains.end())
            if (const char* text = find(d->second.lookup, english)) return text;
    if (auto d = t->domains.find(std::string()); d != t->domains.end())
        if (const char* text = find(d->second.lookup, english)) return text;
    const char* text = find(t->packages, english);
    return text ? text : english;
}

const char* tr(const char* english) { return trIn(nullptr, english); }

// ============================================================================ tooling

std::vector<std::string> collectSourceStrings(const std::vector<fs::path>& sourceFolders) {
    // tr("..."), trf("...", ...), windowTitle("...", id), TR_NOOP("...")
    static const std::regex call(R"re(\b(?:tr|trf|windowTitle|TR_NOOP)\(\s*"((?:[^"\\]|\\.)*)")re");
    std::vector<std::string> keys;
    for (const fs::path& folder : sourceFolders) {
        std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(folder, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            const fs::path& p = it->path();
            if (p.extension() != ".cpp" && p.extension() != ".h") continue;
            std::ifstream in(p, std::ios::binary);
            std::stringstream ss;
            ss << in.rdbuf();
            const std::string text = ss.str();
            for (std::sregex_iterator m(text.begin(), text.end(), call), end; m != end; ++m) {
                const std::string raw = (*m)[1].str();
                std::string key;
                for (size_t i = 0; i < raw.size(); ++i) {
                    if (raw[i] != '\\' || i + 1 == raw.size()) {
                        key += raw[i];
                        continue;
                    }
                    char c = raw[++i];
                    key += c == 'n' ? '\n' : c == 't' ? '\t' : c;  // \" \\ and the rest: the character itself
                }
                if (!key.empty()) keys.push_back(std::move(key));
            }
        }
    }
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    return keys;
}

size_t writeLanguageTemplate(const fs::path& folder, const std::string& code, const std::string& name, const std::string& englishName,
                             const std::vector<std::string>& keys, std::string* error) {
    const fs::path file = folder / (code + ".json");
    nlohmann::json existing;
    std::map<std::string, std::string> strings;
    if (readFile(file, existing))
        if (auto it = existing.find("strings"); it != existing.end() && it->is_object())
            for (const auto& [en, text] : it->items())
                if (text.is_string()) strings[en] = text.get<std::string>();
    for (const std::string& k : keys) strings.emplace(k, "");  // keeps translations, adds new keys
    size_t missing = 0;
    nlohmann::ordered_json j;
    j["code"] = code;
    j["name"] = existing.is_object() ? existing.value("name", name) : name;
    j["englishName"] = existing.is_object() ? existing.value("englishName", englishName) : englishName;
    nlohmann::ordered_json s = nlohmann::ordered_json::object();
    for (const auto& [en, text] : strings) {
        s[en] = text;
        missing += text.empty() ? 1 : 0;
    }
    j["strings"] = std::move(s);
    std::error_code ec;
    fs::create_directories(folder, ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot write " + file.string();
        return missing;
    }
    out << j.dump(2) << "\n";
    return missing;
}

}  // namespace me::editor
