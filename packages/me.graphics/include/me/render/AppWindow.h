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
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "me/render/Hdr.h"
#include "me/render/WindowBackend.h"
#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"

union SDL_Event;
struct SDL_Window;
struct ImGuiContext;

namespace me::render {

class VulkanContext;

// How the window covers the screen (the game client: C# DisplaySettings.WindowMode).
enum class WindowMode : uint8_t {
    Windowed = 0,    // a window with a frame, of its own size
    Borderless = 1,  // without a frame over the whole display, at the desktop's resolution
    Fullscreen = 2,  // exclusive full screen: the display switches to the chosen resolution
};
const char* windowModeName(WindowMode mode);  // "windowed", "borderless", "fullscreen"

// The size of a window's inside that fits with its frame into the part of a display that is free: at most `width` x `height`
// (the same proportions, whole pixels). A window as large as the display has its title bar outside of it and looks like full screen.
struct WindowSize {
    int width = 0;
    int height = 0;
};
WindowSize fitWindow(int width, int height, int freeWidth, int freeHeight);

// A resolution the window's display offers for exclusive full screen, in pixels.
struct DisplayResolution {
    int width = 0;
    int height = 0;
    float refreshRate = 0.0f;  // Hz, the highest the display offers at this size (0: unknown)
};

struct AppWindowSettings {
    std::string title = "Multi Engine";
    int width = 1600;   // Windowed: the window's size; Fullscreen: the resolution (pixels)
    int height = 900;
    bool maximized = false;
    bool fitDisplay = false;  // Windowed: not larger than what fits on the display with its frame (fitWindow)
    WindowMode windowMode = WindowMode::Windowed;
    ContextSettings context;
    std::string shaderDirectory;  // compiled shaders of the engine (for the render pipeline)
    std::string imguiIniFile;     // empty = do not save the UI layout
    bool docking = false;
    std::span<const unsigned char> icon;  // the window's icon, a PNG file in memory; empty = the system's (Windows: the executable's)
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

    // Before pollEvents(): waits for the GPU as endFrame() would have to, so that the frame is made from input read after
    // the wait instead of before it. Returns how long it took in milliseconds (0: the GPU was not the limit).
    double waitForFrame();
    // Frames are handed to the GPU one at a time: endFrame() waits for the end of the frame before right before it submits
    // (recording still runs beside the GPU's work). A present needs the GPU for a moment, and with the next frame queued
    // already it may get it only after that frame: two pictures reach the display together, then none for two frames.
    // What Device::submitAsync() was given meanwhile (uploads) goes with the frame too.
    // The end of a frame is not the end of its present, and a game that submits at once (little CPU work) still gets in
    // between: pauseUs is the least time from the end of a frame to the next submit, in microseconds (at most a sixth of a
    // short frame; 0: none). A frame that comes later anyway does not wait. A millisecond was enough on an RTX 3070, 0.3 ms
    // not always.
    // False when the graphics API does not do it. Without effect while a frame generator is active.
    static constexpr uint32_t kPresentPauseUs = 1000;
    bool holdSubmits(bool on, uint32_t pauseUs = kPresentPauseUs);
    WindowBackend::Held held() const;  // the last endFrame()'s wait for that
    // Processes pending SDL events (ImGui sees them first). Returns false once the app should
    // quit (requestQuit() was called). handler may be empty.
    bool pollEvents(const std::function<void(const SDL_Event&)>& handler);
    // Waits up to `milliseconds` for an SDL event (left in the queue for pollEvents). Another thread
    // ends the wait early with SDL_PushEvent. A frame limiter's sleep that still answers at once.
    void waitEvents(int milliseconds);
    // Decides which events reach ImGui (false: ImGui does not see it; pollEvents' handler still does).
    // Empty: all. An agent driving the UI with virtual input keeps the real mouse and keyboard out.
    void setUiEventFilter(std::function<bool(const SDL_Event&)> filter) { uiFilter_ = std::move(filter); }
    // Runs in beginUi() after the platform backend's new frame, right before ImGui::NewFrame: the last word on this
    // frame's input (virtual input of an agent re-asserts its mouse position over the backend's). Empty: none.
    void setBeforeNewFrame(std::function<void()> fn) { beforeNewFrame_ = std::move(fn); }
    void requestQuit() { quit_ = true; }
    bool minimized() const;
    bool hidden() const;

    // ---- offscreen frames (docs/design/agent-mode.md)
    // While on, frames are drawn into an image instead of the window and nothing is presented: the UI
    // and the views keep working while the window is hidden or minimized, and the frame can be read
    // back (readFrame). ImGui lays out for width x height (UI units) and the image has width * scale x
    // height * scale pixels (scale: the window's pixel density, 1 in the background). False when the
    // graphics API cannot draw offscreen (frames go to the window as before).
    bool setOffscreen(bool on, int width = 0, int height = 0, float scale = 1.0f);
    bool offscreen() const { return offscreen_; }
    int offscreenWidth() const { return offscreenW_; }
    int offscreenHeight() const { return offscreenH_; }
    // The window's size in UI units and its pixel density (what an offscreen frame of the visible
    // window's size uses), even while minimized: the last size it had.
    void windowSize(int& width, int& height, float& scale) const;
    // The last offscreen frame as RGBA8 rows (waits for the GPU).
    bool readFrame(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height);

    // Shows the window; activate = false: without taking the focus from the program in front (SDL hint
    // SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN), which a full-screen game keeps.
    void show(bool activate);
    void hide();

    // ---- the window as a player sets it (the game client's display settings; main thread only)
    WindowMode windowMode() const;
    // Windowed: the window gets width x height pixels, or as much of that as fits on its display with the frame around it
    // (fitWindow), centered; Fullscreen: the display mode of
    // that size (the closest larger one when there is none); Borderless: the desktop's resolution (size ignored).
    // While frames are drawn offscreen only the frame's size follows (Windowed). False: `error` says why.
    bool setWindowMode(WindowMode mode, int width, int height, std::string* error = nullptr);
    // The window's size in pixels (Fullscreen: the display mode's).
    void sizeInPixels(int& width, int& height) const;
    // The resolutions of the window's display, largest first, one per size.
    std::vector<DisplayResolution> displayResolutions() const;
    bool vsync() const { return vsync_; }
    // False: this graphics API cannot change it while running.
    bool setVsync(bool on);
    // ---- HDR (docs/design/hdr-output.md)
    // Asks for HDR output (or none) and its brightness. Takes effect with the next beginUi(); costs nothing when nothing
    // changed. What came of it is in hdr(): the display may not have HDR, or lose it (the window is moved to another
    // monitor, HDR is turned off in the system) and get it back, which the window follows by itself.
    void setHdr(const HdrRequest& request) { hdrRequest_ = request; }
    const HdrRequest& hdrRequest() const { return hdrRequest_; }
    // The state of the frame being drawn: the same from one beginUi() to the next. Renderers whose picture this window
    // shows take it (SceneRenderer::setHdr). Offscreen frames are ordinary pictures (HdrOutput::Simulate: with the HDR path).
    const HdrState& hdr() const { return hdr_; }

    // ImGui's copy / paste use a buffer of their own instead of the system clipboard (an agent
    // working the UI must not overwrite what the user copied). Off: the system clipboard again.
    void setPrivateClipboard(bool on);
    bool privateClipboard() const { return privateClipboard_; }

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
    void show() { show(true); }

    // The backend (UI textures of the free functions below).
    WindowBackend* backend() { return backend_.get(); }

private:
    void updateHdr();
    HdrRequest hdrRequest_;
    HdrState hdr_;
    HdrDisplay hdrDisplay_;          // last frame's
    HdrOutput hdrAsked_ = HdrOutput::Off;
    bool hdrDisplayChanged_ = true;  // an event said so: the driver is asked again
    int memorySampleIn_ = 0;
    void takeGpuTimes();
    bool placeWindowed(int w, int h);
    struct SentFrame {
        uint64_t number = UINT64_MAX;  // rhi::Device::frameNumber()
        uint64_t frame = 0;            // perf::frames() while it ran
    };
    SentFrame sent_[rhi::Device::kFramesInFlight * 2];  // which frame of the statistics the GPU's times belong to
    std::function<bool(const SDL_Event&)> uiFilter_;
    std::function<void()> beforeNewFrame_;
    bool offscreen_ = false;
    int offscreenW_ = 0, offscreenH_ = 0;
    float offscreenScale_ = 1.0f;
    bool privateClipboard_ = false;
    bool vsync_ = true;
    std::string clipboard_;  // the private clipboard
    const char* (*systemGetClipboard_)(::ImGuiContext*) = nullptr;
    void (*systemSetClipboard_)(::ImGuiContext*, const char*) = nullptr;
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
    std::vector<std::pair<std::chrono::steady_clock::time_point, uint32_t>> shown_;  // when a frame was presented, its pictures: the last half second
    std::chrono::steady_clock::time_point presented_{};  // when the last picture was handed to the display
};

// UI textures (Dear ImGui) for code that draws images in windows (previews, thumbnails, UI
// documents): an image in ShaderReadOnly as an ImTextureID, and its release once the GPU is done
// with the frames that may still use it. Valid while an AppWindow exists.
uint64_t uiAddTexture(rhi::TextureView view);
void uiRemoveTexture(uint64_t texture);

}  // namespace me::render
