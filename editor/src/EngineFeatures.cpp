#include "EngineFeatures.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <set>

#include "me/assets/AssetDatabase.h"
#include "me/editor/Platform.h"
#include "me/rendering/Environment.h"

namespace me::editor {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr std::string_view kComponentPrefix = "MultiEngine.";

std::string readText(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void addOnce(std::vector<std::string>& list, const std::string& value) {
    if (std::find(list.begin(), list.end(), value) == list.end()) list.push_back(value);
}

// Something other than the zero of its kind: a light with a cookie, castShadows on.
bool isSet(const json& value) {
    if (value.is_boolean()) return value.get<bool>();
    if (value.is_number()) return value.get<double>() != 0.0;
    if (value.is_string()) return value.get_ref<const std::string&>().find_first_not_of('0') != std::string::npos;
    if (value.is_array() || value.is_object()) return !value.empty();
    return false;
}

// The engine's components in a scene or prefab, wherever they stand in it (entities, overrides of prefab instances).
void collectComponents(const json& node, const std::string& file, FeatureUsage& out, std::set<uint64_t>& profiles) {
    if (node.is_array()) {
        for (const json& item : node) collectComponents(item, file, out, profiles);
    } else if (node.is_object()) {
        for (const auto& [key, value] : node.items()) {
            if (key.starts_with(kComponentPrefix) && value.is_object()) {
                const std::string name = key.substr(kComponentPrefix.size());
                addOnce(out.components[name], file);
                for (const auto& [field, content] : value.items())
                    if (isSet(content)) addOnce(out.components[name + "." + field], file);
                if (name == "Volume" && value.contains("profile") && value["profile"].is_string())
                    profiles.insert(AssetDatabase::idFromString(value["profile"].get<std::string>()));
            }
            collectComponents(value, file, out, profiles);
        }
    }
}

// Whether a profile switches an effect on: it changes something of it and leaves it with something to show.
bool effectOn(const VolumeProfile& profile, uint16_t effect) {
    if (!profile.hasEffect(effect) || !profile.effectActive(effect)) return false;
    EnvironmentSettings settings;
    applyVolumeProfile(settings, profile, 1.0f);
    for (const EnvironmentParam& p : environmentParams()) {
        if (p.effect != effect) continue;
        const std::string_view id = p.id;
        const EnvValue value = getEnvironmentValue(settings, p);
        if (id == "enabled" && value.i == 0) return false;
        if (id == "intensity" && p.kind == EnvParamKind::Float && value.f[0] == 0.0f) return false;
        if ((id == "mode" || id == "type" || id == "method") && p.kind == EnvParamKind::Enum && value.i >= 0 && value.i < static_cast<int32_t>(p.options.size())) {
            const std::string_view option = p.options[static_cast<size_t>(value.i)];
            if (option == "Off" || option == "None" || option == "From The Effects") return false;
        }
    }
    return true;
}

// What a .volume file can set of these effects, from the engine's own table: {"bloom": {"intensity": {"default": 0.2, "range": [0, 1]}}}.
json effectParams(const std::vector<std::string>& effects) {
    json out = json::object();
    const EnvironmentSettings defaults;
    for (const std::string& name : effects) {
        const std::string id = name.substr(0, name.find('.'));
        const int effect = findEnvironmentEffect(id);
        if (effect < 0) continue;
        json& params = out[id] = json::object();
        for (const EnvironmentParam& p : environmentParams()) {
            if (p.effect != effect) continue;
            json one{{"default", environmentValueToJson(p, getEnvironmentValue(defaults, p))}};
            if (p.max > p.min) one["range"] = {p.min, p.max};
            if (!p.options.empty()) one["options"] = p.options;
            if (p.tooltip && *p.tooltip) one["about"] = p.tooltip;
            params[p.id] = std::move(one);
        }
    }
    return out;
}

bool matches(const json& value, const json& wanted) {
    // (a setting of a C# page that nobody has set yet is not in the project: null, so its default)
    if (wanted.is_object() && wanted.contains("not")) return !value.is_null() && value != wanted["not"];
    if (wanted.is_array()) return std::find(wanted.begin(), wanted.end(), value) != wanted.end();
    return value == wanted;
}

bool identifierChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

// `word` in C# text, not as a part of a longer name.
bool containsWord(const std::string& text, const std::string& word) {
    for (size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + 1)) {
        const size_t end = at + word.size();
        const bool starts = at == 0 || !identifierChar(text[at - 1]) || !identifierChar(word.front());
        const bool ends = end >= text.size() || !identifierChar(text[end]) || !identifierChar(word.back());
        if (starts && ends) return true;
    }
    return false;
}

std::vector<std::string> scriptsWith(const FeatureUsage& usage, const std::vector<std::string>& words) {
    std::vector<std::string> out;
    for (const auto& [path, text] : usage.scripts)
        if (std::any_of(words.begin(), words.end(), [&](const std::string& w) { return containsWord(text, w); })) out.push_back(path);
    return out;
}

}  // namespace

bool readFeatureFile(const fs::path& packageFolder, const std::string& packageId, FeatureFile& out, std::string* error) {
    const fs::path file = packageFolder / "features.json";
    std::error_code ec;
    if (!fs::exists(file, ec)) return false;
    try {
        const json j = json::parse(readText(file));
        FeatureFile read;
        for (const json& f : j.at("features")) {
            EngineFeature e;
            e.package = packageId;
            for (auto [key, text] : {std::pair{"id", &e.id}, {"name", &e.name}, {"area", &e.area}, {"what", &e.what}, {"when", &e.when}, {"cost", &e.cost}})
                *text = f.at(key).get<std::string>();
            for (auto [key, text] : {std::pair{"choice", &e.choice}, {"gpu", &e.gpu}, {"upscaler", &e.upscaler}}) *text = f.value(key, std::string());
            for (auto [key, list] : {std::pair{"effects", &e.effects}, {"components", &e.components}, {"code", &e.code}, {"files", &e.files},
                                     {"playerOption", &e.playerOption}, {"settings", &e.settings}, {"docs", &e.docs}})
                *list = f.value(key, std::vector<std::string>());
            if (f.contains("on")) e.on = f.at("on");
            if (!e.on.is_object()) throw std::runtime_error(e.id + ": \"on\" must be an object of settings and their values");
            read.features.push_back(std::move(e));
        }
        read.notFeatures = j.value("notFeatures", std::vector<std::string>());
        out = std::move(read);
        return true;
    } catch (const std::exception& e) {
        if (error) *error = packageId + "/features.json: " + e.what();
        return false;
    }
}

FeatureUsage scanFeatureUsage(const FeatureScan& scan) {
    FeatureUsage out;
    std::error_code ec;
    std::set<uint64_t> usedProfiles;
    if (scan.defaultProfile) usedProfiles.insert(scan.defaultProfile);
    auto relative = [&](const fs::path& p) {
        std::string s = pathToUtf8(p.lexically_relative(scan.root));
        std::replace(s.begin(), s.end(), '\\', '/');
        return s;
    };
    const fs::path open = scan.openFile.lexically_normal();
    if (!scan.openScene.is_null()) collectComponents(scan.openScene, open.empty() ? std::string("(the open scene)") : relative(open), out, usedProfiles);

    for (auto it = fs::recursive_directory_iterator(scan.root / "Assets", fs::directory_options::skip_permission_denied, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        const fs::path& p = it->path();
        std::error_code typeError;
        if (!it->is_regular_file(typeError) || p.extension() == ".meta") continue;
        out.files.push_back(relative(p));
        if ((p.extension() != ".scene" && p.extension() != ".prefab") || (!open.empty() && p.lexically_normal() == open)) continue;
        const json content = json::parse(readText(p), nullptr, false);
        if (!content.is_discarded()) collectComponents(content, relative(p), out, usedProfiles);
    }
    for (const char* folder : {"Scripts", "Packages"})
        for (auto it = fs::recursive_directory_iterator(scan.root / folder, fs::directory_options::skip_permission_denied, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            const std::string name = pathToUtf8(it->path().filename());
            std::error_code typeError;
            if (it->is_directory(typeError)) {
                if (name == "obj" || name == "bin" || name.starts_with(".")) it.disable_recursion_pending();
            } else if (it->path().extension() == ".cs") {
                out.scripts.emplace_back(relative(it->path()), readText(it->path()));
            }
        }
    for (const auto& [id, file] : scan.profiles) {
        VolumeProfile profile;
        if (!readVolumeProfile(file, profile)) continue;
        for (uint16_t effect = 0; effect < environmentEffects().size(); ++effect)
            if (effectOn(profile, effect)) {
                auto& list = usedProfiles.count(id) ? out.effects : out.idleEffects;
                const std::string name = environmentEffects()[effect].id;
                list[name].push_back(relative(file));
                for (const VolumeProfile::Override& o : profile.overrides) {
                    const EnvironmentParam& param = environmentParams()[o.param];
                    if (param.effect == effect && param.kind == EnvParamKind::Bool && o.value.i != 0) list[name + "." + param.id].push_back(relative(file));
                }
            }
    }
    return out;
}

json featureSetting(const json& settings, std::string_view path) {
    const json* at = &settings;
    if (path.starts_with("quality.")) {
        const auto rendering = settings.find("Rendering");
        if (rendering == settings.end() || !rendering->contains("qualityLevels")) return nullptr;
        const json& levels = (*rendering)["qualityLevels"];
        if (!levels.is_array() || levels.empty()) return nullptr;
        at = &levels[std::min<size_t>(rendering->value("defaultQuality", size_t{0}), levels.size() - 1)];
        path.remove_prefix(8);
    }
    while (!path.empty()) {
        const size_t dot = path.find('.');
        const std::string key(path.substr(0, dot));
        if (!at->is_object() || !at->contains(key)) return nullptr;
        at = &(*at)[key];
        path = dot == std::string_view::npos ? std::string_view() : path.substr(dot + 1);
    }
    return *at;
}

json featureJson(const EngineFeature& feature, const FeatureProject& project, const FeatureUsage& usage, bool details) {
    std::vector<std::string> used, idle;  // where
    auto addAll = [](std::vector<std::string>& to, const std::vector<std::string>& from) {
        for (const std::string& s : from) addOnce(to, s);
    };
    auto addFound = [&](std::vector<std::string>& to, const std::map<std::string, std::vector<std::string>>& map, const std::string& key) {
        if (auto it = map.find(key); it != map.end()) addAll(to, it->second);
    };
    for (const std::string& e : feature.effects) {
        addFound(used, usage.effects, e);
        addFound(idle, usage.idleEffects, e);
        addAll(used, scriptsWith(usage, {"\"" + e + (e.find('.') == std::string::npos ? "." : "\"")}));  // VolumeProfiles.Set(profile, "ssgi.enabled", true)
    }
    for (const std::string& c : feature.components) {
        addFound(used, usage.components, c);
        if (c.find('.') == std::string::npos) addAll(used, scriptsWith(usage, {c}));  // spawned by code
    }
    addAll(used, scriptsWith(usage, feature.code));
    for (const std::string& f : feature.files)
        for (const std::string& path : usage.files)
            if (path.ends_with(f)) addOnce(used, path);

    // what it lacks to work here
    json needs = json::array();
    if (std::find(project.enabledPackages.begin(), project.enabledPackages.end(), feature.package) == project.enabledPackages.end())
        needs.push_back("The package " + feature.package + " is off in this project: packages_set_enabled.");
    const bool packageOn = needs.empty();
    if (auto it = project.packageProblems.find(feature.package); it != project.packageProblems.end()) needs.push_back(it->second);
    else if (auto up = project.upscalerProblems.find(feature.upscaler); up != project.upscalerProblems.end())
        needs.push_back("Not on this computer: " + up->second + " Players' computers may run it.");
    if (project.graphicsKnown && ((feature.gpu == "rayTracing" && !project.rayTracing) || (feature.gpu == "surfaceCache" && !project.surfaceCache)))
        needs.push_back(std::string("This computer's graphics card cannot run it") + (feature.gpu == "rayTracing" ? " (no ray tracing)" : "") + "; players' cards may.");
    const bool works = needs.size() == (packageOn ? 0u : 1u);

    // what is set against it
    json why = json::array();
    bool settingsOn = true;
    json now = json::object();
    for (const auto& [path, wanted] : feature.on.items()) {
        const json value = featureSetting(project.settings, path);
        now[path] = value;
        if (matches(value, wanted)) continue;
        settingsOn = false;
        why.push_back(path + " is " + value.dump());
    }
    if (!feature.choice.empty()) now[feature.choice] = featureSetting(project.settings, feature.choice);
    const bool usesSomething = !feature.effects.empty() || !feature.components.empty() || !feature.code.empty() || !feature.files.empty();
    // a feature that is on by its settings alone may name C# that goes with it: not using that does not switch it off
    const bool needsUse = !feature.effects.empty() || !feature.components.empty() || !feature.files.empty() ||
                          (feature.on.empty() && !(feature.code.empty() && feature.playerOption.empty()));
    // nothing in the project says whether a menu of display options and the like is used but the C# of it
    const std::vector<std::string> offered = scriptsWith(usage, feature.playerOption);
    const bool isUsed = !needsUse || !used.empty() || (!usesSomething && !offered.empty());
    const bool configured = settingsOn && isUsed;

    json out{{"id", feature.id}, {"name", feature.name}};
    out["state"] = !works ? "unavailable" : configured && packageOn ? "on" : "off";
    if (!works && configured && packageOn) out["setUp"] = true;  // works for players who have what is missing here
    if (!configured && !used.empty() && !why.empty()) out["why"] = why;  // used, but a setting stands against it
    if (!configured && used.empty() && !idle.empty()) out["why"] = json::array({"Only on in profiles no scene uses: " + idle.front() + (idle.size() > 1 ? ", ..." : "")});
    if (!needs.empty()) out["needs"] = needs;
    if (!feature.choice.empty()) out["now"] = now[feature.choice];
    if (!feature.playerOption.empty()) out["playerCanChoose"] = !offered.empty();
    out["what"] = feature.what;
    out["when"] = feature.when;
    out["cost"] = feature.cost;
    if (!details) return out;

    out["area"] = feature.area;
    out["package"] = feature.package;
    if (!used.empty()) {
        if (used.size() > 10) used.resize(10);
        out["usedIn"] = used;
    }
    json settings = json::object();
    for (const std::string& path : feature.settings) settings[path] = featureSetting(project.settings, path);
    if (!settings.empty()) out["settings"] = std::move(settings);
    if (!feature.effects.empty()) out["volumeEffects"] = effectParams(feature.effects);
    if (!feature.components.empty()) out["components"] = feature.components;
    if (!feature.code.empty()) out["csharp"] = feature.code;
    if (!feature.playerOption.empty()) out["playerOption"] = feature.playerOption;
    if (!feature.docs.empty()) out["docs"] = feature.docs;
    return out;
}

std::string patchSettings(json& section, const json& values, const json& full) {
    json patch = values;
    for (auto& [key, value] : patch.items()) {
        if (!value.is_object()) continue;
        json list = section.is_object() && section.contains(key) ? section[key] : full.is_object() && full.contains(key) ? full[key] : json();
        if (!list.is_array()) continue;
        std::string names;
        for (const json& item : list)
            if (item.is_object() && item.contains("name") && item["name"].is_string()) names += (names.empty() ? "" : ", ") + item["name"].get<std::string>();
        if (names.empty()) return "'" + key + "' is a list: give the whole list.";
        for (const auto& [name, changes] : value.items()) {
            bool found = false;
            for (json& item : list)
                if (name == "*" || (item.is_object() && item.contains("name") && item["name"] == name)) {
                    item.merge_patch(changes);
                    found = true;
                }
            if (!found) return "'" + key + "' has no '" + name + "'. It has: " + names + " (\"*\": all of them).";
        }
        value = std::move(list);
    }
    section.merge_patch(patch);
    return {};
}

}  // namespace me::editor
