#include "me/replication/RpcRegistry.h"

#include <algorithm>
#include <vector>

#include "me/core/Hash.h"
#include "me/core/Log.h"

namespace me {

bool RpcRegistry::add(std::string name, RpcDirection direction) {
    RpcDesc d;
    d.id = fnv1a32(name);
    d.name = std::move(name);
    d.direction = direction;
    return add(std::move(d));
}

bool RpcRegistry::add(RpcDesc desc) {
    auto it = byId_.find(desc.id);
    if (it != byId_.end()) {
        if (it->second.name == desc.name) {
            logError("rpc '{}' registered twice", desc.name);
        } else {
            logError("rpc id collision: '{}' and '{}' hash to {:#x} - rename one of them", it->second.name, desc.name, desc.id);
        }
        return false;
    }
    byId_.emplace(desc.id, std::move(desc));
    return true;
}

const RpcDesc* RpcRegistry::find(RpcId id) const {
    auto it = byId_.find(id);
    return it == byId_.end() ? nullptr : &it->second;
}

uint64_t RpcRegistry::schemaHash() const {
    std::vector<const RpcDesc*> sorted;
    for (const auto& [id, d] : byId_) sorted.push_back(&d);
    std::sort(sorted.begin(), sorted.end(), [](auto* a, auto* b) { return a->name < b->name; });
    uint64_t h = fnv1a64("me-rpcs-v1");
    for (const RpcDesc* d : sorted) {
        h = hashCombine(h, fnv1a64(d->name));
        h = hashCombine(h, static_cast<uint64_t>(d->direction));
    }
    return h;
}

}  // namespace me
