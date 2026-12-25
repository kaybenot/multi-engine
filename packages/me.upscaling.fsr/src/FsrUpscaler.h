#pragma once
// AMD FSR as an upscaler of the renderer (me/render/Upscaler.h).
#include <unordered_map>

#include "FsrLibrary.h"
#include "me/render/Upscaler.h"

namespace me::render::fsr {

class FsrUpscaler final : public Upscaler {
public:
    const char* id() const override { return "fsr"; }
    const char* name() const override { return "AMD FSR"; }
    bool available(rhi::Device& device, std::string* reason) override;
    int preference(rhi::Device& device) override;
    bool prepare(rhi::Device& device, const TemporalFrame& frame, std::string* error) override;
    void record(rhi::Device& device, rhi::CommandList& cmd, const TemporalFrame& frame) override;
    void dropView(rhi::Device& device, uint32_t view) override;
    void forgetDevice();  // the device goes: what was known of it, and every context left

private:
    struct View {
        ffxContext context = nullptr;
        uint32_t renderWidth = 0, renderHeight = 0, outputWidth = 0, outputHeight = 0;
        bool fresh = true;  // no history yet
    };
    std::unordered_map<uint32_t, View> views_;
    const rhi::Device* asked_ = nullptr;  // the device reason_ is about
    std::string reason_;                  // empty: available
};

}  // namespace me::render::fsr
