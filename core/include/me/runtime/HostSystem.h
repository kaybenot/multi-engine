#pragma once
// Native systems that packages add to a world that runs (WorldHost.h: a server's map instance, a client's
// world): animation, audio, buoyancy, ... A system lives as long as its host and is destroyed before the
// host's world.
//
//   class AudioPackage final : public Package, public WorldHooks {
//       void onClientWorldCreated(WorldHost& host) override { host.addSystem(std::make_unique<AudioSystem>(host)); }
//   };
//
// When systems run. Every server tick / client frame the host runs its systems after the game's C# systems,
// phase by phase (SystemPhase); within a phase in the order they were added (packages are loaded in dependency
// order), unless a system names systems it must run after. On clients preUpdate() of every system runs before
// the game's C# systems, in the same order (the UI takes the clicks on its buttons before game code reads the
// mouse).
#include <algorithm>
#include <memory>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "me/world/World.h"

namespace me {

// What a system is about, in the order the phases run. Most systems are Gameplay; a system picks another
// phase when it must see what others did in the same frame (audio hears where animation and physics put
// things; what the renderer reads is prepared last).
enum class SystemPhase : uint8_t {
    Input,        // devices and network input into components
    PrePhysics,   // forces and targets for the simulation
    Gameplay,     // the default
    PostPhysics,  // reactions to what moved
    Animation,    // poses, attachments
    Audio,        // emitters and the listener, where everything ended up
    PreRender,    // what the renderer reads this frame
};

class HostSystem {
public:
    virtual ~HostSystem() = default;
    // dt: the server tick interval, or the client frame time (seconds).
    virtual void update(World& world, float dt) = 0;
    // Clients only: every frame before the game's C# systems (after the network was received).
    virtual void preUpdate(World& /*world*/, float /*dt*/) {}
    // Servers only: every tick after the physics step, before the state goes to the clients.
    virtual void afterSimulation(World& /*world*/, float /*dt*/) {}
    // Servers: statistics for the status of the server (the editor's Instances window, the admin protocol). A system
    // adds one entry to `out` (a JSON object), e.g.
    //   out["navigation"] = {{"title", "Navigation"}, {"values", {{"agents", 120}, {"ms per tick", 0.31}}}};
    // The editor shows the title and the labels translated (English source strings, as for tr()).
    virtual void describe(nlohmann::json& /*out*/) const {}

    // ---- order
    virtual SystemPhase phase() const { return SystemPhase::Gameplay; }
    // A name other systems can order themselves by ("" = none), e.g. "me.physics.characters".
    virtual std::string_view name() const { return {}; }
    // Names of systems of the same phase this one runs after (those that are not there are ignored).
    virtual std::vector<std::string_view> after() const { return {}; }
};

// The systems of a host, kept in the order they run.
class SystemSchedule {
public:
    void add(std::unique_ptr<HostSystem> system) {
        if (!system) return;
        Entry entry{std::move(system), next_++};
        entries_.push_back(std::move(entry));
        sort();
    }
    // Destroys every system, in the order they were added.
    void clear() {
        std::stable_sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) { return a.added < b.added; });
        for (Entry& e : entries_) e.system.reset();
        entries_.clear();
    }
    ~SystemSchedule() { clear(); }
    SystemSchedule() = default;
    SystemSchedule(const SystemSchedule&) = delete;
    SystemSchedule& operator=(const SystemSchedule&) = delete;
    bool empty() const { return entries_.empty(); }
    size_t size() const { return entries_.size(); }

    template <class F>
    void each(F&& f) const {
        for (const Entry& e : entries_) f(*e.system);
    }
    template <class T>
    T* find() const {
        for (const Entry& e : entries_)
            if (auto* t = dynamic_cast<T*>(e.system.get())) return t;
        return nullptr;
    }

private:
    struct Entry {
        std::unique_ptr<HostSystem> system;
        uint32_t added = 0;
    };
    // By phase, then by the order added; then every system that names others to run after is moved behind
    // the last of them (a cycle of such names leaves the order added).
    void sort() {
        std::stable_sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) {
            if (a.system->phase() != b.system->phase()) return a.system->phase() < b.system->phase();
            return a.added < b.added;
        });
        for (size_t pass = 0; pass < entries_.size(); ++pass) {
            bool moved = false;
            for (size_t i = 0; i < entries_.size(); ++i) {
                const std::vector<std::string_view> names = entries_[i].system->after();
                if (names.empty()) continue;
                size_t last = i;
                for (size_t j = i + 1; j < entries_.size(); ++j) {
                    if (entries_[j].system->phase() != entries_[i].system->phase()) break;
                    const std::string_view other = entries_[j].system->name();
                    if (!other.empty() && std::find(names.begin(), names.end(), other) != names.end()) last = j;
                }
                if (last == i) continue;
                std::rotate(entries_.begin() + static_cast<std::ptrdiff_t>(i), entries_.begin() + static_cast<std::ptrdiff_t>(i) + 1,
                            entries_.begin() + static_cast<std::ptrdiff_t>(last) + 1);
                moved = true;
            }
            if (!moved) break;
        }
    }

    std::vector<Entry> entries_;
    uint32_t next_ = 0;
};

}  // namespace me
