#include "me/render/RendererExtension.h"

#include <algorithm>

namespace me::render {

RendererExtensionRegistry& RendererExtensionRegistry::instance() {
    static RendererExtensionRegistry registry;
    return registry;
}

void RendererExtensionRegistry::add(ExtensionType type) {
    remove(type.id);
    types_.push_back(std::move(type));
    std::stable_sort(types_.begin(), types_.end(),
                     [](const ExtensionType& a, const ExtensionType& b) { return a.order != b.order ? a.order < b.order : a.id < b.id; });
    ++version_;
}

void RendererExtensionRegistry::remove(std::string_view id) {
    auto it = std::find_if(types_.begin(), types_.end(), [&](const ExtensionType& t) { return t.id == id; });
    if (it == types_.end()) return;
    types_.erase(it);
    ++version_;
}

const ExtensionType* RendererExtensionRegistry::find(std::string_view id) const {
    for (const ExtensionType& t : types_)
        if (t.id == id) return &t;
    return nullptr;
}

}  // namespace me::render
