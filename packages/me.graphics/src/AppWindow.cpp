#include "me/render/AppWindow.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <map>
#include <mutex>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>

#ifndef ME_NO_VULKAN
#include "VulkanWindow.h"
#endif
#include "me/core/Log.h"
#include "me/core/Performance.h"
#include "me/render/Fonts.h"
#include "me/render/FrameGeneration.h"
#ifndef ME_NO_VULKAN
#include "me/render/VulkanAddon.h"
#endif
#include "me/rendering/RenderingSettings.h"

namespace me::render {

// ================================================================================ backends

namespace {

std::mutex g_backendsMutex;
std::map<rhi::Backend, WindowBackendFactory>& backends() {
    static std::map<rhi::Backend, WindowBackendFactory> map;
    return map;
}

}  // namespace

void registerWindowBackend(rhi::Backend backend, WindowBackendFactory create) {
    std::lock_guard lock(g_backendsMutex);
    backends()[backend] = std::move(create);
}

void unregisterWindowBackend(rhi::Backend backend) {
    std::lock_guard lock(g_backendsMutex);
    backends().erase(backend);
}

WindowBackendFactory findWindowBackend(rhi::Backend backend) {
#ifndef ME_NO_VULKAN
    if (backend == rhi::Backend::Vulkan) return [] { return createVulkanWindow(); };
#endif
    std::lock_guard lock(g_backendsMutex);
    auto it = backends().find(backend);
    return it == backends().end() ? WindowBackendFactory{} : it->second;
}

bool parseGraphicsFlag(const char* arg, ContextSettings& settings, std::string* error) {
    const std::string_view a = arg ? arg : "";
    if (a.rfind("--rhi=", 0) == 0) {
        const std::string_view v = a.substr(6);
        if (v == "auto") {
            settings.backend = rhi::BackendChoice::Auto;
            settings.backendFallback = true;
        } else if (v == "vulkan") {
            settings.backend = rhi::BackendChoice::Vulkan;
            settings.backendFallback = false;
        } else if (v == "webgpu") {
            settings.backend = rhi::BackendChoice::WebGPU;
            settings.webgpuAdapter.clear();
            settings.backendFallback = false;
        } else if (v == "webgpu-d3d12" || v == "webgpu-d3d11" || v == "webgpu-vulkan" || v == "webgpu-warp") {
            settings.backend = rhi::BackendChoice::WebGPU;
            settings.webgpuAdapter = std::string(v.substr(7));
            settings.backendFallback = false;
        } else {
            if (error) *error = "--rhi=" + std::string(v) + ": expected auto, vulkan, webgpu, webgpu-d3d12, webgpu-d3d11, webgpu-vulkan or webgpu-warp";
            return true;
        }
        settings.choiceSource = std::string(a);
        return true;
    }
    if (a.rfind("--gpu=", 0) == 0) {
        const std::string_view v = a.substr(6);
        if (v == "auto") settings.gpuPreference = ContextSettings::GpuPreference::Auto;
        else if (v == "integrated") settings.gpuPreference = ContextSettings::GpuPreference::Integrated;
        else if (v == "discrete") settings.gpuPreference = ContextSettings::GpuPreference::Discrete;
        else if (error) *error = "--gpu=" + std::string(v) + ": expected auto, integrated or discrete";
        return true;
    }
    if (a.rfind("--tier=", 0) == 0) {
        const std::string_view v = a.substr(7);
        if (v == "auto") settings.tier = rhi::TierChoice::Auto;
        else if (v == "full") settings.tier = rhi::TierChoice::Full;
        else if (v == "compat") settings.tier = rhi::TierChoice::Compat;
        else {
            if (error) *error = "--tier=" + std::string(v) + ": expected auto, full or compat";
            return true;
        }
        settings.tierSource = std::string(a);
        return true;
    }
    return false;
}

// ================================================================================ the window

namespace {

void applyStyle(float scale) {
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 4.0f;
    style.FrameRounding = 3.0f;
    style.GrabRounding = 3.0f;
    style.TabRounding = 3.0f;
    style.WindowBorderSize = 1.0f;
    style.FramePadding = ImVec2(6, 4);
    style.ItemSpacing = ImVec2(8, 5);
    ImVec4* c = style.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.12f, 0.125f, 0.135f, 1.0f);
    c[ImGuiCol_ChildBg] = ImVec4(0.10f, 0.105f, 0.115f, 1.0f);
    c[ImGuiCol_TitleBg] = ImVec4(0.09f, 0.09f, 0.10f, 1.0f);
    c[ImGuiCol_TitleBgActive] = ImVec4(0.13f, 0.14f, 0.16f, 1.0f);
    c[ImGuiCol_MenuBarBg] = ImVec4(0.09f, 0.09f, 0.10f, 1.0f);
    c[ImGuiCol_Header] = ImVec4(0.22f, 0.32f, 0.45f, 0.75f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.26f, 0.40f, 0.58f, 0.85f);
    c[ImGuiCol_Tab] = ImVec4(0.14f, 0.15f, 0.17f, 1.0f);
    c[ImGuiCol_TabSelected] = ImVec4(0.20f, 0.30f, 0.42f, 1.0f);
    c[ImGuiCol_FrameBg] = ImVec4(0.18f, 0.19f, 0.21f, 1.0f);
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
}

// The window whose UI backend uiAddTexture() / uiRemoveTexture() use.
AppWindow* g_window = nullptr;

const char* apiName(rhi::Backend backend) { return backend == rhi::Backend::WebGPU ? "WebGPU" : "Vulkan"; }

}  // namespace

AppWindow::AppWindow() = default;
AppWindow::~AppWindow() { shutdown(); }

#ifdef ME_NO_VULKAN
VulkanContext* AppWindow::vulkan() { return nullptr; }  // the web build: WebGPU only
#else
VulkanContext* AppWindow::vulkan() { return vulkanContextOf(backend_.get()); }
#endif

bool AppWindow::init(const AppWindowSettings& settings, std::string* error) {
    shaderDirectory_ = settings.shaderDirectory;
    ContextSettings context = settings.context;
    context.shaderDirectory = settings.shaderDirectory;
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        if (error) *error = std::string("SDL_Init: ") + SDL_GetError();
        return false;
    }
    sdl_ = true;
#ifdef __APPLE__
    // Vulkan on macOS is MoltenVK, shipped next to the executable (no Vulkan SDK needed). ME_VULKAN_LIBRARY names
    // another one (e.g. a Vulkan SDK's libvulkan.1.dylib, for the validation layers); SDL loads it for the window and
    // VulkanContext takes its functions from SDL.
    if (!SDL_GetHint(SDL_HINT_VULKAN_LIBRARY)) {
        std::string library;
        if (const char* chosen = SDL_getenv("ME_VULKAN_LIBRARY"); chosen && *chosen) library = chosen;
        else if (const char* base = SDL_GetBasePath()) {
            std::error_code ec;
            if (std::filesystem::exists(std::filesystem::path(base) / "libMoltenVK.dylib", ec)) library = std::string(base) + "libMoltenVK.dylib";
        }
        if (!library.empty()) SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, library.c_str());
    }
#endif

#ifndef ME_NO_VULKAN
    // a graphics card vendor's library that stands between the program and Vulkan (DLSS, docs/design/upscaling.md)
    static std::string addonLibrary;  // set by a window before this one
    const char* named = SDL_GetHint(SDL_HINT_VULKAN_LIBRARY);
    if (context.backend != rhi::BackendChoice::WebGPU && (!named || addonLibrary == named))
        for (VulkanAddon* addon : vulkanAddons())
            if (const std::string library = addon->vulkanLibrary(); !library.empty()) {
                SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, library.c_str());
                addonLibrary = library;
                break;
            }
#endif

    // --- the API (docs/design/rhi.md §7): the one asked for first, then (backendFallback) the other.
    // Each attempt gets a new hidden window: Vulkan needs SDL_WINDOW_VULKAN, which cannot be created
    // without a Vulkan driver at all, and a failed attempt may leave its surface on the window.
#ifdef ME_NO_VULKAN
    const rhi::Backend first = rhi::Backend::WebGPU;  // the web build: the browser's WebGPU is the only API
    std::vector<rhi::Backend> order{first};
#else
    const rhi::Backend first = context.backend == rhi::BackendChoice::WebGPU ? rhi::Backend::WebGPU : rhi::Backend::Vulkan;
    std::vector<rhi::Backend> order{first};
    if (context.backendFallback) order.push_back(first == rhi::Backend::Vulkan ? rhi::Backend::WebGPU : rhi::Backend::Vulkan);
#endif
    const bool webgpuAvailable = static_cast<bool>(findWindowBackend(rhi::Backend::WebGPU));
    std::string tried;  // one line "<API>: <why>" for every API that did not run
    auto failed = [&](rhi::Backend api, const std::string& why) {
        tried += std::string(apiName(api)) + ": " + why + "\n";
        logWarn("graphics: {} cannot run here: {}", apiName(api), why);
    };
    rhi::Backend api = first;
    for (const rhi::Backend candidate : order) {
        const WindowBackendFactory factory = findWindowBackend(candidate);
        if (!factory) {
            // the fallback skips a missing package quietly; an API asked for by name says why it is not there
            if (candidate == first) failed(candidate, "its package (me.graphics.webgpu) is not part of this build");
            continue;
        }
        if (candidate == rhi::Backend::WebGPU && context.tier == rhi::TierChoice::Full) {
            failed(candidate, "the Full tier was asked for (--tier=full) and WebGPU has only the Compat tier");
            continue;
        }
        std::unique_ptr<WindowBackend> backend = factory();
        SDL_WindowFlags flags = static_cast<SDL_WindowFlags>(backend->windowFlags()) | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY |
                                SDL_WINDOW_HIDDEN;
        if (settings.windowMode == WindowMode::Borderless) flags |= SDL_WINDOW_FULLSCREEN;  // at the desktop's resolution
        window_ = SDL_CreateWindow(settings.title.c_str(), settings.width, settings.height, flags);
        if (!window_) {
            // without a Vulkan driver (vulkan-1.dll) SDL cannot make a Vulkan window
            failed(candidate, std::string("cannot open a window for it (") + SDL_GetError() + ")" +
                                  (candidate == rhi::Backend::Vulkan ? ": no Vulkan driver on this computer" : ""));
            continue;
        }
        std::string why;
        if (backend->init(window_, context, &why)) {
            backend_ = std::move(backend);
            api = candidate;
            break;
        }
        backend->shutdown();
        backend.reset();
        SDL_DestroyWindow(window_);
        window_ = nullptr;
        failed(candidate, why);
    }
    if (!backend_) {
        std::string text = settings.title + " cannot start its graphics.\n\n" + tried + "\nIt needs a graphics card with Vulkan 1.1 or newer";
        text += webgpuAvailable ? ", or one with Direct3D 12 or Direct3D 11 (feature level 11) for WebGPU." : ".";
        text += " Updating the graphics driver may help.";
        if (error) *error = text;
        logError("{}", text);  // in the log before the box waits for the player
        if (settings.errorDialogs) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, settings.title.c_str(), text.c_str(), nullptr);
        return false;
    }
    if (!settings.icon.empty()) {
        SDL_Surface* icon = SDL_LoadPNG_IO(SDL_IOFromConstMem(settings.icon.data(), settings.icon.size()), true);
        // not every system has window icons (Wayland without xdg-toplevel-icon): the window works without one
        if (!icon || !SDL_SetWindowIcon(window_, icon)) logDebug("window: no icon ({})", SDL_GetError());
        SDL_DestroySurface(icon);
    }
    if (settings.fitDisplay && settings.windowMode == WindowMode::Windowed && !settings.maximized) placeWindowed(settings.width, settings.height);
    if (settings.maximized) SDL_MaximizeWindow(window_);
    vsync_ = context.vsync;
    if (settings.windowMode == WindowMode::Fullscreen) {
        std::string why;
        if (!setWindowMode(WindowMode::Fullscreen, settings.width, settings.height, &why)) {
            logWarn("window: full screen at {}x{} is not possible ({}): borderless instead", settings.width, settings.height, why);
            setWindowMode(WindowMode::Borderless, 0, 0);
        }
    }

    // why this API: what asked for it, what failed before it, which native API WebGPU took
    std::string reason;
    if (!tried.empty()) {
        reason = tried;
        while (!reason.empty() && reason.back() == '\n') reason.pop_back();
        for (char& c : reason)
            if (c == '\n') c = ';';
        reason = "fallback: " + reason;
    } else if (!context.choiceSource.empty()) {
        reason = context.choiceSource;
    } else {
        reason = api == rhi::Backend::Vulkan ? "the first choice (Vulkan)" : "WebGPU asked for";
    }
    const rhi::Caps& caps = backend_->device().caps();
    if (!caps.adapterReason.empty()) reason += "; " + caps.adapterReason;
    logInfo("graphics: {} on {}, tier {} ({}); chosen by: {}", caps.apiVersion, caps.adapterName, rhi::tierName(caps.tier), caps.tierReason, reason);
    {  // for C# (Graphics.Backend, Graphics.Tier) and whoever else asks
        GraphicsInfo info;
        info.backend = caps.backend == rhi::Backend::WebGPU ? GraphicsInfo::Backend::WebGPU : GraphicsInfo::Backend::Vulkan;
        info.tier = caps.tier == rhi::Tier::Compat ? GraphicsInfo::Tier::Compat : GraphicsInfo::Tier::Full;
        info.tierReason = caps.tierReason;
        info.backendReason = reason;
        info.adapter = caps.adapterName;
        info.api = caps.apiVersion;
        info.surfaceCache = caps.shaderInt64 && caps.bufferDeviceAddress && caps.resourceTables > 0;
        info.rayTracing = info.surfaceCache && caps.rayQuery;
        info.webgpuAvailable = webgpuAvailable;
        setGraphicsInfo(info);
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    imgui_ = true;
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    if (settings.docking) io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    iniFile_ = settings.imguiIniFile;
    io.IniFilename = iniFile_.empty() ? nullptr : iniFile_.c_str();
    // ImGui works in window coordinates: on a Retina Mac (and Wayland with scaling) those are points, and the pixel
    // density (2) is already in io.DisplayFramebufferScale; only the user's content scale remains (1 on a Mac, 1.5 on
    // Windows at 150 %, where the density is 1).
    const float density = SDL_GetWindowPixelDensity(window_);
    applyStyle(SDL_GetWindowDisplayScale(window_) / (density > 0.0f ? density : 1.0f));
    loadUiFonts(*io.Fonts);

#ifndef ME_NO_VULKAN
    if (api == rhi::Backend::Vulkan) ImGui_ImplSDL3_InitForVulkan(window_);
    else
#endif
        ImGui_ImplSDL3_InitForOther(window_);
    g_window = this;
    if (!backend_->initUi(error)) return false;
    uiBackend_ = true;
    return true;
}

void AppWindow::show(bool activate) {
    if (!window_) return;
    // SDL3: a window shown without activation does not take the focus (Windows: SW_SHOWNA)
    SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, activate ? "1" : "0");
    SDL_ShowWindow(window_);
    SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "1");
}

void AppWindow::hide() {
    if (window_) SDL_HideWindow(window_);
}

bool AppWindow::hidden() const { return !window_ || (SDL_GetWindowFlags(window_) & SDL_WINDOW_HIDDEN) != 0; }

// ---------------------------------------------------------------------------- window mode, resolution, vsync

const char* windowModeName(WindowMode mode) {
    switch (mode) {
        case WindowMode::Borderless: return "borderless";
        case WindowMode::Fullscreen: return "fullscreen";
        default: return "windowed";
    }
}

WindowSize fitWindow(int width, int height, int freeWidth, int freeHeight) {
    if (width <= 0 || height <= 0 || freeWidth <= 0 || freeHeight <= 0) return {width, height};
    if (width <= freeWidth && height <= freeHeight) return {width, height};
    // the side that is more too large gives the scale (whole numbers: no side ends up a pixel too long)
    const int64_t w = width, h = height;
    if (w * freeHeight >= h * freeWidth) return {freeWidth, std::max(static_cast<int>(h * freeWidth / w), 1)};
    return {std::max(static_cast<int>(w * freeHeight / h), 1), freeHeight};
}

// A window with a frame: w x h inside (window coordinates), smaller when the display has no room for that, in the middle of
// its free part (without the task bar).
bool AppWindow::placeWindowed(int w, int h) {
    const SDL_DisplayID display = SDL_GetDisplayForWindow(window_);
    SDL_Rect area{};
    int top = 0, left = 0, bottom = 0, right = 0;
    const bool known = SDL_GetDisplayUsableBounds(display, &area) && area.w > 0 && area.h > 0;
    // (no answer everywhere: on Wayland, or before the window was shown on X11)
    if (!SDL_GetWindowBordersSize(window_, &top, &left, &bottom, &right)) top = left = bottom = right = 0;
    if (known) {
        const WindowSize fits = fitWindow(w, h, area.w - left - right, area.h - top - bottom);
        if (fits.width != w || fits.height != h) logInfo("window: {}x{} with a frame does not fit on the display: {}x{}", w, h, fits.width, fits.height);
        w = fits.width;
        h = fits.height;
    }
    if (!SDL_SetWindowSize(window_, w, h)) return false;
    if (known) SDL_SetWindowPosition(window_, area.x + left + (area.w - left - right - w) / 2, area.y + top + (area.h - top - bottom - h) / 2);
    else SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED_DISPLAY(display), SDL_WINDOWPOS_CENTERED_DISPLAY(display));
    return true;
}

WindowMode AppWindow::windowMode() const {
    if (!window_ || !(SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN)) return WindowMode::Windowed;
    return SDL_GetWindowFullscreenMode(window_) ? WindowMode::Fullscreen : WindowMode::Borderless;
}

void AppWindow::sizeInPixels(int& width, int& height) const {
    width = height = 0;
    if (offscreen_) {
        width = static_cast<int>(std::lround(offscreenW_ * offscreenScale_));
        height = static_cast<int>(std::lround(offscreenH_ * offscreenScale_));
    } else if (window_) {
        SDL_GetWindowSizeInPixels(window_, &width, &height);
    }
}

std::vector<DisplayResolution> AppWindow::displayResolutions() const {
    std::vector<DisplayResolution> out;
    if (!window_) return out;
    int count = 0;
    SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(SDL_GetDisplayForWindow(window_), &count);
    if (!modes) return out;
    for (int i = 0; i < count; ++i) {  // SDL sorts them largest first, the highest refresh rate first
        const SDL_DisplayMode& m = *modes[i];
        const int w = static_cast<int>(std::lround(m.w * m.pixel_density));
        const int h = static_cast<int>(std::lround(m.h * m.pixel_density));
        const bool seen = std::any_of(out.begin(), out.end(), [&](const DisplayResolution& r) { return r.width == w && r.height == h; });
        if (!seen) out.push_back({w, h, m.refresh_rate});
    }
    SDL_free(modes);
    std::stable_sort(out.begin(), out.end(), [](const DisplayResolution& a, const DisplayResolution& b) {
        return a.width != b.width ? a.width > b.width : a.height > b.height;
    });
    return out;
}

bool AppWindow::setWindowMode(WindowMode mode, int width, int height, std::string* error) {
    if (!window_) {
        if (error) *error = "no window";
        return false;
    }
    if (offscreen_) {  // nothing on the screen (an agent's background client): only the frame's size follows
        if (mode == WindowMode::Windowed && width > 0 && height > 0)
            return setOffscreen(true, static_cast<int>(width / offscreenScale_), static_cast<int>(height / offscreenScale_), offscreenScale_);
        return true;
    }
    const SDL_DisplayID display = SDL_GetDisplayForWindow(window_);
    bool ok = true;
    switch (mode) {
        case WindowMode::Windowed: {
            ok = SDL_SetWindowFullscreen(window_, false);
            SDL_SyncWindow(window_);  // (its frame is back: it takes room)
            if (ok && width > 0 && height > 0) {
                const float density = std::max(SDL_GetWindowPixelDensity(window_), 0.01f);
                ok = placeWindowed(static_cast<int>(std::lround(width / density)), static_cast<int>(std::lround(height / density)));
            }
            break;
        }
        case WindowMode::Borderless: ok = SDL_SetWindowFullscreenMode(window_, nullptr) && SDL_SetWindowFullscreen(window_, true); break;
        case WindowMode::Fullscreen: {
            // the mode of exactly that size in pixels (the highest refresh rate), else the closest larger one
            SDL_DisplayMode chosen{};
            bool found = false;
            int count = 0;
            if (SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(display, &count)) {
                for (int i = 0; i < count && !found; ++i) {
                    const SDL_DisplayMode& m = *modes[i];
                    if (std::lround(m.w * m.pixel_density) == width && std::lround(m.h * m.pixel_density) == height) {
                        chosen = m;
                        found = true;
                    }
                }
                SDL_free(modes);
            }
            if (!found && width > 0 && height > 0) found = SDL_GetClosestFullscreenDisplayMode(display, width, height, 0.0f, false, &chosen);
            if (!found) {
                const SDL_DisplayMode* desktop = SDL_GetDesktopDisplayMode(display);
                if (!desktop) {
                    if (error) *error = std::string("no display mode: ") + SDL_GetError();
                    return false;
                }
                chosen = *desktop;
            }
            ok = SDL_SetWindowFullscreenMode(window_, &chosen) && SDL_SetWindowFullscreen(window_, true);
            break;
        }
    }
    if (!ok) {
        if (error) *error = SDL_GetError();
        return false;
    }
    SDL_SyncWindow(window_);  // the new size before the next frame (the swapchain follows its resize event)
    if (backend_) backend_->resized();  // also at the same size: borderless and exclusive full screen present differently
    return true;
}

bool AppWindow::setVsync(bool on) {
    if (!backend_ || !backend_->setVsync(on)) return false;
    vsync_ = on;
    return true;
}

void AppWindow::waitEvents(int milliseconds) {
    if (milliseconds > 0) SDL_WaitEventTimeout(nullptr, milliseconds);
}

bool AppWindow::setOffscreen(bool on, int width, int height, float scale) {
    if (!backend_) return false;
    if (on) {
        width = std::max(width, 64);
        height = std::max(height, 64);
        scale = std::clamp(scale, 0.5f, 4.0f);
    }
    const auto pw = static_cast<uint32_t>(std::max(1.0f, std::round(static_cast<float>(width) * scale)));
    const auto ph = static_cast<uint32_t>(std::max(1.0f, std::round(static_cast<float>(height) * scale)));
    if (!backend_->setOffscreen(on, pw, ph)) return false;
    offscreen_ = on;
    if (on) {
        offscreenW_ = width;
        offscreenH_ = height;
        offscreenScale_ = scale;
    }
    return true;
}

void AppWindow::windowSize(int& width, int& height, float& scale) const {
    width = height = 0;
    scale = 1.0f;
    if (!window_) return;
    int pw = 0, ph = 0;
    SDL_GetWindowSize(window_, &width, &height);  // minimized: still the size it is restored to
    SDL_GetWindowSizeInPixels(window_, &pw, &ph);
    if (width > 0 && pw > 0) scale = static_cast<float>(pw) / static_cast<float>(width);
}

bool AppWindow::readFrame(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height) {
    return backend_ && backend_->readOffscreen(rgba, width, height);
}

namespace {
AppWindow* g_clipboardOwner = nullptr;  // the window whose private clipboard ImGui uses
}

void AppWindow::setPrivateClipboard(bool on) {
    if (!imgui_ || on == privateClipboard_) return;
    ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
    if (on) {
        systemGetClipboard_ = pio.Platform_GetClipboardTextFn;
        systemSetClipboard_ = pio.Platform_SetClipboardTextFn;
        g_clipboardOwner = this;
        pio.Platform_GetClipboardTextFn = [](ImGuiContext*) -> const char* { return g_clipboardOwner ? g_clipboardOwner->clipboard_.c_str() : ""; };
        pio.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* text) {
            if (g_clipboardOwner) g_clipboardOwner->clipboard_ = text ? text : "";
        };
    } else {
        pio.Platform_GetClipboardTextFn = systemGetClipboard_;
        pio.Platform_SetClipboardTextFn = systemSetClipboard_;
        if (g_clipboardOwner == this) g_clipboardOwner = nullptr;
    }
    privateClipboard_ = on;
}

void AppWindow::shutdown() {
    if (backend_) backend_->device().flushDeferred();  // e.g. ImGui textures released by previews: while ImGui still exists
    if (imgui_) {
        if (sceneTexture_ && backend_) backend_->removeUiTexture(sceneTexture_);
        sceneTexture_ = 0;
        sceneView_ = {};
        if (uiBackend_) backend_->shutdownUi();
        uiBackend_ = false;
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        imgui_ = false;
    }
    if (backend_) backend_->shutdown();
    backend_.reset();
    if (g_window == this) g_window = nullptr;
    if (window_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
    }
    if (sdl_) {
        SDL_Quit();
        sdl_ = false;
    }
}

bool AppWindow::pollEvents(const std::function<void(const SDL_Event&)>& handler) {
    if (FrameGeneration& generation = FrameGeneration::instance(); generation.active() && backend_) {
        const uint64_t frame = device().frameNumber();
        const auto waited = std::chrono::steady_clock::now();
        generation.marker(FrameMarker::FrameStart, frame);  // (waits here rather than after the input was read)
        // (it waits until the card has caught up: not the game's work)
        perf::add(perf::Stat::WaitGpu, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - waited).count());
        generation.marker(FrameMarker::SimulationStart, frame);
    }
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (!uiFilter_ || uiFilter_(event)) ImGui_ImplSDL3_ProcessEvent(&event);
        if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED && backend_) backend_->resized();
#ifdef _WIN32
        // Back in a window over the whole display: drivers may have stopped showing what the old swapchain presents, without
        // an error. A new one costs a few milliseconds, when nobody plays yet.
        if ((event.type == SDL_EVENT_WINDOW_FOCUS_GAINED || event.type == SDL_EVENT_WINDOW_RESTORED) && backend_ &&
            event.window.windowID == SDL_GetWindowID(window_) && (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN))
            backend_->resized();
#endif
        if (event.type == SDL_EVENT_WINDOW_HDR_STATE_CHANGED || event.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED) hdrDisplayChanged_ = true;
        if (handler) handler(event);
    }
    return !quit_;
}

uint64_t AppWindow::sceneTexture(rhi::TextureView view) {
    // The old texture is released only after the GPU is done with it.
    if (view != sceneView_ || !sceneTexture_) {
        if (sceneTexture_) uiRemoveTexture(sceneTexture_);
        sceneTexture_ = view ? uiAddTexture(view) : 0;
        sceneView_ = view;
    }
    return sceneTexture_;
}

uint64_t uiAddTexture(rhi::TextureView view) {
    if (!view || !g_window || !g_window->backend()) return 0;
    return g_window->backend()->addUiTexture(view);
}

void uiRemoveTexture(uint64_t texture) {
    if (!texture || !g_window || !g_window->backend()) return;
    WindowBackend* backend = g_window->backend();
    backend->device().defer([backend, texture] { backend->removeUiTexture(texture); });
}

bool AppWindow::minimized() const { return (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) != 0; }

// What the next frame is drawn for: the request, the display the window is on now, what the graphics API can.
void AppWindow::updateHdr() {
    const HdrOutput asked = hdrRequest_.output;
    HdrState state;
    const char* named = SDL_GetCurrentVideoDriver();
    const std::string_view driver = named ? named : "";
    const SDL_PropertiesID properties = SDL_GetWindowProperties(window_);
    const auto display = [&](HdrOutput encoding) {
        return hdrDisplay(driver, encoding, SDL_GetBooleanProperty(properties, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false),
                          SDL_GetFloatProperty(properties, SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT, 1.0f),
                          SDL_GetFloatProperty(properties, SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT, 1.0f));
    };
    HdrDisplay own;
    const bool direct = backend_->hdrDisplay(own);
    const HdrDisplay now = direct ? own : display(HdrOutput::Hdr10);
    const bool changed = hdrDisplayChanged_ || now != hdrDisplay_ || asked != hdrAsked_;
    hdrDisplayChanged_ = false;
    hdrDisplay_ = now;
    hdrAsked_ = asked;

    // (asked for in a game that has HDR off too: its settings menu shows whether there is a choice)
    const uint32_t outputs = backend_->hdrOutputs(changed, &state.reason);
    const auto offered = [&](HdrOutput o) { return (outputs & (1u << static_cast<uint32_t>(o))) != 0; };
    state.available = now.enabled && outputs != 0;
    if (outputs != 0 && !now.enabled) state.reason = "HDR is off for this display in the system's settings, or the display has none";
    if (state.available) state.reason.clear();

    if (asked == HdrOutput::Simulate) {
        state.output = asked;
        state.active = true;
    } else if (offscreen_) {
        if (asked != HdrOutput::Off) state.reason = "frames drawn in the background are without HDR";
    } else if (asked == HdrOutput::Auto && state.available) {
        // half floats are macOS's own way; elsewhere HDR10 is the lighter one, and what frame generation takes
        const bool mac = driver == "cocoa";
        state.output = offered(mac ? HdrOutput::ScRgb : HdrOutput::Hdr10) ? (mac ? HdrOutput::ScRgb : HdrOutput::Hdr10)
                       : offered(HdrOutput::Hdr10)                         ? HdrOutput::Hdr10
                                                                           : HdrOutput::ScRgb;
        state.active = true;
    } else if (asked == HdrOutput::Hdr10 || asked == HdrOutput::ScRgb) {  // by name: also where the system says there is none
        state.output = asked;
        state.active = offered(asked);
        if (!state.active)
            state.reason = std::string("the graphics driver does not offer ") + (asked == HdrOutput::Hdr10 ? "HDR10" : "scRGB") + " for this window";
    }
    resolveHdr(hdrRequest_, direct ? own : display(state.output), state);
    if (direct) state.uiWhite = own.white;
    std::string why;
    if (!backend_->setHdr(state, changed, &why)) {
        state.active = false;
        state.available = false;
        state.reason = why;
    }
    if (!state.active) state.output = HdrOutput::Off;
    state.format = !state.active                        ? rhi::Format::Undefined
                   : state.output == HdrOutput::Hdr10 ? rhi::Format::RGB10A2Unorm
                   : state.output == HdrOutput::ScRgb ? rhi::Format::RGBA16Float
                                                      : rhi::Format::RGBA8Unorm;
    if (state.active != hdr_.active || (asked != HdrOutput::Off && state.reason != hdr_.reason)) {
        if (state.active)
            logInfo("HDR: {}: paper white {:.0f}, UI {:.0f}, peak {:.0f} nits (display: white {:.0f}, peak {:.0f})", hdrOutputName(state.output),
                    state.paperWhite, state.uiWhite, state.peak, state.display.white, state.display.peak);
        else logInfo("HDR: off{}{}", state.reason.empty() ? "" : ": ", state.reason);
    }
    hdr_ = std::move(state);
}

void AppWindow::beginUi() {
    updateHdr();
    backend_->newUiFrame();
    ImGui_ImplSDL3_NewFrame();
    if (offscreen_) {  // the offscreen image's size, whatever the (hidden / minimized) window is
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(static_cast<float>(offscreenW_), static_cast<float>(offscreenH_));
        io.DisplayFramebufferScale = ImVec2(offscreenScale_, offscreenScale_);
    }
    if (beforeNewFrame_) beforeNewFrame_();
    ImGui::NewFrame();
}

double AppWindow::waitForFrame() {
    const double ms = backend_ ? backend_->waitForFrame() : 0;
    perf::add(perf::Stat::WaitGpu, ms);
    return ms;
}

bool AppWindow::holdPresents(const WindowBackend::PresentHolding& holding) { return backend_ && backend_->holdPresents(holding); }
bool AppWindow::holdSubmits(bool on) { return backend_ && backend_->holdSubmits(on); }

WindowBackend::Held AppWindow::held() const { return backend_ ? backend_->held() : WindowBackend::Held{}; }

// The GPU's times of an earlier frame, written to that frame of the statistics.
void AppWindow::takeGpuTimes() {
    static const perf::MetricId queue = perf::metric("GPU queue", perf::Unit::Milliseconds, perf::Kind::Value, "Frame");
    const uint64_t number = device().frameNumber();
    sent_[number % std::size(sent_)] = {number, perf::frames()};
    const rhi::Device::FrameTimes& ft = device().frameTimes();
    if (ft.gpuFrame == UINT64_MAX) return;
    const SentFrame& of = sent_[ft.gpuFrame % std::size(sent_)];
    if (of.number != ft.gpuFrame) return;
    const double interval = ft.gpuIntervalMs, step = perf::valueAt(perf::Stat::TimeStep, of.frame);
    perf::setPast(perf::Stat::GpuTotal, of.frame, ft.gpuMs);
    perf::setPast(perf::Stat::GpuUi, of.frame, ft.gpuTargetMs);
    perf::setPast(perf::Stat::GpuInterval, of.frame, interval);
    perf::setPast(perf::Stat::GpuIdle, of.frame, std::max(interval - ft.gpuMs, 0.0));
    perf::setPast(perf::Stat::MotionError, of.frame, interval > 0 && step > 0 ? interval - step : 0.0);
    if (ft.gpuQueueMs >= 0) perf::setPast(queue, of.frame, ft.gpuQueueMs);
}

void AppWindow::endFrame(const std::function<void(rhi::CommandList&, uint32_t)>& renderScene) {
    ImGui::Render();
    FrameGeneration::instance().marker(FrameMarker::SimulationEnd, device().frameNumber());
    rhi::CommandList* commands = nullptr;
    uint32_t frameIndex = 0;
    if (!backend_->beginFrame(commands, frameIndex)) return;
    takeGpuTimes();
    const auto recordStart = std::chrono::steady_clock::now();
    if (renderScene) renderScene(*commands, frameIndex);
    const double recordMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - recordStart).count();
    backend_->endFrame(ImGui::GetDrawData());
    // performance statistics (me/core/Performance.h): where the frame's CPU time went in the backend
    const rhi::Device::FrameTimes& ft = device().frameTimes();
    perf::add(perf::Stat::WaitGpu, ft.waitGpuMs);
    perf::add(perf::Stat::WaitSwapchain, ft.acquireMs);
    perf::add(perf::Stat::WaitPresent, ft.presentMs);
    perf::add(perf::Stat::CpuRender, recordMs + ft.translateMs + ft.submitMs);
    // when the picture was handed to the display: the frames can be even and the pictures still come in pairs
    const auto presented = std::chrono::steady_clock::now() - std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                                                  std::chrono::duration<double, std::milli>(ft.presentMs));
    if (presented_ != std::chrono::steady_clock::time_point{})
        perf::set(perf::Stat::PresentInterval, std::chrono::duration<double, std::milli>(presented - presented_).count());
    presented_ = presented;
    // what the display got: the generated frames too. A frame's pictures belong to the time since the one before.
    const auto now = std::chrono::steady_clock::now();
    shown_.emplace_back(now, FrameGeneration::instance().takeShown());
    while (shown_.size() > 2 && now - shown_[1].first > std::chrono::milliseconds(500)) shown_.erase(shown_.begin());
    if (const double seconds = std::chrono::duration<double>(now - shown_.front().first).count(); seconds > 0) {
        uint32_t pictures = 0;
        for (size_t i = 1; i < shown_.size(); ++i) pictures += shown_[i].second;
        perf::set(perf::Stat::ShownFps, pictures / seconds);
    }
    if (memorySampleIn_-- <= 0) {  // twice a second at 60 FPS: the allocator's budgets are not free to read
        memorySampleIn_ = 30;
        const rhi::Device::MemoryInfo memory = device().memoryInfo();
        perf::set(perf::Stat::GpuMemory, static_cast<double>(memory.used));
        perf::set(perf::Stat::GpuBudget, static_cast<double>(memory.budget));
    }
}

}  // namespace me::render
