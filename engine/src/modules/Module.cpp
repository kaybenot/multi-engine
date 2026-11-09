#include "me/modules/Module.h"

#include <algorithm>
#include <functional>
#include <unordered_set>

#include <nlohmann/json.hpp>

#include "me/core/Log.h"
#include "me/runtime/ProjectSettings.h"

namespace me {
using nlohmann::json;

// ============================================================================ ModuleInfo

bool ModuleInfo::fromJson(const json& j, ModuleInfo& out, std::string* error) {
    if (!j.is_object() || !j.contains("id") || !j["id"].is_string()) {
        if (error) *error = "module.json needs an \"id\"";
        return false;
    }
    out = ModuleInfo{};
    out.id = j["id"].get<std::string>();
    out.name = j.value("name", out.id);
    out.version = j.value("version", "0.0.0");
    out.description = j.value("description", "");
    out.category = j.value("category", "Other");
    out.author = j.value("author", "");
    out.url = j.value("url", "");
    out.required = j.value("required", false);
    out.enabledByDefault = out.required || j.value("enabledByDefault", true);
    if (auto it = j.find("dependencies"); it != j.end() && it->is_array())
        for (const auto& d : *it)
            if (d.is_string()) out.dependencies.push_back(d.get<std::string>());
    if (auto it = j.find("contexts"); it != j.end() && it->is_array()) {
        for (const auto& c : *it) {
            if (!c.is_string()) continue;
            const std::string s = c.get<std::string>();
            if (s == "server") out.contexts |= kModuleServer;
            else if (s == "client") out.contexts |= kModuleClient;
            else if (s == "editor") out.contexts |= kModuleEditor;
        }
    }
    return true;
}

json ModuleInfo::toJson() const {
    json contextsJson = json::array();
    if (contexts & kModuleServer) contextsJson.push_back("server");
    if (contexts & kModuleClient) contextsJson.push_back("client");
    if (contexts & kModuleEditor) contextsJson.push_back("editor");
    return {{"id", id},
            {"name", name},
            {"version", version},
            {"description", description},
            {"category", category},
            {"author", author},
            {"url", url},
            {"dependencies", dependencies},
            {"contexts", contextsJson},
            {"required", required},
            {"enabledByDefault", enabledByDefault}};
}

// ============================================================================ ModuleCatalog

ModuleCatalog& ModuleCatalog::instance() {
    static ModuleCatalog catalog;
    static const bool registered = [] {
        registerBuiltinModules(catalog);
        std::sort(catalog.entries_.begin(), catalog.entries_.end(),
                  [](const Entry& a, const Entry& b) { return a.info.id < b.info.id; });
        return true;
    }();
    (void)registered;
    return catalog;
}

void ModuleCatalog::add(std::string_view manifestJson, std::string_view folder, RuntimeModuleFactory create) {
    ModuleInfo info;
    std::string error;
    json j = json::parse(manifestJson, nullptr, false);
    if (j.is_discarded() || !ModuleInfo::fromJson(j, info, &error)) {
        logError("module in {}: invalid module.json {}", folder, error);
        return;
    }
    info.folder = std::string(folder);
    add(std::move(info), create);
}

void ModuleCatalog::add(ModuleInfo info, RuntimeModuleFactory create) {
    if (find(info.id)) {
        logError("module {} registered twice", info.id);
        return;
    }
    entries_.push_back({std::move(info), create});
}

const ModuleCatalog::Entry* ModuleCatalog::find(std::string_view id) const {
    for (const Entry& e : entries_)
        if (e.info.id == id) return &e;
    return nullptr;
}

// ============================================================================ resolution

std::vector<std::string> resolveEnabledModules(const ModuleCatalog& catalog, const ProjectSettings& settings,
                                               std::vector<std::string>* warnings) {
    std::vector<std::string> order;
    std::unordered_set<std::string> done, visiting;

    std::function<void(const std::string&, const std::string&)> visit = [&](const std::string& id, const std::string& neededBy) {
        if (done.count(id)) return;
        const ModuleCatalog::Entry* entry = catalog.find(id);
        if (!entry) {
            if (warnings) {
                if (neededBy.empty()) warnings->push_back("module " + id + " is enabled in the project but not part of this engine build");
                else warnings->push_back("module " + neededBy + " needs " + id + ", which is not part of this engine build");
            }
            return;
        }
        if (!visiting.insert(id).second) {
            if (warnings) warnings->push_back("modules depend on each other in a cycle: " + id);
            return;
        }
        for (const std::string& dep : entry->info.dependencies) {
            auto off = settings.packages.modules.find(dep);
            if (off != settings.packages.modules.end() && !off->second && warnings)
                warnings->push_back("module " + id + " needs " + dep + ": it stays enabled");
            visit(dep, id);
        }
        visiting.erase(id);
        done.insert(id);
        order.push_back(id);
    };

    for (const ModuleCatalog::Entry& e : catalog.entries()) {
        auto it = settings.packages.modules.find(e.info.id);
        const bool wanted = e.info.required || (it != settings.packages.modules.end() ? it->second : e.info.enabledByDefault);
        if (wanted) visit(e.info.id, "");
    }
    for (const auto& [id, on] : settings.packages.modules)
        if (on && !catalog.find(id)) visit(id, "");  // reports the missing module
    return order;
}

// ============================================================================ ModuleSet

ModuleSet::ModuleSet() = default;
ModuleSet::~ModuleSet() { clear(); }

void ModuleSet::clear() {
    // Last created goes first (a module may use one it depends on until it is gone).
    while (!active_.empty()) active_.pop_back();
    enabled_.clear();
}

void ModuleSet::load(const ProjectSettings& settings, uint32_t context, std::vector<std::string>* warnings) {
    clear();
    const ModuleCatalog& catalog = ModuleCatalog::instance();
    enabled_ = resolveEnabledModules(catalog, settings, warnings);
    for (const std::string& id : enabled_) {
        const ModuleCatalog::Entry* e = catalog.find(id);
        if (!e || !e->create || !(e->info.contexts & context)) continue;
        std::unique_ptr<RuntimeModule> m = e->create();
        if (!m) continue;
        m->configure(settings);
        active_.push_back({id, std::move(m)});
    }
}

bool ModuleSet::enabled(std::string_view id) const {
    return std::find(enabled_.begin(), enabled_.end(), id) != enabled_.end();
}

void ModuleSet::configure(const ProjectSettings& settings) {
    for (auto& a : active_) a.module->configure(settings);
}

void ModuleSet::registerComponents(ComponentRegistry& registry) const {
    for (const auto& a : active_) a.module->registerComponents(registry);
}

void ModuleSet::serverCreated(ServerHost& server) const {
    for (const auto& a : active_) a.module->onServerCreated(server);
}

void ModuleSet::serverDestroyed(ServerHost& server) const {
    for (auto it = active_.rbegin(); it != active_.rend(); ++it) it->module->onServerDestroyed(server);
}

void ModuleSet::clientCreated(ClientHost& client) const {
    for (const auto& a : active_) a.module->onClientCreated(client);
}

void ModuleSet::clientDestroyed(ClientHost& client) const {
    for (auto it = active_.rbegin(); it != active_.rend(); ++it) it->module->onClientDestroyed(client);
}

RuntimeModule* ModuleSet::find(std::string_view id) const {
    for (const auto& a : active_)
        if (a.id == id) return a.module.get();
    return nullptr;
}

}  // namespace me
