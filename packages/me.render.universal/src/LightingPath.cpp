#include "me/render/LightingPath.h"

#include <algorithm>

namespace me::render {

LightingPathRegistry& LightingPathRegistry::instance() {
    static LightingPathRegistry registry;
    return registry;
}

void LightingPathRegistry::add(LightingPathType type) {
    remove(type.id);
    types_.push_back(std::move(type));
    std::stable_sort(types_.begin(), types_.end(), [](const LightingPathType& a, const LightingPathType& b) { return a.id < b.id; });
    ++version_;
}

void LightingPathRegistry::remove(std::string_view id) {
    auto it = std::find_if(types_.begin(), types_.end(), [&](const LightingPathType& t) { return t.id == id; });
    if (it == types_.end()) return;
    types_.erase(it);
    ++version_;
}

const LightingPathType* LightingPathRegistry::find(std::string_view id) const {
    for (const LightingPathType& t : types_)
        if (t.id == id) return &t;
    return nullptr;
}

const LightingPathType* LightingPathRegistry::forPath(RenderPath path, rhi::Tier tier) const {
    if (path == RenderPath::ClusteredForward) return nullptr;  // the renderer's own path
    for (const LightingPathType& t : types_) {
        if (t.path != path || !t.create) continue;
        if (t.tier == rhi::Tier::Full && tier == rhi::Tier::Compat) continue;
        return &t;
    }
    return nullptr;
}

bool gbufferEligible(const CompiledShader& shader) {
    return (shader.state.surface == SurfaceType::Standard || shader.state.surface == SurfaceType::Leaves) && surfacePictureEligible(shader);
}

bool surfacePictureEligible(const CompiledShader& shader) {
    const ShaderRenderState& s = shader.state;
    return !shader.gbufferSpirv.empty() && !s.transparent && !s.fullScreen && s.vertexSource == 0 && s.depthWrite &&
           (s.depthTest == DepthTest::LessEqual || s.depthTest == DepthTest::Less);
}

}  // namespace me::render
