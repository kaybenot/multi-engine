// The Vulkan WindowBackend (WindowBackend.h): VulkanContext + imgui_impl_vulkan. Built into
// me.graphics; AppWindow uses it unless another API is chosen.
#include "VulkanWindow.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_vulkan.h>

#include "me/core/Log.h"
#include "me/render/FrameGeneration.h"
#include "me/render/VulkanAddon.h"
#include "me/render/VulkanContext.h"

namespace me::render {

namespace {

class VulkanWindow final : public WindowBackend {
public:
    ~VulkanWindow() override { shutdown(); }

    uint64_t windowFlags() const override { return SDL_WINDOW_VULKAN; }
    bool init(SDL_Window* window, const ContextSettings& settings, std::string* error) override {
        shaderDirectory_ = settings.shaderDirectory;
        return context_.init(window, settings, error);
    }
    void shutdown() override {
        if (display_ || frameImage_) {
            context_.waitIdle();
            display_.shutdown();
            destroyFrameImage();
        }
        context_.shutdown();
    }
    rhi::Device& device() override { return context_; }

    bool initUi(std::string* error) override {
        uiFormat_ = context_.swapchainFormat();
        ImGui_ImplVulkan_InitInfo init{};
        init.ApiVersion = context_.apiVersion();  // 1.2: ImGui takes the KHR names of dynamic rendering
        init.Instance = context_.instance();
        init.PhysicalDevice = context_.physicalDevice();
        init.Device = context_.device();
        init.QueueFamily = context_.queueFamily();
        init.Queue = context_.queue();
        init.DescriptorPoolSize = 4096;  // one per picture the UI shows
        init.MinImageCount = 2;
        init.ImageCount = context_.swapchainImageCount();
        // without dynamic rendering (Vulkan 1.1): ImGui draws into the swapchain's render pass
        init.UseDynamicRendering = context_.dynamicRendering();
        init.PipelineInfoMain.RenderPass = context_.dynamicRendering() ? VK_NULL_HANDLE : context_.swapchainRenderPass();
        init.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
        init.PipelineInfoMain.PipelineRenderingCreateInfo = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        init.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
        init.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &uiFormat_;
        if (!ImGui_ImplVulkan_Init(&init)) {
            if (error) *error = "ImGui_ImplVulkan_Init failed";
            return false;
        }
        ui_ = true;
        return true;
    }
    void shutdownUi() override {
        if (ui_) ImGui_ImplVulkan_Shutdown();
        ui_ = false;
    }
    void newUiFrame() override { ImGui_ImplVulkan_NewFrame(); }
    uint64_t addUiTexture(rhi::TextureView view) override {
        const VkDescriptorSet set =
            ImGui_ImplVulkan_AddTexture(reinterpret_cast<VkImageView>(static_cast<uintptr_t>(view.value)), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(set));
    }
    void removeUiTexture(uint64_t texture) override {
        ImGui_ImplVulkan_RemoveTexture(reinterpret_cast<VkDescriptorSet>(static_cast<uintptr_t>(texture)));
    }

    void resized() override { context_.requestSwapchainRebuild(); }
    bool setVsync(bool on) override {
        context_.setVsync(on);
        return true;
    }
    uint32_t hdrOutputs(bool refresh, std::string* reason) override {
        const uint32_t outputs = context_.hdrOutputs(refresh);
        if (outputs == 0 && reason)
            *reason = context_.dynamicRendering() ? "the graphics driver offers no HDR for this window" : "this graphics card's driver is too old for HDR";
        return outputs;
    }
    bool setHdr(const HdrState& state, bool retry, std::string* reason) override {
        if (retry) {
            context_.retryHdr();
            displayFailure_.clear();
        }
        hdr_ = state;
        const HdrOutput output = state.active && state.output != HdrOutput::Simulate ? state.output : HdrOutput::Off;
        if (state.active) {
            if (output != HdrOutput::Off && context_.hdrFailed() == output) {
                if (reason) *reason = context_.hdrFailure();
                hdr_.active = false;
            } else if (!context_.dynamicRendering()) {
                if (reason) *reason = "this graphics card's driver is too old for HDR";
                hdr_.active = false;
            } else if (std::string why; !display_ && displayFailure_.empty() && !display_.init(context_, shaderDirectory_, &why)) {
                displayFailure_ = why;
                logWarn("HDR: {}", why);
            }
            if (!display_ && hdr_.active) {
                if (reason) *reason = displayFailure_;
                hdr_.active = false;
            }
        }
        context_.setHdrOutput(hdr_.active ? output : HdrOutput::Off, state.peak, state.paperWhite);
        return hdr_.active == state.active;
    }
    double waitForFrame() override { return context_.waitForFrame(); }
    bool holdSubmits(bool on) override {
        context_.holdSubmits(on);
        return true;
    }
    Held held() const override { return context_.held(); }
    bool holdPresents(const PresentHolding& holding) override { return context_.holdPresents(holding); }
    bool beginFrame(rhi::CommandList*& commands, uint32_t& frameIndex) override {
        // frame generation: turned on or off, the swapchain is made again through its library (or without it)
        FrameGenerator* wanted = context_.offscreen() ? nullptr : FrameGeneration::instance().requested();
        context_.setFrameGenerator(wanted ? wanted->vulkan() : nullptr);
        if (!context_.beginFrame(frame_)) return false;
        commands = frame_.commands;
        frameIndex = frame_.frameIndex;
        return true;
    }
    void endFrame(ImDrawData* ui) override {
        const float clear[4] = {0.06f, 0.06f, 0.07f, 1.0f};
        if (hdr_.active && ensureFrameImage(frame_.extent.width, frame_.extent.height)) {
            endHdrFrame(ui, clear);
            return;
        }
        if (frameImage_ && !hdr_.active) destroyFrameImage();  // (HDR was turned off: its memory back)
        useUiFormat(context_.offscreen() ? context_.sdrFormat() : context_.swapchainFormat());
        // the UI on the swapchain image (imgui_impl_vulkan records into the native command buffer)
        context_.endFrame(frame_, [&](VkCommandBuffer cmd) {
            context_.beginSwapchainPass(cmd, clear);
            if (ui) ImGui_ImplVulkan_RenderDrawData(ui, cmd);
            context_.endSwapchainPass(cmd);
        });
    }

    bool setOffscreen(bool on, uint32_t width, uint32_t height) override {
        context_.setOffscreen(on, width, height);
        return true;
    }
    bool readOffscreen(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height) override {
        return context_.readOffscreen(rgba, width, height);
    }

    VulkanContext context_;

private:
    static constexpr rhi::Format kFrameFormat = rhi::Format::RGBA16Float;

    // ImGui's pipeline is made for the format it draws into.
    void useUiFormat(VkFormat format) {
        if (!ui_ || format == uiFormat_ || !context_.dynamicRendering()) return;
        context_.idle();  // frames drawn with the old one
        uiFormat_ = format;
        ImGui_ImplVulkan_PipelineInfo info{};
        info.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
        info.PipelineRenderingCreateInfo = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        info.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
        info.PipelineRenderingCreateInfo.pColorAttachmentFormats = &uiFormat_;
        ImGui_ImplVulkan_CreateMainPipeline(&info);
    }

    bool ensureFrameImage(uint32_t width, uint32_t height) {
        if (frameImage_) {
            const rhi::TextureDesc& d = context_.textureDesc(frameImage_);
            if (d.width == width && d.height == height) return true;
            destroyFrameImage();
        }
        rhi::TextureDesc desc;
        desc.format = kFrameFormat;
        desc.width = width;
        desc.height = height;
        desc.usage = rhi::texture_usage::ColorAttachment | rhi::texture_usage::Sampled;
        desc.dedicated = true;
        desc.name = "HDR frame";
        frameImage_ = context_.createTexture(desc);
        if (!frameImage_) return false;
        frameView_ = context_.createView(frameImage_, {});
        return static_cast<bool>(frameView_);
    }
    void destroyFrameImage() {  // (once the GPU is done with it)
        if (frameView_) context_.destroyView(frameView_);
        if (frameImage_) context_.destroyTexture(frameImage_);
        frameView_ = {};
        frameImage_ = {};
    }

    // The UI over the scene in half floats, then all of it in the display's encoding onto the swapchain image.
    void endHdrFrame(ImDrawData* ui, const float clear[4]) {
        useUiFormat(static_cast<VkFormat>(kFrameFormat));
        // a swapchain without HDR (the display's could not be made, just now): the picture as an SDR display shows it
        HdrState state = hdr_;
        if (context_.offscreen() || context_.hdrOutput() != state.output) state.output = HdrOutput::Simulate;
        const VkFormat format = context_.offscreen() ? context_.sdrFormat() : context_.swapchainFormat();
        const VkExtent2D extent = frame_.extent;
        context_.endFrame(frame_, [&](VkCommandBuffer cmd) {
            commands_.reset();
            rhi::imageBarrier(commands_, frameImage_, rhi::aspect::Color, rhi::Layout::Undefined, rhi::Layout::ColorAttachment, rhi::stage::FragmentShader, 0,
                              rhi::stage::ColorAttachmentOutput, rhi::access::ColorAttachmentWrite);
            context_.record(cmd, commands_);
            context_.beginColorPass(cmd, context_.nativeView(frameView_), extent, clear);
            if (ui) ImGui_ImplVulkan_RenderDrawData(ui, cmd);
            context_.endSwapchainPass(cmd);
            commands_.reset();
            rhi::imageBarrier(commands_, frameImage_, rhi::aspect::Color, rhi::Layout::ColorAttachment, rhi::Layout::ShaderReadOnly,
                              rhi::stage::ColorAttachmentOutput, rhi::access::ColorAttachmentWrite, rhi::stage::FragmentShader,
                              rhi::access::ShaderSampledRead);
            const rhi::TextureView target{static_cast<uint64_t>(reinterpret_cast<uintptr_t>(frame_.swapchainView))};
            display_.record(commands_, frameView_, target, static_cast<rhi::Format>(format), extent.width, extent.height, state, true);
            context_.record(cmd, commands_);
        });
    }

    std::string shaderDirectory_;
    HdrState hdr_;
    DisplayPass display_;
    std::string displayFailure_;
    rhi::Texture frameImage_;
    rhi::TextureView frameView_;
    rhi::CommandList commands_;
    VulkanContext::Frame frame_;
    VkFormat uiFormat_ = VK_FORMAT_UNDEFINED;
    bool ui_ = false;
};

}  // namespace

std::unique_ptr<WindowBackend> createVulkanWindow() { return std::make_unique<VulkanWindow>(); }

VulkanContext* vulkanContextOf(WindowBackend* backend) {
    if (!backend || backend->device().caps().backend != rhi::Backend::Vulkan) return nullptr;
    return &static_cast<VulkanWindow*>(backend)->context_;
}

}  // namespace me::render
