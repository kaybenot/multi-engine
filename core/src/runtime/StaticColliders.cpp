#include "me/physics/StaticColliders.h"

#include <map>
#include <mutex>

namespace me {

namespace {

struct Sources {
    std::mutex mutex;
    std::map<std::string, StaticColliderSource> byId;
};
Sources& sources() {
    static Sources s;
    return s;
}

}  // namespace

void addStaticColliderSource(const std::string& id, StaticColliderSource source) {
    std::lock_guard lock(sources().mutex);
    sources().byId[id] = std::move(source);
}

void removeStaticColliderSource(const std::string& id) {
    std::lock_guard lock(sources().mutex);
    sources().byId.erase(id);
}

std::vector<std::pair<std::string, StaticColliderSource>> staticColliderSources() {
    std::lock_guard lock(sources().mutex);
    return {sources().byId.begin(), sources().byId.end()};
}

}  // namespace me
