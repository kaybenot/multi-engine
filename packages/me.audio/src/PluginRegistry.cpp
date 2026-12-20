#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>

#include "me/audio/Plugin.h"
#include "me/core/Log.h"

namespace me::audio {

namespace {

struct Registry {
    std::mutex mutex;
    std::vector<std::unique_ptr<PluginFactory>> plugins;  // stable addresses: findPlugin() hands them out
    std::atomic<uint64_t> revision{1};
    void (*removed)(const char* id) = nullptr;
};

Registry& registry() {
    static Registry* r = new Registry();  // never destroyed: packages unregister while the process unloads
    return *r;
}

}  // namespace

void registerBuiltinPlugins();  // BuiltinEffects.cpp

void setPluginRemovedHook(void (*hook)(const char* id)) {
    Registry& r = registry();
    std::lock_guard lock(r.mutex);
    r.removed = hook;
}

bool registerPlugin(const PluginFactory& factory, uint32_t abi) {
    if (abi != kAudioPluginAbi) {
        logError("audio: plugin {} was built for plugin ABI {}, this engine has {}: not registered", factory.info && factory.info->id ? factory.info->id : "?",
                 abi, kAudioPluginAbi);
        return false;
    }
    if (!factory.info || !factory.info->id || !*factory.info->id || !factory.create || (factory.info->paramCount > 0 && !factory.info->params)) {
        logError("audio: a plugin without an id, a factory or its parameters was not registered");
        return false;
    }
    Registry& r = registry();
    std::lock_guard lock(r.mutex);
    for (const auto& f : r.plugins)
        if (std::strcmp(f->info->id, factory.info->id) == 0) {
            logWarn("audio: plugin id {} is taken: the second one is not registered", factory.info->id);
            return false;
        }
    r.plugins.push_back(std::make_unique<PluginFactory>(factory));
    r.revision.fetch_add(1);
    return true;
}

void unregisterPlugin(const char* id) {
    if (!id) return;
    Registry& r = registry();
    void (*removed)(const char*) = nullptr;
    {
        std::lock_guard lock(r.mutex);
        removed = r.removed;
    }
    // the engine first drops every instance of it (their code goes away with the package)
    if (removed) removed(id);
    std::lock_guard lock(r.mutex);
    const size_t before = r.plugins.size();
    std::erase_if(r.plugins, [&](const std::unique_ptr<PluginFactory>& f) { return std::strcmp(f->info->id, id) == 0; });
    if (r.plugins.size() != before) r.revision.fetch_add(1);
}

const PluginFactory* findPlugin(const std::string& id) {
    registerBuiltinPlugins();
    Registry& r = registry();
    std::lock_guard lock(r.mutex);
    for (const auto& f : r.plugins)
        if (id == f->info->id) return f.get();
    return nullptr;
}

std::vector<PluginFactory> plugins() {
    registerBuiltinPlugins();
    Registry& r = registry();
    std::lock_guard lock(r.mutex);
    std::vector<PluginFactory> out;
    out.reserve(r.plugins.size());
    for (const auto& f : r.plugins) out.push_back(*f);
    return out;
}

uint64_t pluginRevision() { return registry().revision.load(); }

int paramIndex(const PluginInfo& info, const std::string& id) {
    for (int i = 0; i < info.paramCount; ++i)
        if (id == info.params[i].id) return i;
    return -1;
}

}  // namespace me::audio
