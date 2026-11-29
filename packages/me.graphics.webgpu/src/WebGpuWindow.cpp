// The WebGPU WindowBackend (WindowBackend.h): WebGpuDevice + imgui_impl_wgpu, registered by the package.
#include <imgui.h>
#include <imgui_impl_wgpu.h>

#include "WebGpuDevice.h"
#include "me/render/WebGpuBackend.h"
#include "me/render/WindowBackend.h"

namespace me::render {

namespace {

unsigned g_errors = 0;  // of devices already shut down

class WebGpuWindow final : public WindowBackend {
public:
    ~WebGpuWindow() override { shutdown(); }

    bool init(SDL_Window* window, const ContextSettings& settings, std::string* error) override {
        return device_.init(window, settings, error);
    }
    void shutdown() override {
        g_errors += device_.errorCount();
        device_.shutdown();
    }
    rhi::Device& device() override { return device_; }

    bool initUi(std::string* error) override {
        ImGui_ImplWGPU_InitInfo init;
        init.Device = device_.device();
        init.NumFramesInFlight = static_cast<int>(rhi::Device::kFramesInFlight);
        init.RenderTargetFormat = device_.surfaceFormat();
        if (!ImGui_ImplWGPU_Init(&init)) {
            if (error) *error = "ImGui_ImplWGPU_Init failed";
            return false;
        }
        ui_ = true;
        return true;
    }
    void shutdownUi() override {
        if (ui_) ImGui_ImplWGPU_Shutdown();
        ui_ = false;
    }
    void newUiFrame() override { ImGui_ImplWGPU_NewFrame(); }
    // imgui_impl_wgpu draws a WGPUTextureView as ImTextureID
    uint64_t addUiTexture(rhi::TextureView view) override {
        return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(device_.nativeView(view)));
    }
    void removeUiTexture(uint64_t) override {}

    void resized() override { device_.resized(); }
    bool setVsync(bool on) override {
        device_.setVsync(on);
        return true;
    }
    bool beginFrame(rhi::CommandList*& commands, uint32_t& frameIndex) override { return device_.beginFrame(commands, frameIndex); }
    void endFrame(ImDrawData* ui) override {
        device_.endFrame([ui](WGPURenderPassEncoder pass) {
            if (ui) ImGui_ImplWGPU_RenderDrawData(ui, pass);
        });
    }

    unsigned errors() const { return device_.errorCount(); }

private:
    webgpu::WebGpuDevice device_;
    bool ui_ = false;
};

int g_registered = 0;

}  // namespace

void registerWebGpuBackend() {
    if (g_registered++) return;
    registerWindowBackend(rhi::Backend::WebGPU, [] { return std::make_unique<WebGpuWindow>(); });
}

void unregisterWebGpuBackend() {
    if (g_registered == 0 || --g_registered) return;
    unregisterWindowBackend(rhi::Backend::WebGPU);
}

unsigned webGpuErrorCount() { return g_errors; }

}  // namespace me::render
