#include "me/render/AppWindow.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <mutex>
#include <string_view>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>

#include "VulkanWindow.h"
#include "me/core/Log.h"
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
    if (backend == rhi::Backend::Vulkan) return [] { return createVulkanWindow(); };
    std::lock_guard lock(g_backendsMutex);
    auto it = backends().find(backend);
    return it == backends().end() ? WindowBackendFactory{} : it->second;
}

bool parseGraphicsFlag(const char* arg, ContextSettings& settings, std::string* error) {
    const std::string_view a = arg ? arg : "";
    if (a.rfind("--rhi=", 0) == 0) {
        const std::string_view v = a.substr(6);
        if (v == "auto") settings.backend = rhi::BackendChoice::Auto;
        else if (v == "vulkan") settings.backend = rhi::BackendChoice::Vulkan;
        else if (v == "webgpu") {
            settings.backend = rhi::BackendChoice::WebGPU;
            settings.webgpuAdapter.clear();
        } else if (v == "webgpu-d3d12" || v == "webgpu-d3d11" || v == "webgpu-vulkan" || v == "webgpu-warp") {
            settings.backend = rhi::BackendChoice::WebGPU;
            settings.webgpuAdapter = std::string(v.substr(7));
        } else if (error) {
            *error = "--rhi=" + std::string(v) + ": expected auto, vulkan, webgpu, webgpu-d3d12, webgpu-d3d11, webgpu-vulkan or webgpu-warp";
        }
        return true;
    }
    if (a.rfind("--tier=", 0) == 0) {
        const std::string_view v = a.substr(7);
        if (v == "auto") settings.tier = rhi::TierChoice::Auto;
        else if (v == "full") settings.tier = rhi::TierChoice::Full;
        else if (v == "compat") settings.tier = rhi::TierChoice::Compat;
        else if (error) *error = "--tier=" + std::string(v) + ": expected auto, full or compat";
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

void loadFont() {
    ImGuiIO& io = ImGui::GetIO();
    // Dear ImGui >= 1.92 rasterizes glyphs on demand, so Polish characters work out of the box.
    auto load = [&](std::initializer_list<const char*> candidates) {
        for (const char* path : candidates) {
            std::error_code ec;
            if (std::filesystem::exists(path, ec) && io.Fonts->AddFontFromFileTTF(path, 17.0f)) return true;
        }
        return false;
    };
    if (!load({"C:/Windows/Fonts/segoeui.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/System/Library/Fonts/SFNS.ttf"}))
        io.Fonts->AddFontDefault();
    // Fonts[1]: monospace (code, git history graph)
    if (!load({"C:/Windows/Fonts/consola.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf", "/System/Library/Fonts/Menlo.ttc"}))
        io.Fonts->AddFontDefault();
}

// The window whose UI backend uiAddTexture() / uiRemoveTexture() use.
AppWindow* g_window = nullptr;

const char* apiName(rhi::Backend backend) { return backend == rhi::Backend::WebGPU ? "WebGPU" : "Vulkan"; }

}  // namespace

AppWindow::AppWindow() = default;
AppWindow::~AppWindow() { shutdown(); }

VulkanContext* AppWindow::vulkan() { return vulkanContextOf(backend_.get()); }

bool AppWindow::init(const AppWindowSettings& settings, std::string* error) {
    shaderDirectory_ = settings.shaderDirectory;
    // --- the API: Vulkan, or one a package provides (Auto: Vulkan; the fallback chain is docs/design/rhi.md §7)
    const rhi::Backend api = settings.context.backend == rhi::BackendChoice::WebGPU ? rhi::Backend::WebGPU : rhi::Backend::Vulkan;
    const WindowBackendFactory factory = findWindowBackend(api);
    if (!factory) {
        const std::string why = std::string(apiName(api)) + " is not available: its package (me.graphics.webgpu) is not part of this build";
        if (error) *error = why;
        logError("{}", why);
        return false;
    }
    backend_ = factory();

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        if (error) *error = std::string("SDL_Init: ") + SDL_GetError();
        return false;
    }
    sdl_ = true;
    SDL_WindowFlags flags = static_cast<SDL_WindowFlags>(backend_->windowFlags()) | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN;
    if (settings.fullscreen) flags |= SDL_WINDOW_FULLSCREEN;  // borderless at desktop resolution
    window_ = SDL_CreateWindow(settings.title.c_str(), settings.width, settings.height, flags);
    if (!window_) {
        // without a Vulkan driver (vulkan-1.dll) SDL cannot make a Vulkan window: say so instead of quitting silently
        const std::string sdl = SDL_GetError();
        if (error) *error = "SDL_CreateWindow: " + sdl;
        const std::string text = "The game cannot open its window: " + sdl +
                                 "\n\nIt needs a graphics card and driver with Vulkan 1.1 or newer. Updating the graphics driver may help.";
        logError("{}", text);  // in the log before the box waits for the player
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, settings.title.c_str(), text.c_str(), nullptr);
        return false;
    }
    if (settings.maximized) SDL_MaximizeWindow(window_);

    std::string apiError;
    if (!backend_->init(window_, settings.context, &apiError)) {
        const std::string why = std::string(apiName(api)) + ": " + apiError;
        if (error) *error = why;
        logError("{}", why);  // in the log before the box waits for the player
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, settings.title.c_str(), apiError.c_str(), nullptr);  // the window is still hidden
        return false;
    }
    {  // for C# (Graphics.Backend, Graphics.Tier) and whoever else asks
        const rhi::Caps& caps = backend_->device().caps();
        GraphicsInfo info;
        info.backend = caps.backend == rhi::Backend::WebGPU ? GraphicsInfo::Backend::WebGPU : GraphicsInfo::Backend::Vulkan;
        info.tier = caps.tier == rhi::Tier::Compat ? GraphicsInfo::Tier::Compat : GraphicsInfo::Tier::Full;
        info.tierReason = caps.tierReason;
        info.adapter = caps.adapterName;
        info.api = caps.apiVersion;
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
    applyStyle(SDL_GetWindowDisplayScale(window_));
    loadFont();

    if (api == rhi::Backend::Vulkan) ImGui_ImplSDL3_InitForVulkan(window_);
    else ImGui_ImplSDL3_InitForOther(window_);
    g_window = this;
    if (!backend_->initUi(error)) return false;
    uiBackend_ = true;
    return true;
}

void AppWindow::show() {
    if (window_) SDL_ShowWindow(window_);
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
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        ImGui_ImplSDL3_ProcessEvent(&event);
        if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED && backend_) backend_->resized();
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

void AppWindow::beginUi() {
    backend_->newUiFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
}

void AppWindow::endFrame(const std::function<void(rhi::CommandList&, uint32_t)>& renderScene) {
    ImGui::Render();
    rhi::CommandList* commands = nullptr;
    uint32_t frameIndex = 0;
    if (!backend_->beginFrame(commands, frameIndex)) return;
    if (renderScene) renderScene(*commands, frameIndex);
    backend_->endFrame(ImGui::GetDrawData());
}

}  // namespace me::render
