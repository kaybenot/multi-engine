#pragma once
// A window with the GPU device (RHI) and Dear ImGui set up — shared by the editor and the game client.
// The graphics API behind it is a WindowBackend (WindowBackend.h): Vulkan (built in) or one a
// package registers (me.graphics.webgpu), chosen by AppWindowSettings::context.backend.
//
//   AppWindow app;
//   app.init(settings, &error);
//   while (app.pollEvents([&](const SDL_Event& e) { ... })) {
//       app.beginUi();            // ImGui::NewFrame
//       ... ImGui windows ...
//       app.endFrame([&](rhi::CommandList& cmd, uint32_t frame) { renderer.render(cmd, frame, ...); });
//   }
//   app.shutdown();
#include <functional>
#include <memory>
#include <string>

#include "me/render/WindowBackend.h"
#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"

union SDL_Event;
struct SDL_Window;

namespace me::render {

class VulkanContext;

struct AppWindowSettings {
    std::string title = "Multi Engine";
    int width = 1600;
    int height = 900;
    bool maximized = false;
    bool fullscreen = false;
    ContextSettings context;
    std::string shaderDirectory;  // compiled shaders of the engine (for the render pipeline)
    std::string imguiIniFile;     // empty = do not save the UI layout
    bool docking = false;
    bool errorDialogs = true;     // a message box when no graphics API can run (off in tests)
};

// Fonts: ImGui::GetIO().Fonts->Fonts[0] = UI font, [1] = monospace.
class AppWindow {
public:
    AppWindow();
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
    void endFrame(const std::function<void(rhi::CommandList& cmd, uint32_t frameIndex)>& renderScene);

    // An image the renderer drew into (ShaderReadOnly), as an ImGui texture: draw it with
    // ImGui::Image. Recreated when the view changes (the renderer resized its target).
    uint64_t sceneTexture(rhi::TextureView view);

    SDL_Window* window() const { return window_; }
    // The GPU device (renderers create everything through it).
    rhi::Device& device() { return backend_->device(); }
    // The Vulkan backend itself (places marked Vulkan-only); nullptr on another API.
    VulkanContext* vulkan();
    const std::string& shaderDirectory() const { return shaderDirectory_; }
    void show();

    // The backend (UI textures of the free functions below).
    WindowBackend* backend() { return backend_.get(); }

private:
    int memorySampleIn_ = 0;
    SDL_Window* window_ = nullptr;
    std::unique_ptr<WindowBackend> backend_;
    std::string shaderDirectory_;
    uint64_t sceneTexture_ = 0;
    rhi::TextureView sceneView_;
    std::string iniFile_;
    bool imgui_ = false;
    bool uiBackend_ = false;
    bool sdl_ = false;
    bool quit_ = false;
};

// UI textures (Dear ImGui) for code that draws images in windows (previews, thumbnails, UI
// documents): an image in ShaderReadOnly as an ImTextureID, and its release once the GPU is done
// with the frames that may still use it. Valid while an AppWindow exists.
uint64_t uiAddTexture(rhi::TextureView view);
void uiRemoveTexture(uint64_t texture);

}  // namespace me::render
