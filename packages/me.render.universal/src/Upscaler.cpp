#include "me/render/Upscaler.h"

#include <algorithm>
#include <cmath>

namespace me::render {

uint32_t Upscaler::jitterPhases(float ratio) const {
    return static_cast<uint32_t>(std::ceil(8.0f * std::max(ratio, 1.0f) * std::max(ratio, 1.0f) - 0.01f));
}

float Upscaler::mipBias(float scale) const { return std::log2(std::clamp(scale, 0.1f, 1.0f)) - 1.0f; }

Upscalers& Upscalers::instance() {
    static Upscalers upscalers;
    return upscalers;
}

void Upscalers::add(Upscaler* upscaler) {
    if (!upscaler) return;
    if (Upscaler* old = find(upscaler->id())) std::erase(all_, old);
    all_.push_back(upscaler);
    std::stable_sort(all_.begin(), all_.end(), [](const Upscaler* a, const Upscaler* b) { return std::string_view(a->id()) < b->id(); });
    ++version_;
}

void Upscalers::remove(Upscaler* upscaler) {
    std::erase(all_, upscaler);
    ++version_;
}

Upscaler* Upscalers::find(std::string_view id) const {
    for (Upscaler* u : all_)
        if (id == u->id()) return u;
    return nullptr;
}

Upscaler* Upscalers::choose(rhi::Device& device, std::string_view id) const {
    if (id.empty()) return nullptr;
    if (Upscaler* named = find(id); named && named->available(device, nullptr)) return named;
    Upscaler* best = nullptr;
    for (Upscaler* u : all_)
        if (u->available(device, nullptr) && (!best || u->preference(device) > best->preference(device))) best = u;
    return best;
}

}  // namespace me::render
