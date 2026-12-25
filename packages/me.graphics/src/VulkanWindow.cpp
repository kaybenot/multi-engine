// The Vulkan WindowBackend (WindowBackend.h): VulkanContext + imgui_impl_vulkan. Built into
// me.graphics; AppWindow uses it unless another API is chosen.
#include "VulkanWindow.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_vulkan.h>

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
        return context_.init(window, settings, error);
    }
    void shutdown() override { context_.shutdown(); }
    rhi::Device& device() override { return context_; }

    bool initUi(std::string* error) override {
        swapchainFormat_ = context_.swapchainFormat();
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
        init.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &swapchainFormat_;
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
        // the UI on the swapchain image (imgui_impl_vulkan records into the native command buffer)
        context_.endFrame(frame_, [&](VkCommandBuffer cmd) {
            const float clear[4] = {0.06f, 0.06f, 0.07f, 1.0f};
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
    VulkanContext::Frame frame_;
    VkFormat swapchainFormat_ = VK_FORMAT_UNDEFINED;
    bool ui_ = false;
};

}  // namespace

std::unique_ptr<WindowBackend> createVulkanWindow() { return std::make_unique<VulkanWindow>(); }

VulkanContext* vulkanContextOf(WindowBackend* backend) {
    if (!backend || backend->device().caps().backend != rhi::Backend::Vulkan) return nullptr;
    return &static_cast<VulkanWindow*>(backend)->context_;
}

}  // namespace me::render
