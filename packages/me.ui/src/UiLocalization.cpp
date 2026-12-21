#include "me/ui/UiLocalization.h"
#include "me/ui/UiExpression.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>

#include <nlohmann/json.hpp>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace me::ui {

using ojson = nlohmann::ordered_json;

namespace {

bool equalsNoCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

// "pt-BR" / "pt_BR" -> "pt"
std::string_view baseLanguage(std::string_view code) {
    const size_t cut = code.find_first_of("-_");
    return cut == std::string_view::npos ? code : code.substr(0, cut);
}

}  // namespace

Localization& Localization::instance() {
    static Localization l;
    return l;
}

int Localization::bestMatch(const std::vector<StringTable>& tables, std::string_view code) {
    if (code.empty()) return -1;
    for (size_t i = 0; i < tables.size(); ++i)
        if (equalsNoCase(tables[i].code, code)) return static_cast<int>(i);
    const std::string_view base = baseLanguage(code);
    for (size_t i = 0; i < tables.size(); ++i)
        if (equalsNoCase(tables[i].code, base)) return static_cast<int>(i);
    for (size_t i = 0; i < tables.size(); ++i)  // "pt" asked, only "pt-BR" there
        if (equalsNoCase(baseLanguage(tables[i].code), base)) return static_cast<int>(i);
    return -1;
}

void Localization::setTables(std::vector<StringTable> tables) {
    std::sort(tables.begin(), tables.end(), [](const StringTable& a, const StringTable& b) { return a.code < b.code; });
    tables_ = std::move(tables);
    missing_.clear();
    rebuildChain();
}

void Localization::clear() { setTables({}); }

void Localization::setLanguage(std::string code) {
    if (code == language_) return;
    language_ = std::move(code);
    rebuildChain();
}

void Localization::rebuildChain() {
    chain_.clear();
    const int en = bestMatch(tables_, "en");
    fallback_ = en >= 0 ? tables_[static_cast<size_t>(en)].code : tables_.empty() ? std::string() : tables_.front().code;
    auto add = [&](int i) {
        if (i < 0) return;
        const StringTable* t = &tables_[static_cast<size_t>(i)];
        if (std::find(chain_.begin(), chain_.end(), t) == chain_.end()) chain_.push_back(t);
    };
    add(bestMatch(tables_, language_));
    add(bestMatch(tables_, baseLanguage(language_)));
    add(bestMatch(tables_, fallback_));
    ++version_;
}

const std::string* Localization::find(std::string_view key) const {
    if (chain_.empty()) return nullptr;
    const std::string k(key);
    for (const StringTable* t : chain_)
        if (auto it = t->strings.find(k); it != t->strings.end()) return &it->second;
    return nullptr;
}

std::string Localization::get(std::string_view key) const {
    if (const std::string* s = find(key)) return *s;
    if (std::find(missing_.begin(), missing_.end(), key) == missing_.end() && missing_.size() < 1000) missing_.emplace_back(key);
    return std::string(key);
}

std::string Localization::systemLanguage() {
#ifdef _WIN32
    wchar_t name[LOCALE_NAME_MAX_LENGTH] = {};
    if (GetUserDefaultLocaleName(name, LOCALE_NAME_MAX_LENGTH) > 0) {
        std::string out;
        for (const wchar_t* p = name; *p; ++p) out += static_cast<char>(*p < 128 ? *p : '?');
        return out;
    }
    return {};
#else
    // LANGUAGE (a list), LC_ALL, LC_MESSAGES, LANG: "pl_PL.UTF-8" -> "pl-PL"
    for (const char* var : {"LANGUAGE", "LC_ALL", "LC_MESSAGES", "LANG"}) {
        const char* v = std::getenv(var);
        if (!v || !*v) continue;
        std::string s(v);
        s = s.substr(0, s.find_first_of(":.@"));
        if (s.empty() || s == "C" || s == "POSIX") continue;
        std::replace(s.begin(), s.end(), '_', '-');
        return s;
    }
    return {};
#endif
}

bool isLocalizationKey(std::string_view text, std::string_view* key) {
    if (text.size() < 2 || text[0] != '@' || text[1] == '@') return false;
    if (key) *key = text.substr(1);
    return true;
}

std::string localize(std::string_view text) {
    std::string_view key;
    if (isLocalizationKey(text, &key)) return Localization::instance().get(key);
    if (text.size() >= 2 && text[0] == '@' && text[1] == '@') return std::string(text.substr(1));
    return std::string(text);
}

bool lookupLocalized(std::string_view key, ExpressionScope& scope, Value& out) {
    Localization& loc = Localization::instance();
    const std::string* s = loc.find(key);
    if (!s) {
        out = Value::str(loc.get(key));
        return true;
    }
    static thread_local int depth = 0;  // a string that names itself stops here
    if (s->find('{') == std::string::npos || depth >= 4) {
        out = Value::str(*s);
        return true;
    }
    // localized strings with bindings, compiled once per language
    static std::unordered_map<std::string, TextTemplate> templates;
    static uint64_t version = 0;
    if (version != loc.version()) {
        templates.clear();
        version = loc.version();
    }
    auto it = templates.find(std::string(key));
    if (it == templates.end()) {
        TextTemplate t;
        if (!t.parse(*s)) {  // a broken template shows as written
            std::string escaped;
            for (char c : *s) escaped += c == '{' ? "{{" : c == '}' ? "}}" : std::string(1, c);
            t.parse(escaped);
        }
        it = templates.emplace(std::string(key), std::move(t)).first;
    }
    ++depth;
    out = Value::str(it->second.evaluate(scope));
    --depth;
    return true;
}

std::string formatLocalized(std::string_view key, const std::vector<std::pair<std::string, std::string>>& values) {
    class Values final : public ExpressionScope {
    public:
        explicit Values(const std::vector<std::pair<std::string, std::string>>& v) : values_(v) {}
        bool lookup(std::string_view ref, Value& out) override {
            if (ref.size() > 1 && ref[0] == '@') return lookupLocalized(ref.substr(1), *this, out);
            if (ref.empty() || ref[0] != '$') return false;
            for (const auto& [name, text] : values_)
                if (name == ref.substr(1)) {
                    char* end = nullptr;
                    const double d = std::strtod(text.c_str(), &end);
                    out = !text.empty() && end && *end == 0 ? Value::num(d) : Value::str(text);
                    return true;
                }
            return false;
        }

    private:
        const std::vector<std::pair<std::string, std::string>>& values_;
    };
    Values scope(values);
    Value v;
    lookupLocalized(key, scope, v);
    return v.asText();
}

bool fromJson(const ojson& j, StringTable& out, std::string* error) {
    out = StringTable{};
    if (!j.is_object()) {
        if (error) *error = "a string table must be a JSON object";
        return false;
    }
    auto text = [&](const char* key, std::string& dst) {
        if (auto it = j.find(key); it != j.end() && it->is_string()) dst = it->get<std::string>();
    };
    text("code", out.code);
    text("name", out.name);
    text("englishName", out.englishName);
    auto strings = j.find("strings");
    if (strings == j.end() || !strings->is_object()) {
        if (error) *error = "a string table needs \"strings\": {\"key\": \"text\", ...}";
        return false;
    }
    for (auto it = strings->begin(); it != strings->end(); ++it)
        if (it.value().is_string()) out.strings[it.key()] = it.value().get<std::string>();
    return true;
}

ojson toJson(const StringTable& t) {
    ojson o = ojson::object();
    o["code"] = t.code;
    if (!t.name.empty()) o["name"] = t.name;
    if (!t.englishName.empty()) o["englishName"] = t.englishName;
    std::vector<const std::pair<const std::string, std::string>*> sorted;
    for (const auto& kv : t.strings) sorted.push_back(&kv);
    std::sort(sorted.begin(), sorted.end(), [](auto* a, auto* b) { return a->first < b->first; });
    ojson s = ojson::object();
    for (const auto* kv : sorted) s[kv->first] = kv->second;
    o["strings"] = std::move(s);
    return o;
}

bool readStringTable(const std::filesystem::path& file, StringTable& out, std::string* error) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open " + file.string();
        return false;
    }
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);  // a byte order mark (spreadsheet exports)
    const ojson j = ojson::parse(text, nullptr, false, true);
    if (j.is_discarded()) {
        if (error) *error = file.string() + ": not valid JSON";
        return false;
    }
    std::string why;
    if (!fromJson(j, out, &why)) {
        if (error) *error = file.string() + ": " + why;
        return false;
    }
    if (out.code.empty()) out.code = file.stem().string();  // pl.json
    return true;
}

}  // namespace me::ui
