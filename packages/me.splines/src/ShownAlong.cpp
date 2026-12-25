#include "ShownAlong.h"

#include <chrono>
#include <mutex>
#include <string_view>
#include <unordered_map>

#include "me/assets/AssetManager.h"
#include "me/core/Hash.h"
#include "me/core/Profiler.h"
#include "me/rendering/RenderComponents.h"
#include "me/rendering/RenderingAssets.h"
#include "me/world/World.h"

namespace me {
namespace {

using Clock = std::chrono::steady_clock;

struct Key {
    const World* world = nullptr;
    EntityId entity = 0;
    bool mesh = false;
    bool operator==(const Key&) const = default;
};
struct KeyHash {
    size_t operator()(const Key& k) const { return static_cast<size_t>(hashCombine(reinterpret_cast<uintptr_t>(k.world), uint64_t{k.entity} << 1 | (k.mesh ? 1u : 0u))); }
};
struct Entry {
    uint64_t settings = 0;
    std::shared_ptr<const SplineCurve> curve;
    std::shared_ptr<const MeshData> model;
    std::shared_ptr<const ShownAlong> shown;
    Clock::time_point used;
};

std::mutex g_mutex;
std::unordered_map<Key, Entry, KeyHash> g_entries;
Clock::time_point g_tidied;
uint64_t g_serial = 0;

template <class Component, class Make>
std::shared_ptr<const ShownAlong> entryOf(const Key& key, const Component& c, const std::shared_ptr<const SplineCurve>& curve, const std::shared_ptr<const MeshData>& model,
                                          Make&& make) {
    const uint64_t settings = fnv1a64(std::string_view(reinterpret_cast<const char*>(&c), sizeof(c)));
    const std::lock_guard lock(g_mutex);
    const Clock::time_point now = Clock::now();
    if (now - g_tidied > std::chrono::seconds(1)) {
        g_tidied = now;
        std::erase_if(g_entries, [&](const auto& e) { return now - e.second.used > std::chrono::seconds(5); });
    }
    Entry& e = g_entries[key];
    e.used = now;
    if (!e.shown || e.settings != settings || e.curve != curve || e.model != model) {
        auto made = std::make_shared<ShownAlong>();
        made->serial = ++g_serial;
        make(*made);
        e.settings = settings;
        e.curve = curve;
        e.model = model;
        e.shown = std::move(made);
    }
    return e.shown;
}

}  // namespace

std::shared_ptr<const ShownAlong> shownAlong(const World& world, EntityId entity, const SplineObjects& settings, const std::shared_ptr<const SplineCurve>& curve) {
    return entryOf({&world, entity, false}, settings, curve, nullptr, [&](ShownAlong& s) { s.objects = objectsAlong(*curve, settings); });
}

std::shared_ptr<const ShownAlong> shownAlong(const World& world, EntityId entity, const SplineMesh& settings, const std::shared_ptr<const SplineCurve>& curve,
                                             const std::shared_ptr<const MeshData>& model) {
    return entryOf({&world, entity, true}, settings, curve, model, [&](ShownAlong& s) {
        ME_PROFILE_SCOPE("Splines: bending a mesh");
        for (BentMesh& bent : bendAlong(*curve, settings, *model)) s.parts.push_back({bent.origin, std::make_shared<const MeshData>(std::move(bent.mesh))});
    });
}

void forgetShownAlong() {
    const std::lock_guard lock(g_mutex);
    g_entries.clear();
}

std::shared_ptr<const MeshData> modelToBend(uint64_t asset, bool wait, bool* loading) {
    if (builtinMeshName(asset)) {
        static std::mutex mutex;
        static std::unordered_map<uint64_t, std::shared_ptr<const MeshData>> builtins;
        const std::lock_guard lock(mutex);
        if (const auto it = builtins.find(asset); it != builtins.end()) return it->second;
        auto made = std::make_shared<MeshData>();
        if (!builtinMesh(asset, *made)) return nullptr;
        return builtins[asset] = std::move(made);
    }
    registerRenderingAssetLoaders();
    if (wait) return AssetManager::instance().get<MeshData>(asset);
    const AssetRef<MeshData> ref = AssetManager::instance().load<MeshData>(asset);
    if (loading && !ref.get() && ref.state() == AssetState::Loading) *loading = true;
    return ref.get();
}

}  // namespace me
