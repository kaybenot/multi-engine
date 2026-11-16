#include "me/render/AppWindow.h"

#include <algorithm>
#include <filesystem>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>

#include "me/core/Log.h"

namespace me::render {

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

}  // namespace

AppWindow::~AppWindow() { shutdown(); }

bool AppWindow::init(const AppWindowSettings& settings, std::string* error) {
    shaderDirectory_ = settings.shaderDirectory;
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        if (error) *error = std::string("SDL_Init: ") + SDL_GetError();
        return false;
    }
    sdl_ = true;
    SDL_WindowFlags flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN;
    if (settings.fullscreen) flags |= SDL_WINDOW_FULLSCREEN;  // borderless at desktop resolution
    window_ = SDL_CreateWindow(settings.title.c_str(), settings.width, settings.height, flags);
    if (!window_) {
        // without a Vulkan driver (vulkan-1.dll) SDL cannot make a Vulkan window: say so instead of quitting silently
        const std::string sdl = SDL_GetError();
        if (error) *error = "SDL_CreateWindow: " + sdl;
        const std::string text = "The game cannot open its window: " + sdl +
                                 "\n\nIt needs a graphics card and driver with Vulkan 1.3 (or Vulkan 1.2 with the extensions "
                                 "VK_KHR_dynamic_rendering and VK_KHR_synchronization2). Updating the graphics driver may help.";
        logError("{}", text);  // in the log before the box waits for the player
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, settings.title.c_str(), text.c_str(), nullptr);
        return false;
    }
    if (settings.maximized) SDL_MaximizeWindow(window_);

    std::string vkError;
    if (!context_.init(window_, settings.context, &vkError)) {
        if (error) *error = "Vulkan: " + vkError;
        logError("Vulkan: {}", vkError);  // in the log before the box waits for the player
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, settings.title.c_str(), vkError.c_str(), nullptr);  // the window is still hidden
        return false;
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

    ImGui_ImplSDL3_InitForVulkan(window_);
    swapchainFormat_ = context_.swapchainFormat();
    ImGui_ImplVulkan_InitInfo init{};
    init.ApiVersion = context_.apiVersion();  // 1.2: ImGui takes the KHR names of dynamic rendering
    init.Instance = context_.instance();
    init.PhysicalDevice = context_.physicalDevice();
    init.Device = context_.device();
    init.QueueFamily = context_.queueFamily();
    init.Queue = context_.queue();
    init.DescriptorPoolSize = 256;
    init.MinImageCount = 2;
    init.ImageCount = context_.swapchainImageCount();
    init.UseDynamicRendering = true;
    init.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    init.PipelineInfoMain.PipelineRenderingCreateInfo = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    init.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    init.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &swapchainFormat_;
    if (!ImGui_ImplVulkan_Init(&init)) {
        if (error) *error = "ImGui_ImplVulkan_Init failed";
        return false;
    }
    return true;
}

void AppWindow::show() {
    if (window_) SDL_ShowWindow(window_);
}

void AppWindow::shutdown() {
    if (context_.device()) context_.flushDeferred();  // e.g. ImGui textures released by previews: while ImGui still exists
    if (imgui_) {
        if (sceneTexture_) ImGui_ImplVulkan_RemoveTexture(sceneTexture_);
        sceneTexture_ = VK_NULL_HANDLE;
        sceneView_ = VK_NULL_HANDLE;
        ImGui_ImplVulkan_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        imgui_ = false;
    }
    context_.shutdown();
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
        if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) context_.requestSwapchainRebuild();
        if (handler) handler(event);
    }
    return !quit_;
}

VkDescriptorSet AppWindow::sceneTexture(VkImageView view) {
    // The old descriptor is released only after the GPU is done with it.
    if (view != sceneView_ || !sceneTexture_) {
        if (sceneTexture_) {
            VkDescriptorSet old = sceneTexture_;
            context_.defer([old] { ImGui_ImplVulkan_RemoveTexture(old); });
        }
        sceneTexture_ = view ? ImGui_ImplVulkan_AddTexture(view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) : VK_NULL_HANDLE;
        sceneView_ = view;
    }
    return sceneTexture_;
}

bool AppWindow::minimized() const { return (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) != 0; }

void AppWindow::beginUi() {
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
}

void AppWindow::endFrame(const std::function<void(VkCommandBuffer, uint32_t)>& renderScene) {
    ImGui::Render();
    VulkanContext::Frame frame;
    if (!context_.beginFrame(frame)) return;
    if (renderScene) renderScene(frame.cmd, frame.frameIndex);

    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = frame.swapchainView;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue.color = {{0.06f, 0.06f, 0.07f, 1.0f}};
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, frame.extent};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &color;
    vkCmdBeginRendering(frame.cmd, &ri);
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), frame.cmd);
    vkCmdEndRendering(frame.cmd);
    context_.endFrame(frame);
}

}  // namespace me::render
