#include "me/render/FrameGeneration.h"

#include <algorithm>

#include "me/core/Log.h"

namespace me::render {

FrameGeneration& FrameGeneration::instance() {
    static FrameGeneration generation;
    return generation;
}

void FrameGeneration::add(FrameGenerator* generator) {
    if (!generator) return;
    if (FrameGenerator* old = find(generator->id())) remove(old);
    generators_.push_back(generator);
    std::stable_sort(generators_.begin(), generators_.end(), [](const FrameGenerator* a, const FrameGenerator* b) { return std::string_view(a->id()) < b->id(); });
}

void FrameGeneration::remove(FrameGenerator* generator) {
    std::erase(generators_, generator);
    if (requested_ == generator) stop();
    if (failed_ == generator) failed_ = nullptr;
    // (active_ stays until the graphics backend let go of it: packages are unloaded after the window closed)
}

FrameGenerator* FrameGeneration::find(std::string_view id) const {
    for (FrameGenerator* g : generators_)
        if (id == g->id()) return g;
    return nullptr;
}

void FrameGeneration::request(rhi::Device& device, std::string_view id, std::string_view preferred, uint32_t frames) {
    FrameGenerator* chosen = nullptr;
    if (frames > 0) {
        const auto usable = [&](FrameGenerator* g) { return g && g != failed_ && g->available(device, nullptr); };
        for (FrameGenerator* wanted : {find(id), find(preferred)})
            if (!chosen && usable(wanted)) chosen = wanted;
        for (FrameGenerator* g : generators_)
            if (!chosen && usable(g)) chosen = g;
    } else {
        failed_ = nullptr;  // turned off and on again: another try
        failure_.clear();
    }
    requested_ = chosen;
    frames_ = chosen ? std::min(frames, std::max(chosen->maxFrames(device), 1u)) : 0;
}

void FrameGeneration::failed(FrameGenerator* generator, const std::string& why) {
    failed_ = generator;
    failure_ = why;
    if (requested_ == generator) stop();
    logWarn("frame generation: {} cannot run: {}", generator ? generator->name() : "?", why);
}

void FrameGeneration::shown(uint32_t pictures) {
    shown_ += pictures;
    counted_ = true;
}

uint32_t FrameGeneration::takeShown() {
    const uint32_t pictures = counted_ ? shown_ : 1;
    shown_ = 0;
    counted_ = false;
    return pictures;
}

}  // namespace me::render
