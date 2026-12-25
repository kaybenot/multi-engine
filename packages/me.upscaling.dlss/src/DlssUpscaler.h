#pragma once
// NVIDIA DLSS Super Resolution (and DLAA at full size) as an upscaler of the renderer (me/render/Upscaler.h).
#include <unordered_map>

#include "Streamline.h"
#include "me/render/Upscaler.h"

namespace me::render::dlss {

class DlssUpscaler final : public Upscaler {
public:
    const char* id() const override { return "dlss"; }
    const char* name() const override { return "NVIDIA DLSS"; }
    bool available(rhi::Device& device, std::string* reason) override;
    int preference(rhi::Device&) override { return 3; }
    bool prepare(rhi::Device& device, const TemporalFrame& frame, std::string* error) override;
    void record(rhi::Device& device, rhi::CommandList& cmd, const TemporalFrame& frame) override;
    void dropView(rhi::Device& device, uint32_t view) override;
    void forgetDevice();

private:
    struct View {
        sl::DLSSMode mode = sl::DLSSMode::eOff;
        uint32_t renderWidth = 0, renderHeight = 0, outputWidth = 0, outputHeight = 0;
        bool fresh = true;  // no history yet
    };
    bool functions();
    std::unordered_map<uint32_t, View> views_;
    const rhi::Device* asked_ = nullptr;  // the device reason_ is about
    std::string reason_;                  // empty: available
    PFun_slDLSSGetOptimalSettings* optimalSettings_ = nullptr;
    PFun_slDLSSSetOptions* setOptions_ = nullptr;
};

}  // namespace me::render::dlss
