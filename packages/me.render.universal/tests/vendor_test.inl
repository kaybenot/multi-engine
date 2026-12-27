// The makers' own upscalers and frame generators (docs/design/upscaling.md): `render_tests --vendors <packages folder>
// [--gpu <out-prefix>]` on a computer with a graphics card and the vendor files installed (the Package Manager, or
// ME_VENDOR_DIR). Not a part of the test run: it needs the files, a visible window and about a minute. Included by
// RenderTests.cpp, inside its anonymous namespace.

// How far two pictures are apart: the mean difference of their luminance, 0..1.
float difference(const Image& a, const Image& b) {
    double sum = 0;
    for (size_t i = 0; i + 3 < std::min(a.rgba.size(), b.rgba.size()); i += 4)
        sum += std::abs(0.2126 * (a.rgba[i] - b.rgba[i]) + 0.7152 * (a.rgba[i + 1] - b.rgba[i + 1]) + 0.0722 * (a.rgba[i + 2] - b.rgba[i + 2])) / 255.0;
    return a.rgba.size() == b.rgba.size() && !a.rgba.empty() ? static_cast<float>(sum / (a.rgba.size() / 4.0)) : 1.0f;
}

// Looks at the window on the screen, as the player does, many times a second: where the middle of what it shows is.
class ScreenWatcher {
public:
#ifdef _WIN32
    static constexpr bool kWorks = true;
    explicit ScreenWatcher(SDL_Window* window)
        : window_(static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr))) {}
    void start() {
        seen_.clear();
        run_ = true;
        thread_ = std::thread([this] { watch(); });
    }
    std::vector<double> stop() {
        run_ = false;
        if (thread_.joinable()) thread_.join();
        return seen_;
    }

private:
    void watch() {
        RECT area{};
        GetClientRect(window_, &area);
        POINT corner{};
        ClientToScreen(window_, &corner);
        const int w = area.right, h = area.bottom;
        const HDC screen = GetDC(nullptr), memory = CreateCompatibleDC(screen);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = w;
        info.bmiHeader.biHeight = -h;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        const HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        const HGDIOBJ before = SelectObject(memory, bitmap);
        while (run_ && bits) {
            BitBlt(memory, 0, 0, w, h, screen, corner.x, corner.y, SRCCOPY);
            GdiFlush();
            const uint8_t* p = static_cast<const uint8_t*>(bits);
            double weight = 0, middle = 0;
            for (int y = h / 4; y < h * 3 / 4; y += 4)
                for (int x = 0; x < w; ++x) {
                    const uint8_t* at = p + (static_cast<size_t>(y) * w + x) * 4;
                    const uint8_t* edge = p + static_cast<size_t>(y) * w * 4;  // the background of this row
                    const int d = std::abs(at[0] - edge[0]) + std::abs(at[1] - edge[1]) + std::abs(at[2] - edge[2]);
                    if (d < 60) continue;
                    weight += 1, middle += x;
                }
            if (weight > 0) seen_.push_back(middle / weight);
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }
        SelectObject(memory, before);
        DeleteObject(bitmap);
        DeleteDC(memory);
        ReleaseDC(nullptr, screen);
    }
    HWND window_;
    std::thread thread_;
    std::atomic<bool> run_ = false;
    std::vector<double> seen_;
#else
    static constexpr bool kWorks = false;
    explicit ScreenWatcher(SDL_Window*) {}
    void start() {}
    std::vector<double> stop() { return {}; }
#endif
};

// Mistakes inside AMD's own library (FSR 3.1.6 of the SDK 2.4.0) that validation reports and only AMD can repair: the formats
// its shaders declare, the state of its own back buffers, a line width of 0, and what it does not destroy (each of its
// swapchains makes its "FrameRenderedSemaphore"s twice). They are printed, but not counted.
void vendorSink(LogLevel level, std::string_view message) {
    const int before = g_vulkanErrors;
    countingSink(level, message);
    for (const char* known : {"AMD FSR", "rw_dilated_motion_vectors", "rw_farthest_depth", "rw_current_luma", "rw_spd_mip", "rw_output",
                              "VUID-VkGraphicsPipelineCreateInfo-pDynamicStates-00749", "VUID-vkDestroyDevice-device-05137"})
        if (message.find(known) != std::string_view::npos) g_vulkanErrors = before;
}

int testVendors(const std::string& packagesFolder, const std::string& outPrefix, bool validation) {
    std::printf("vendors\n");
    setLogSink(vendorSink);
    // like a game client: the packages first, then the device
    PackageCatalog& catalog = PackageCatalog::instance();
    catalog.scanEngine(packagesFolder, native::executableDirectory());
    std::vector<std::unique_ptr<Package>> packages;
    for (const char* id : {"me.upscaling.dlss", "me.upscaling.fsr", "me.upscaling.xess"}) {
        const PackageManifest* manifest = catalog.find(id);
        std::string error;
        const PackageEntry* entry = manifest ? catalog.loadRuntime(*manifest, &error) : nullptr;
        if (!entry || !entry->create) std::printf("  %s: %s\n", id, manifest ? error.c_str() : "no such package");
        else packages.push_back(entry->create());
    }
    CHECK(packages.size() == 3);

    const uint32_t W = 960, H = 540;
    AppWindowSettings ws;
    ws.title = "render_tests --vendors";
    ws.width = W;
    ws.height = H;
    ws.context = g_graphics;
    ws.context.validation = validation;
    ws.context.vsync = false;
    ws.shaderDirectory = ME_SHADER_DIR;
    ws.errorDialogs = false;
    AppWindow app;
    std::string error;
    if (!app.init(ws, &error)) {
        std::printf("  no GPU: %s\n", error.c_str());
        CHECK(false);
        return 1;
    }
    app.show(false);
    SDL_SetWindowAlwaysOnTop(app.window(), true);  // (the watcher sees what is on the screen)
    SceneRenderer scene;
    if (!scene.init(app.device(), ws.shaderDirectory, &error)) {
        std::printf("  renderer: %s\n", error.c_str());
        CHECK(false);
        app.shutdown();
        return 1;
    }
    rhi::Device& device = app.device();
    FrameGeneration& generation = FrameGeneration::instance();
    std::string reason;
    for (Upscaler* u : Upscalers::instance().all()) {
        const bool runs = u->available(device, &reason);
        std::printf("  upscaler %s: %s\n", u->id(), runs ? "runs" : reason.c_str());
    }
    for (FrameGenerator* g : generation.generators()) {
        const bool runs = g->available(device, &reason);
        std::printf("  frame generator %s: %s", g->id(), runs ? "runs" : reason.c_str());
        if (runs) std::printf(", up to %u new frames", g->maxFrames(device));
        std::printf("\n");
    }

    SceneView view;
    view.drawGrid = false;
    view.deltaTime = 1.0f / 60.0f;
    std::vector<DrawItem> items;
    float height = 0;  // of the camera
    // work for the graphics card besides the picture: a wall drawn this many times at 4K
    const SceneRenderer::TargetHandle loadTarget = scene.createTarget();
    std::vector<DrawItem> loadItems{box({0, 0, 0}, {30.0f, 30.0f, 0.2f}, 1, 1, 1)};
    int load = 0;
    const auto show = [&](const QualityLevel& q, float x, const char* generator, uint32_t frames) {
        scene.setQuality(q);
        generation.request(device, generator, "", frames);
        view.cameraPosition = {x, height, 8};
        view.view = lookAt(view.cameraPosition, {x, height, 0}, {0, 1, 0});
        view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
        view.time += view.deltaTime;
        app.pollEvents({});
        app.beginUi();
        scene.ensureTarget(W, H);
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::GetBackgroundDrawList()->AddImage(ImTextureRef(static_cast<ImTextureID>(app.sceneTexture(scene.colorView()))), vp->Pos,
                                                 ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y));
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) {
            if (load > 0) {
                scene.setTarget(loadTarget);
                scene.ensureTarget(3840, 2160);
                for (int i = 0; i < load; ++i) scene.render(cmd, frameIndex, view, loadItems);
                scene.setTarget(0);
            }
            scene.setGenerateFrames(true);
            scene.render(cmd, frameIndex, view, items);
            scene.setGenerateFrames(false);
        });
    };
    // one pixel of the full picture at the distance of the boxes, in world units
    const float pixel = 2.0f * std::tan(view.fovY * 0.5f) * 8.0f / static_cast<float>(H);

    // --- upscalers: a wall of thin turned boxes, the camera moves past it and stops. The picture must be nearer to the
    // one drawn at full size than, or about as near as, the engine's own scaling: a wrong sign of the motion or of the
    // jitter, or a wrong depth, smears the moving one and shakes the still one.
    for (int i = 0; i < 260; ++i) {
        const float a = static_cast<float>(i);
        items.push_back(box({std::fmod(a * 1.37f, 16.0f) - 8.0f, std::fmod(a * 0.83f, 8.0f) - 4.0f, -std::fmod(a * 0.31f, 3.0f)}, {0.9f, 0.06f, 0.06f},
                            0.2f + 0.8f * std::fmod(a * 0.37f, 1.0f), 0.2f + 0.8f * std::fmod(a * 0.71f, 1.0f), 0.2f + 0.8f * std::fmod(a * 0.13f, 1.0f)));
        items.back().instance.roll = a * 0.7f;
        items.back().entity = 10 + static_cast<uint32_t>(i);
    }
    struct Pictures {
        Image moving, still;
    };
    const auto play = [&](const QualityLevel& q) {
        Pictures out;
        float x = -1.5f;
        height = -0.7f;
        for (int i = 0; i < 60; ++i) {
            height += 1.7f * pixel;  // (both ways: a wrong sign shows in either)
            show(q, x += 3.3f * pixel, "", 0);
        }
        device.waitIdle();
        out.moving = readback(device, scene.colorImage(), W, H);
        for (int i = 0; i < 40; ++i) show(q, x, "", 0);
        device.waitIdle();
        out.still = readback(device, scene.colorImage(), W, H);
        return out;
    };
    QualityLevel level;
    level.antiAliasing = AntiAliasing::TAA;
    const Pictures reference = play(level);
    reference.moving.writePpm(outPrefix + "_vendor_reference_moving.ppm");
    reference.still.writePpm(outPrefix + "_vendor_reference_still.ppm");
    const std::pair<UpscaleQuality, const char*> qualities[] = {
        {UpscaleQuality::NativeAA, "native"}, {UpscaleQuality::Quality, "quality"}, {UpscaleQuality::Performance, "performance"}};
    for (const auto& [quality, name] : qualities) {
        QualityLevel own = level;
        own.renderScale = upscaleRenderScale(quality, 1.0f);
        const Pictures engine = play(own);
        const float ownMoving = difference(engine.moving, reference.moving), ownStill = difference(engine.still, reference.still);
        std::printf("  %-12s engine: moving %.4f, still %.4f\n", name, ownMoving, ownStill);
        for (Upscaler* u : Upscalers::instance().all()) {
            if (!u->available(device, nullptr)) continue;
            QualityLevel theirs = level;
            theirs.upscaler = u->id();
            theirs.upscaleQuality = quality;
            const Pictures p = play(upscaledQuality(theirs, device));
            const float moving = difference(p.moving, reference.moving), still = difference(p.still, reference.still);
            std::printf("  %-12s %-6s: moving %.4f, still %.4f%s\n", name, u->id(), moving, still, scene.lastUpscaler() == u->id() ? "" : "  NOT USED");
            p.moving.writePpm(outPrefix + "_vendor_" + u->id() + "_" + name + "_moving.ppm");
            p.still.writePpm(outPrefix + "_vendor_" + u->id() + "_" + name + "_still.ppm");
            CHECK(scene.lastUpscaler() == u->id());
            CHECK(moving < ownMoving * 1.5f + 0.01f && still < ownStill * 1.5f + 0.01f);
        }
    }

    // --- frame generation: a slow game, 20 frames a second, in which the box jumps 16 pixels a frame. New frames show it
    // between two of those places, and only a look at the screen tells.
    items = {box({0, 0, 0}, {1.5f, 1.5f, 0.2f}, 1, 1, 1)};
    items[0].entity = 5;
    level.antiAliasing = AntiAliasing::FXAA;
    height = 0;
    view.deltaTime = 0.05f;  // (the time a frame really takes: XeSS spaces its frames by it)
    ScreenWatcher watcher(app.window());
    const auto run = [&](const QualityLevel& q, const char* generator, uint32_t frames, bool& used) {
        const auto at = [&](int i) { return static_cast<float>(std::abs(i % 24 - 12) - 6) * 16.0f * pixel; };
        for (int i = 0; i < 24; ++i) show(q, at(i), generator, frames);  // (the swapchain is made again, shaders are compiled)
        watcher.start();
        const auto start = std::chrono::steady_clock::now();
        for (int i = 24; i < 96; ++i) {
            show(q, at(i), generator, frames);
            std::this_thread::sleep_until(start + std::chrono::milliseconds(50 * (i - 23)));
        }
        used = generation.frames() == frames && (frames == 0 || (generation.active() && std::string_view(generation.active()->id()) == generator));
        return watcher.stop();
    };
    bool used = false;
    const std::vector<double> drawn = run(level, "", 0, used);
    const auto between = [&](const std::vector<double>& seen) {
        size_t count = 0;
        for (const double x : seen) count += std::none_of(drawn.begin(), drawn.end(), [&](double d) { return std::abs(d - x) < 3.0; }) ? 1 : 0;
        return seen.empty() ? 0.0 : static_cast<double>(count) / static_cast<double>(seen.size());
    };
    std::printf("  drawn frames only: %zu looks at the screen\n", drawn.size());
    if (ScreenWatcher::kWorks) CHECK(drawn.size() > 100);
    for (FrameGenerator* g : generation.generators()) {
        if (!g->available(device, nullptr)) continue;
        for (const bool upscaled : {false, true}) {
            QualityLevel q = level;
            if (upscaled) {
                q.upscaler = "auto";
                q.upscaleQuality = UpscaleQuality::Quality;
                q = upscaledQuality(q, device);
            }
            const double share = between(run(q, g->id(), 1, used));
            std::printf("  %-6s%s: %.0f %% of the looks show the box between two drawn places%s\n", g->id(), upscaled ? " with an upscaler" : "", share * 100.0,
                        used ? "" : ("  NOT USED: " + generation.failure()).c_str());
            CHECK(used);
            if (ScreenWatcher::kWorks) CHECK(share > 0.2);
        }
        // off again: only drawn frames, through Vulkan's own swapchain
        const double off = between(run(level, "", 0, used));
        std::printf("  %-6s off: %.0f %%\n", g->id(), off * 100.0);
        CHECK(generation.active() == nullptr);
        if (ScreenWatcher::kWorks) CHECK(off < 0.05);
    }

    // --- the same in a game that keeps the graphics card busy all the time, about 70 frames a second and no pause between
    // them: the new frames have to be made and shown while the next one is drawn. Shown together with the drawn one they
    // are hardly ever seen, although they are made: half of the looks should show them.
    const auto busy = [&](const char* generator, uint32_t frames, double& frameMs, double& shown) {
        const auto at = [&](int i) { return static_cast<float>(std::abs(i % 24 - 12) - 6) * 16.0f * pixel; };
        const auto draw = [&](int from, int to) {
            auto last = std::chrono::steady_clock::now();
            const auto start = last;
            for (int i = from; i < to; ++i) {
                show(level, at(i), generator, frames);
                const auto now = std::chrono::steady_clock::now();
                view.deltaTime = static_cast<float>(std::chrono::duration<double>(now - last).count());
                last = now;
            }
            return std::chrono::duration<double, std::milli>(last - start).count() / (to - from);
        };
        draw(0, 48);
        watcher.start();
        frameMs = draw(48, 288);
        shown = perf::current(perf::id(perf::Stat::ShownFps));
        used = generation.frames() == frames;
        return watcher.stop();
    };
    if (ScreenWatcher::kWorks) {
        double frameMs = 0, shown = 0;
        for (load = 1; load < 64; load = load * 3 / 2 + 1) {
            busy("", 0, frameMs, shown);
            if (frameMs > 13.0) break;
        }
        std::printf("  a busy graphics card: %.1f ms a frame\n", frameMs);
        for (FrameGenerator* g : generation.generators()) {
            if (!g->available(device, nullptr)) continue;
            const double share = between(busy(g->id(), 1, frameMs, shown));
            std::printf("  %-6s busy: %.1f ms a frame, %.0f drawn and %.0f shown a second, %.0f %% of the looks show a new frame%s\n", g->id(), frameMs, 1000.0 / frameMs,
                        shown, share * 100.0, used ? "" : "  NOT USED");
            CHECK(used && share > 0.35 && share < 0.65);
            CHECK(shown > 1.8 * 1000.0 / frameMs);
        }
        load = 0;
    }
    generation.stop();
    device.waitIdle();
    scene.setTarget(0);
    scene.destroyTarget(loadTarget);
    scene.shutdown();
    app.shutdown();
    CHECK(g_vulkanErrors == 0);
    return 0;
}
