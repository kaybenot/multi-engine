// The WebGPU WindowBackend (WindowBackend.h): WebGpuDevice + imgui_impl_wgpu, registered by the package.
#include <imgui.h>
#include <imgui_impl_wgpu.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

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
        return startUi(error);
    }
    bool startUi(std::string* error) {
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
#ifdef __EMSCRIPTEN__
    uint32_t hdrOutputs(bool, std::string*) override { return 1u << static_cast<uint32_t>(HdrOutput::ScRgb); }
    // The page's display: whether it shows more than white, not how much more.
    bool hdrDisplay(HdrDisplay& display) override {
        if (asked_-- <= 0) {  // (another monitor, a setting of the system: seen within two seconds)
            asked_ = 120;
            high_ = MAIN_THREAD_EM_ASM_INT({
                return typeof GPUCanvasContext !== 'undefined' && 'getConfiguration' in GPUCanvasContext.prototype && window.matchMedia &&
                    window.matchMedia("(dynamic-range: high)").matches ? 1 : 0;
            }) != 0;
        }
        display.enabled = high_;
        display.white = 203.0f;
        display.peak = 0.0f;
        return true;
    }
    bool setHdr(const HdrState& state, bool, std::string*) override {
        const bool on = state.active && state.output != HdrOutput::Simulate;
        if (on != device_.hdr()) {
            device_.setHdr(on);
            if (ui_) {  // its pipeline is made for one format (called between frames)
                ImGui_ImplWGPU_Shutdown();
                ui_ = startUi(nullptr);
            }
        }
        return on == state.active;
    }
#else
    uint32_t hdrOutputs(bool, std::string* reason) override {
        if (reason) *reason = "HDR needs Vulkan (this game runs with WebGPU)";
        return 0;
    }
    bool setHdr(const HdrState& state, bool, std::string* reason) override {
        if (state.active && reason) *reason = "HDR needs Vulkan (this game runs with WebGPU)";
        return !state.active;
    }
#endif
    double waitForFrame() override { return device_.waitForFrame(); }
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
#ifdef __EMSCRIPTEN__
    int asked_ = 0;
    bool high_ = false;
#endif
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
