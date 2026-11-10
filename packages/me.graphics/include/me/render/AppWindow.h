#pragma once
// A window with Vulkan and Dear ImGui set up — shared by the editor and the game client.
//
//   AppWindow app;
//   app.init(settings, &error);
//   while (app.pollEvents([&](const SDL_Event& e) { ... })) {
//       app.beginUi();            // ImGui::NewFrame
//       ... ImGui windows ...
//       app.endFrame([&](VkCommandBuffer cmd, uint32_t frame) { renderer.render(cmd, frame, ...); });
//   }
//   app.shutdown();
#include <functional>
#include <string>

#include <volk.h>

#include "me/render/VulkanContext.h"

union SDL_Event;
struct SDL_Window;

namespace me::render {

struct AppWindowSettings {
    std::string title = "Multi Engine";
    int width = 1600;
    int height = 900;
    bool maximized = false;
    bool fullscreen = false;
    ContextSettings context;
    std::string shaderDirectory;  // compiled *.spv of the engine (for the render pipeline)
    std::string imguiIniFile;     // empty = do not save the UI layout
    bool docking = false;
};

// Fonts: ImGui::GetIO().Fonts->Fonts[0] = UI font, [1] = monospace.
class AppWindow {
public:
    AppWindow() = default;
    ~AppWindow();
    AppWindow(const AppWindow&) = delete;
    AppWindow& operator=(const AppWindow&) = delete;

    bool init(const AppWindowSettings& settings, std::string* error);
    void shutdown();

    // Processes pending SDL events (ImGui sees them first). Returns false once the app should
    // quit (requestQuit() was called). handler may be empty.
    bool pollEvents(const std::function<void(const SDL_Event&)>& handler);
    void requestQuit() { quit_ = true; }
    bool minimized() const;

    void beginUi();
    // Records the scene (callback), then the UI on top, and presents.
    void endFrame(const std::function<void(VkCommandBuffer cmd, uint32_t frameIndex)>& renderScene);

    // An image the renderer drew into (SHADER_READ_ONLY_OPTIMAL), as an ImGui texture: draw it
    // with ImGui::Image. Recreated when the view changes (the renderer resized its target).
    VkDescriptorSet sceneTexture(VkImageView view);

    SDL_Window* window() const { return window_; }
    VulkanContext& context() { return context_; }
    const std::string& shaderDirectory() const { return shaderDirectory_; }
    void show();

private:
    SDL_Window* window_ = nullptr;
    VulkanContext context_;
    std::string shaderDirectory_;
    VkFormat swapchainFormat_ = VK_FORMAT_UNDEFINED;
    VkDescriptorSet sceneTexture_ = VK_NULL_HANDLE;
    VkImageView sceneView_ = VK_NULL_HANDLE;
    std::string iniFile_;
    bool imgui_ = false;
    bool sdl_ = false;
    bool quit_ = false;
};

}  // namespace me::render
