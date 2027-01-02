#pragma once
// The graphics backend behind an AppWindow: the GPU device, the swapchain of the window and the
// UI renderer (Dear ImGui) for one graphics API. Vulkan is built into me.graphics; other APIs
// come from packages (me.graphics.webgpu) that register their backend when they are loaded.
//
// AppWindow picks one at start (ContextSettings::backend) and talks to it through this interface:
// a few calls per frame, never per draw (draws go into the rhi::CommandList).
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "me/render/Hdr.h"
#include "me/rhi/CommandList.h"
#include "me/rhi/Rhi.h"

struct SDL_Window;
struct ImDrawData;

namespace me::render {

/// What the device is created with (AppWindowSettings::context; command-line flags --rhi, --tier,
/// --validation, --no-vsync).
struct ContextSettings {
    bool validation = false;  ///< API validation (Vulkan: needs the validation layers of a Vulkan SDK)
    bool vsync = true;
    std::string shaderDirectory;  ///< compiled shaders of the engine (set by AppWindow)
    rhi::TierChoice tier = rhi::TierChoice::Auto;           ///< --tier=auto|full|compat
    /// What asked for the tier when it is not Auto (shown in the tier reason), e.g. "--tier=compat".
    std::string tierSource;
    /// The API tried first: Auto and Vulkan = Vulkan, WebGPU = WebGPU (--rhi=auto|vulkan|webgpu).
    rhi::BackendChoice backend = rhi::BackendChoice::Auto;
    /// When the first API cannot run, AppWindow tries the other one (Vulkan -> WebGPU, WebGPU ->
    /// Vulkan; docs/design/rhi.md §7). Off for an API named on the command line: it runs or fails.
    bool backendFallback = true;
    /// WebGPU: the native API Dawn uses ("d3d12", "d3d11", "vulkan", "warp": D3D12 on the CPU);
    /// empty: the first one that works of D3D12, D3D11, Vulkan (graphics cards only, not WARP).
    /// --rhi=webgpu-d3d11 and so on.
    std::string webgpuAdapter;
    /// What chose backend and tier, for the log and the F3 overlay (e.g. "--rhi=webgpu",
    /// "the player's setting"); empty = the defaults.
    std::string choiceSource;
    /// Which graphics card when there are several (--gpu=auto|integrated|discrete): auto takes the one
    /// with the Full tier, a discrete card before an integrated one; integrated prefers the card built
    /// into the CPU (an editor in the background leaves the discrete card to the user's game).
    enum class GpuPreference : uint8_t { Auto, Integrated, Discrete } gpuPreference = GpuPreference::Auto;
    /// Debug labels and object names reach the graphics API (graphics debuggers, validation
    /// messages; Vulkan: VK_EXT_debug_utils, WebGPU: debug groups and labels). The editor turns it
    /// on; game builds with --debug-markers. Without it label commands cost one skipped command.
    bool debugMarkers = false;
    /// Frame captures (Frame Debugger, F10 in development builds): every texture can be copied
    /// (TransferSrc) and captured passes can be replayed. The editor turns it on; game builds with
    /// --frame-capture.
    bool frameCapture = false;
    /// The persistent pipeline cache (docs/design/pipeline-cache.md): compiled pipelines kept on disk
    /// between runs, so the second start does not compile again. Empty directory: no cache. The
    /// game client puts it in the player's data folder (never the game's folder), the editor in the
    /// project's Library/ShaderCache.
    struct PipelineCache {
        std::string directory;
        /// The game's version (or anything that should start a fresh cache when it changes).
        std::string contentVersion;
        /// Larger caches are not written; the next run starts empty and writes a smaller one.
        uint64_t maxBytes = 256ull << 20;
        /// Threads compiling background pipelines (0 = automatic).
        unsigned threads = 0;
    } pipelineCache;
};

/// One graphics API behind an AppWindow (see the top of this file).
class WindowBackend {
public:
    virtual ~WindowBackend() = default;

    /// SDL window flags the API needs on the window (Vulkan: SDL_WINDOW_VULKAN).
    virtual uint64_t windowFlags() const { return 0; }
    /// Creates the device and the window's swapchain. `error` says why not (shown to players).
    virtual bool init(SDL_Window* window, const ContextSettings& settings, std::string* error) = 0;
    virtual void shutdown() = 0;
    virtual rhi::Device& device() = 0;

    /// The UI renderer (after ImGui::CreateContext and the SDL3 platform backend).
    virtual bool initUi(std::string* error) = 0;
    virtual void shutdownUi() = 0;
    virtual void newUiFrame() = 0;
    /// An image in ShaderReadOnly as an ImTextureID, and its release (now: callers defer it).
    virtual uint64_t addUiTexture(rhi::TextureView view) = 0;
    virtual void removeUiTexture(uint64_t texture) = 0;

    /// The window changed size: the swapchain is made again before the next frame.
    virtual void resized() = 0;
    /// Vertical sync on or off while running: the swapchain is made again before the next frame with
    /// the new present mode (off: mailbox / immediate when the display offers them, else still synced).
    /// False: this API cannot change it while running.
    virtual bool setVsync(bool /*on*/) { return false; }
    /// HDR (me/render/Hdr.h): the encodings the window can have on the display it is on, a bit (1 << HdrOutput) each.
    /// refresh: the display changed, or what the system does with it. `reason`: why there is none.
    virtual uint32_t hdrOutputs(bool /*refresh*/, std::string* reason) {
        if (reason) *reason = "this graphics API has no HDR output";
        return 0;
    }
    /// A window that is handed sRGB values above 1 as they are (a browser's canvas): what is known of its display, whose
    /// white is the UI's. False: the system tells (SDL), and the backend encodes the frame for the display.
    virtual bool hdrDisplay(HdrDisplay& /*display*/) { return false; }
    /// How the next frames are shown; state.active false: without HDR. False: that did not work (`reason`), not tried again
    /// until retry. Every frame before beginFrame, also when nothing changed.
    virtual bool setHdr(const HdrState& state, bool /*retry*/, std::string* /*reason*/) { return !state.active; }
    /// Starts a frame: the list the scene records into and the frame slot (0..kFramesInFlight-1).
    /// False when nothing can be drawn now (minimized, swapchain being made again).
    virtual bool beginFrame(rhi::CommandList*& commands, uint32_t& frameIndex) = 0;
    /// Draws the UI over the frame on the swapchain image, submits and presents.
    virtual void endFrame(ImDrawData* ui) = 0;

    /// Offscreen frames (docs/design/agent-mode.md): while on, frames are drawn into an image of
    /// width x height instead of the window and nothing is presented, so they can be drawn while the
    /// window is hidden or minimized. False: this API cannot (frames go to the window as before).
    virtual bool setOffscreen(bool on, uint32_t /*width*/, uint32_t /*height*/) { return !on; }
    /// The last frame drawn offscreen as RGBA8 rows (waits for the GPU). False when there is none.
    virtual bool readOffscreen(std::vector<uint8_t>& /*rgba*/, uint32_t& /*width*/, uint32_t& /*height*/) { return false; }

    /// Waits until the GPU is done with the frame whose slot the next one takes, as beginFrame would. How long, in milliseconds.
    virtual double waitForFrame() { return 0; }

    /// The wait of holdSubmits() in the last endFrame.
    struct Held {
        double ms = 0;        ///< how long (0: the GPU was done already)
        int64_t untilNs = 0;  ///< when the GPU was done with the frame before (steady clock)
    };
    /// Hands a frame to the GPU only when it is done with the one before, so that nothing stands behind a present. False:
    /// not possible here, or not needed.
    virtual bool holdSubmits(bool /*on*/) { return false; }
    virtual Held held() const { return {}; }

    /// What a held frame waits for besides the GPU, without vsync: the present of the frame before (AppWindow::holdPresents).
    enum class PresentHold : uint8_t {
        None,
        Shown,     ///< the picture reached the display (VK_KHR_present_wait)
        Released,  ///< the present gave back what it used (VK_KHR / EXT_swapchain_maintenance1)
        Pause,     ///< nothing to ask: a moment in which the GPU has nothing but the present
    };
    struct PresentHolding {
        PresentHold how = PresentHold::None;
        uint32_t parts = 0;       ///< over 1: the frame in about this many submissions, the first of them before the wait
        uint32_t pauseUs = 1000;  ///< how long Pause is, in microseconds
    };
    virtual bool holdPresents(const PresentHolding& /*holding*/) { return false; }
};

using WindowBackendFactory = std::function<std::unique_ptr<WindowBackend>()>;

/// Backends from packages: registered when the package is loaded, removed when it is unloaded.
void registerWindowBackend(rhi::Backend backend, WindowBackendFactory create);
void unregisterWindowBackend(rhi::Backend backend);
/// The factory of a backend (Vulkan always exists); empty when no package provides it.
WindowBackendFactory findWindowBackend(rhi::Backend backend);

/// Reads a graphics command-line flag into settings:
///   --rhi=auto|vulkan|webgpu|webgpu-d3d12|webgpu-d3d11|webgpu-vulkan|webgpu-warp
///   --tier=auto|full|compat
///   --gpu=auto|integrated|discrete
/// An API named here is strict (backendFallback off); --rhi=auto keeps the fallback. True when
/// `arg` was one of them; `error` says what was wrong with its value (settings unchanged then).
bool parseGraphicsFlag(const char* arg, ContextSettings& settings, std::string* error);

}  // namespace me::render
