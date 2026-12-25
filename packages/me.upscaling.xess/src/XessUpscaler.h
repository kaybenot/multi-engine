#pragma once
// Intel XeSS Super Resolution as an upscaler of the renderer (me/render/Upscaler.h).
#include <unordered_map>

#include "XessLibrary.h"
#include "me/render/Upscaler.h"

namespace me::render::xess {

class XessUpscaler final : public Upscaler {
public:
    const char* id() const override { return "xess"; }
    const char* name() const override { return "Intel XeSS"; }
    bool available(rhi::Device& device, std::string* reason) override;
    int preference(rhi::Device& device) override;
    float mipBias(float scale) const override;
    bool prepare(rhi::Device& device, const TemporalFrame& frame, std::string* error) override;
    void record(rhi::Device& device, rhi::CommandList& cmd, const TemporalFrame& frame) override;
    void dropView(rhi::Device& device, uint32_t view) override;
    void forgetDevice();  // the device goes: what was known of it, and every context left

private:
    struct View {
        xess_context_handle_t context = nullptr;
        uint32_t renderWidth = 0, renderHeight = 0, outputWidth = 0, outputHeight = 0;
        bool fresh = true;  // no history yet
    };
    std::unordered_map<uint32_t, View> views_;
    const rhi::Device* asked_ = nullptr;  // the device reason_ is about
    std::string reason_;                  // empty: available
};

/// XeSS's quality setting for a picture drawn at this size: the one whose own size is the nearest.
/// False: XeSS has none that takes it (drawn smaller than a third, or larger than shown).
bool qualityFor(const Library& lib, xess_context_handle_t context, uint32_t renderWidth, uint32_t renderHeight, uint32_t outputWidth, uint32_t outputHeight,
                xess_quality_settings_t& out);

}  // namespace me::render::xess
