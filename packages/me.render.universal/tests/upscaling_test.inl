// Upscalers and frame generation (docs/design/upscaling.md) without a vendor's library: a stand-in upscaler that only
// stretches the picture, and a stand-in generator that is told about frames and generates none. What the real ones are
// given is checked here; their own pictures need a graphics card. Included by RenderTests.cpp, inside its anonymous namespace.

struct StretchUpscaler final : Upscaler {
    const char* id() const override { return "test-stretch"; }
    const char* name() const override { return "Stretch"; }
    bool available(rhi::Device&, std::string* reason) override {
        if (!works && reason) *reason = "switched off";
        return works;
    }
    int preference(rhi::Device&) override { return 7; }
    bool prepare(rhi::Device&, const TemporalFrame& frame, std::string* error) override {
        prepared = frame;
        if (refuses && error) *error = "too small";
        return !refuses;
    }
    void record(rhi::Device& device, rhi::CommandList& cmd, const TemporalFrame& frame) override {
        frames.push_back(frame);
        VulkanContext* context = vulkanContext(device);
        if (!context) return;
        const auto barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier>(vulkanFunction(*context, "vkCmdPipelineBarrier"));
        const auto blit = reinterpret_cast<PFN_vkCmdBlitImage>(vulkanFunction(*context, "vkCmdBlitImage"));
        const VkImage from = context->nativeImage(frame.color.texture), to = context->nativeImage(frame.output.texture);
        recordVulkan(*context, cmd, [=](VkCommandBuffer list) {
            auto move = [&](VkImage image, VkImageLayout before, VkImageLayout after) {
                VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                b.srcAccessMask = b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
                b.oldLayout = before;
                b.newLayout = after;
                b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.image = image;
                b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                barrier(list, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
            };
            // (the images are where an upscaler gets them, and go back there: the output with a compute shader's write)
            move(from, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkImageBlit region{};
            region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.srcOffsets[1] = {static_cast<int32_t>(frame.renderWidth), static_cast<int32_t>(frame.renderHeight), 1};
            region.dstOffsets[1] = {static_cast<int32_t>(frame.outputWidth), static_cast<int32_t>(frame.outputHeight), 1};
            blit(list, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, VK_IMAGE_LAYOUT_GENERAL, 1, &region, VK_FILTER_LINEAR);
            move(from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            move(to, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
        });
    }
    void dropView(rhi::Device&, uint32_t view) override { dropped.push_back(view); }

    bool works = true, refuses = false;
    TemporalFrame prepared;
    std::vector<TemporalFrame> frames;
    std::vector<uint32_t> dropped;
};

struct WatchingGenerator final : VulkanFrameGenerator {
    explicit WatchingGenerator(const char* id, bool works = true) : id_(id), works_(works) {}
    const char* id() const override { return id_; }
    const char* name() const override { return id_; }
    bool available(rhi::Device&, std::string* reason) override {
        if (!works_ && reason) *reason = "not here";
        return works_;
    }
    uint32_t maxFrames(rhi::Device&) override { return 3; }
    void prepare(rhi::Device&, rhi::CommandList&, const TemporalFrame& frame, uint32_t count) override {
        frames.push_back(frame);
        counts.push_back(count);
    }
    void marker(FrameMarker, uint64_t) override { ++markers; }
    VkResult createSwapchain(VulkanContext& context, const VkSwapchainCreateInfoKHR& info, VkSwapchainKHR* swapchain, std::string* error) override {
        ++attempts;
        if (broken) {
            *error = "broken";
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        ++swapchains;
        return VulkanFrameGenerator::createSwapchain(context, info, swapchain, error);
    }
    void destroySwapchain(VulkanContext& context, VkSwapchainKHR swapchain) override {
        --swapchains;
        VulkanFrameGenerator::destroySwapchain(context, swapchain);
    }
    VkResult present(VulkanContext& context, VkQueue queue, const VkPresentInfoKHR& info) override {
        ++presented;
        FrameGeneration::instance().shown(1 + (counts.empty() ? 0 : counts.back()));
        return VulkanFrameGenerator::present(context, queue, info);
    }
    std::vector<TemporalFrame> frames;
    std::vector<uint32_t> counts;
    int markers = 0, swapchains = 0, attempts = 0, presented = 0;
    bool broken = false;

private:
    const char* id_;
    bool works_;
};

// The settings: what a level stores, the scales, the player's changes, and what cameras without a history do.
void testUpscalingSettings() {
    QualityLevel level;
    CHECK(level.upscaler.empty() && level.generatedFrames == 0 && level.frameGenerator == "auto");
    level.upscaler = "fsr";
    level.upscaleQuality = UpscaleQuality::UltraPerformance;
    level.upscaleSharpness = 0.25f;
    level.generatedFrames = 7;  // (more than a card can: the generator limits it, not the setting)
    level.frameGenerator = "xess";
    QualityLevel read;
    read.read(level.write());
    CHECK(read.upscaler == "fsr" && read.upscaleQuality == UpscaleQuality::UltraPerformance && read.upscaleSharpness == 0.25f);
    CHECK(read.generatedFrames == 7 && read.frameGenerator == "xess");
    CHECK(upscaleRenderScale(UpscaleQuality::NativeAA, 0.7f) == 1.0f && upscaleRenderScale(UpscaleQuality::Performance, 0.7f) == 0.5f);
    CHECK(upscaleRenderScale(UpscaleQuality::Custom, 0.7f) == 0.7f && upscaleRenderScale(UpscaleQuality::Custom, 2.0f) == 1.0f);

    UpscalingOverrides& player = upscalingOverrides();
    player.upscaler = "";
    player.quality = static_cast<int>(UpscaleQuality::Balanced);
    player.generatedFrames = 0;
    const QualityLevel mine = withQualityOverrides(level);
    CHECK(mine.upscaler.empty() && mine.upscaleQuality == UpscaleQuality::Balanced && mine.generatedFrames == 0 && mine.frameGenerator == "xess");
    player = {};
    CHECK(withQualityOverrides(level).write() == level.write());

    // an upscaler needs TAA's history: cameras without one have none
    level.antiAliasing = AntiAliasing::TAA;
    Camera camera;
    CHECK(cameraQuality(level, camera).upscaler == "fsr");
    camera.targetTexture = 1;
    camera.renderInterval = 2;
    CHECK(cameraQuality(level, camera).upscaler.empty());

    StretchUpscaler stretch;
    CHECK(stretch.jitterPhases(1.0f) == 8 && stretch.jitterPhases(1.5f) == 18 && stretch.jitterPhases(2.0f) == 32 && stretch.jitterPhases(3.0f) == 72);
    CHECK(std::abs(stretch.mipBias(0.5f) + 2.0f) < 1e-6f && std::abs(stretch.mipBias(1.0f) + 1.0f) < 1e-6f);
}

// What an upscaler is given holds no pattern that stays on the screen: it takes one for detail of the surfaces and sharpens it
// (diagonal stripes on walls). A plain floor seen from right above beside a long wall, once with only ambient occlusion, and
// under a long beam, once with only the sun's soft shadow: along a row of pixels nothing changes but the noise. The stand-in
// passes the frames on as they are; the noise of one frame, and what is left of it when eight frames in a row are averaged.
void testUpscalerNoise(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    rhi::Device& device = app.device();
    if (!vulkanContext(device)) return;
    std::printf("the noise an upscaler is given\n");
    const uint32_t W = 480, H = 270, kFrames = 24, kTogether = 8;
    const QualityLevel qualityBefore = scene.quality();
    const SceneRenderer::TargetHandle output = scene.createTarget();
    scene.setTarget(output);
    scene.ensureTarget(W, H);
    StretchUpscaler stretch;
    Upscalers::instance().add(&stretch);
    SceneView view;
    view.cameraPosition = {0, 4.0f, 0};
    view.view = lookAt(view.cameraPosition, {0, 0, 0}, {0, 0, -1});
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.deltaTime = 1.0f / 60.0f;
    view.environment.exposure.mode = 0;
    view.environment.exposure.fixedEV = 10.5f;
    view.environment.bloom.intensity = 0.0f;
    view.environment.vignette.intensity = 0.0f;
    view.environment.ambientOcclusion.radius = 1.0f;
    view.environment.ambientOcclusion.intensity = 1.0f;
    for (int i = 0; i < 3; ++i) view.lighting.ambientSky[i] = view.lighting.ambientEquator[i] = view.lighting.ambientGround[i] = 1.0f;
    view.lighting.sunDirection = normalize(Vec3{0, 1.0f, -0.6f});
    for (const bool sun : {false, true}) {
        if (!sun && device.caps().tier == rhi::Tier::Compat) continue;  // (its materials do without ambient occlusion)
        const char* name = sun ? "soft sun shadow" : "ambient occlusion";
        view.lighting.sunIntensity = sun ? 5000.0f : 0.0f;
        view.lighting.ambientIntensity = sun ? 500.0f : 10000.0f;
        // the wall, or the beam above, is in the upper half of the picture, what it does to the floor in the lower one
        const std::vector<DrawItem> items = {box({0, -0.2f, 0}, {40, 0.2f, 40}, 0.4f, 0.4f, 0.4f),
                                             sun ? box({0, 2.0f, -0.4f}, {40, 0.2f, 0.6f}, 0.4f, 0.4f, 0.4f) : box({0, 0, -1.0f}, {40, 0.4f, 2.0f}, 0.4f, 0.4f, 0.4f)};
        QualityLevel q;
        q.antiAliasing = AntiAliasing::TAA;
        q.upscaler = "test-stretch";
        q.upscaleQuality = UpscaleQuality::NativeAA;
        q.contactShadowSteps = 0;
        q.screenSpaceReflections = false;
        q.ssgiQuality = 0;
        q.ambientOcclusion = !sun;
        scene.setQuality(q);
        ShadowSettings shadows;
        shadows.enabled = sun;
        shadows.filter = ShadowFilter::PCSS;
        shadows.sunAngle = 10.0f;
        scene.setShadowSettings(shadows);
        std::vector<Image> pictures;
        view.cut = true;
        for (uint32_t i = 0; i < kFrames + 4; ++i) {
            view.time += view.deltaTime;
            device.immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
            view.cut = false;
            if (i >= 4) pictures.push_back(readback(device, scene.colorImage(), W, H));
        }
        CHECK(scene.lastUpscaler() == "test-stretch");
        pictures.back().writePpm(outPrefix + (sun ? "_noise_sun.ppm" : "_noise_ao.ppm"));
        // rows of the floor where the effect fades: 0..255, minus the row's mean around the pixel
        const uint32_t reach = 12;
        const auto noise = [&](uint32_t together) {
            double sum = 0.0;
            size_t n = 0;
            for (uint32_t y = H / 2 + 3; y < H - 8; ++y) {
                const auto at = [&](uint32_t x, uint32_t row) { return static_cast<double>(pictures[0].rgba[(size_t{row} * W + x) * 4 + 1]); };
                double above = 0.0, below = 0.0;
                for (uint32_t x = 100; x < 380; ++x) above += at(x, y - 3) / 280.0, below += at(x, y + 3) / 280.0;
                if (std::abs(above - below) < 1.5) continue;
                for (uint32_t from = 0; from + together <= kFrames; from += kTogether) {
                    std::vector<double> row(W, 0.0);
                    for (uint32_t f = from; f < from + together; ++f)
                        for (uint32_t x = 0; x < W; ++x) row[x] += pictures[f].rgba[(size_t{y} * W + x) * 4 + 1] / static_cast<double>(together);
                    for (uint32_t x = 60; x < W - 60; ++x) {
                        double around = 0.0;
                        for (uint32_t i = x - reach; i <= x + reach; ++i) around += row[i] / (2 * reach + 1);
                        sum += (row[x] - around) * (row[x] - around);
                        ++n;
                    }
                }
            }
            return n > 3000 ? std::sqrt(sum / static_cast<double>(n)) : -1.0;
        };
        const double one = noise(1), eight = noise(kTogether);
        std::printf("  %s: %.2f of 255 in a frame, %.2f left of it in eight\n", name, one, eight);
        CHECK(one > 0.0 && eight > 0.0);
        CHECK(eight < std::max(0.35 * one, 0.4));
    }
    Upscalers::instance().remove(&stretch);
    scene.setShadowSettings(ShadowSettings{});
    scene.setTarget(0);
    scene.destroyTarget(output);
    scene.setQuality(qualityBefore);
}

void testUpscaling(AppWindow& app, SceneRenderer& scene, const std::string& outPrefix) {
    std::printf("upscalers and frame generation\n");
    rhi::Device& device = app.device();
    if (!vulkanContext(device)) {
        std::printf("  skipped: they run on Vulkan\n");
        return;
    }
    const uint32_t W = 480, H = 270;
    const QualityLevel qualityBefore = scene.quality();
    const SceneRenderer::TargetHandle output = scene.createTarget();
    scene.setTarget(output);
    scene.ensureTarget(W, H);

    // --- who draws: the named one, the best one, none
    Upscalers& upscalers = Upscalers::instance();
    CHECK(upscalers.choose(device, "auto") == nullptr);
    QualityLevel level;
    level.antiAliasing = AntiAliasing::MSAA4;
    level.upscaler = "auto";
    level.upscaleQuality = UpscaleQuality::Performance;
    CHECK(upscaledQuality(level, device).upscaler.empty());  // none here: the engine's own scales up
    CHECK(upscaledQuality(level, device).antiAliasing == AntiAliasing::TAA && upscaledQuality(level, device).renderScale == 0.5f);
    StretchUpscaler stretch;
    upscalers.add(&stretch);
    CHECK(upscalers.choose(device, "auto") == &stretch && upscalers.choose(device, "dlss") == &stretch && upscalers.choose(device, "") == nullptr);
    stretch.works = false;
    CHECK(upscalers.choose(device, "test-stretch") == nullptr);
    stretch.works = true;
    const QualityLevel scaled = upscaledQuality(level, device);
    CHECK(scaled.upscaler == "test-stretch");

    // --- the picture: a box turned a little, so its edges cross the pixels
    SceneView view;
    view.cameraPosition = {0, 1.5f, 6};
    view.view = lookAt(view.cameraPosition, {0, 1.0f, 0}, {0, 1, 0});
    view.projection = perspective(view.fovY, static_cast<float>(W) / static_cast<float>(H), view.nearPlane, view.farPlane);
    view.drawGrid = false;
    view.deltaTime = 1.0f / 60.0f;
    std::vector<DrawItem> items = {box({0, 0, 0}, {2, 2, 2}, 1, 1, 1)};
    items[0].instance.roll = 0.05f;
    items[0].entity = 5;
    auto draw = [&](const QualityLevel& q) {
        scene.setQuality(q);
        view.time += view.deltaTime;
        device.immediate([&](rhi::CommandList& cmd) { scene.render(cmd, 0, view, items); });
        return readback(device, scene.colorImage(), W, H);
    };
    QualityLevel native = scaled;
    native.upscaler.clear();
    native.renderScale = 1.0f;
    native.antiAliasing = AntiAliasing::None;
    const Image reference = draw(native);
    CHECK(scene.lastUpscaler().empty() && stretch.frames.empty());

    std::vector<Image> pictures;
    for (int i = 0; i < 34; ++i) pictures.push_back(draw(scaled));
    pictures.back().writePpm(outPrefix + "_upscaled.ppm");
    reference.writePpm(outPrefix + "_upscaled_reference.ppm");
    CHECK(scene.lastUpscaler() == "test-stretch" && stretch.frames.size() == 34 && stretch.dropped.empty());
    const float inside = pictures.back().luminance(W / 2, H / 2), outside = pictures.back().luminance(20, 20);
    CHECK(std::abs(inside - reference.luminance(W / 2, H / 2)) < 0.03f && std::abs(outside - reference.luminance(20, 20)) < 0.03f);

    const TemporalFrame& f = stretch.frames[1];
    CHECK(f.renderWidth == W / 2 && f.renderHeight == H / 2 && f.outputWidth == W && f.outputHeight == H);
    CHECK(stretch.frames[0].reset && !f.reset && f.preExposure > 0.0f && std::abs(f.deltaTime - 1.0f / 60.0f) < 1e-6f);
    CHECK(device.textureDesc(f.color.texture).width == W / 2 && device.textureDesc(f.output.texture).width == W);
    CHECK(device.textureDesc(f.depth.texture).width == W / 2 && device.textureDesc(f.motion.texture).width == W / 2);
    CHECK(std::abs(f.verticalFov - view.fovY) < 1e-4f && std::abs(f.aspect - static_cast<float>(W) / static_cast<float>(H)) < 1e-3f);
    CHECK(dot(f.cameraForward, normalize(Vec3{0, -0.5f, -6})) > 0.999f && f.cameraRight.x > 0.999f && f.cameraUp.y > 0.9f);
    // the jitter: 32 places at half the size, all different, then the round starts over
    CHECK(stretch.frames[32].jitterX == stretch.frames[0].jitterX && stretch.frames[33].jitterY == stretch.frames[1].jitterY);
    for (size_t i = 1; i < 32; ++i) CHECK(stretch.frames[i].jitterX != stretch.frames[0].jitterX);

    // jitterX, jitterY say how far the picture is shifted right and down: the box's middle moves with them
    {
        std::array<std::vector<double>, 2> jitter, middle;
        for (size_t i = 1; i <= 32; ++i) {
            double weight = 0, mx = 0, my = 0;
            const uint8_t* corner = &pictures[i].rgba[0];
            for (uint32_t y = 0; y < H; ++y)
                for (uint32_t x = 0; x < W; ++x) {
                    const uint8_t* p = &pictures[i].rgba[(size_t{y} * W + x) * 4];
                    const double d = std::abs(p[0] - corner[0]) + std::abs(p[1] - corner[1]) + std::abs(p[2] - corner[2]);
                    weight += d, mx += d * x, my += d * y;
                }
            jitter[0].push_back(stretch.frames[i].jitterX * 2.0), jitter[1].push_back(stretch.frames[i].jitterY * 2.0);  // pixels of the output
            middle[0].push_back(mx / weight), middle[1].push_back(my / weight);
        }
        for (size_t axis = 0; axis < 2; ++axis) {
            double meanJ = 0, meanM = 0, together = 0, alone = 0;
            for (size_t i = 0; i < 32; ++i) meanJ += jitter[axis][i] / 32, meanM += middle[axis][i] / 32;
            for (size_t i = 0; i < 32; ++i) {
                together += (jitter[axis][i] - meanJ) * (middle[axis][i] - meanM);
                alone += (jitter[axis][i] - meanJ) * (jitter[axis][i] - meanJ);
            }
            std::printf("  the picture moves %.2f pixels per pixel of jitter %s\n", together / alone, axis == 0 ? "to the right" : "down");
            CHECK(together / alone > 0.8 && together / alone < 1.2);
        }
    }

    // --- sharper textures for the smaller picture; the materials' samplers change, and change back
    scene.setTextureMipBias(-2.05f);
    CHECK(scene.textureMipBias() == -2.0f);
    draw(scaled);
    scene.setTextureMipBias(0.0f);
    CHECK(scene.textureMipBias() == 0.0f);

    // --- an upscaler that cannot do this size: the engine's anti-aliasing scales up, and its history of the view goes
    const size_t before = stretch.frames.size();
    stretch.refuses = true;
    const Image fallback = draw(scaled);
    CHECK(scene.lastUpscaler().empty() && stretch.frames.size() == before && stretch.dropped.size() == 1);
    CHECK(std::abs(fallback.luminance(W / 2, H / 2) - reference.luminance(W / 2, H / 2)) < 0.03f);
    stretch.refuses = false;
    draw(scaled);
    CHECK(scene.lastUpscaler() == "test-stretch" && stretch.frames.back().reset);
    // orthographic views have no upscaler
    view.orthographic = true;
    draw(scaled);
    CHECK(scene.lastUpscaler().empty());
    view.orthographic = false;
    draw(scaled);
    const uint32_t shown = stretch.frames.back().view;
    scene.setTarget(0);
    scene.destroyTarget(output);
    CHECK(stretch.dropped.size() == 3 && stretch.dropped.back() == shown);
    upscalers.remove(&stretch);
    CHECK(upscalers.find("test-stretch") == nullptr);

    // --- frame generation: who does it
    FrameGeneration& generation = FrameGeneration::instance();
    WatchingGenerator absent("a-absent", false), first("b-first"), second("c-second");
    generation.add(&second);
    generation.add(&absent);
    generation.add(&first);
    generation.request(device, "auto", "", 1);
    CHECK(generation.requested() == &first && generation.frames() == 0);  // (nothing presents through it yet)
    generation.request(device, "auto", "c-second", 1);
    CHECK(generation.requested() == &second);
    generation.request(device, "a-absent", "", 1);
    CHECK(generation.requested() == &first);
    generation.request(device, "b-first", "c-second", 0);
    CHECK(generation.requested() == nullptr);

    // --- the window's swapchain is made through it, and it gets the finished view with any anti-aliasing
    const SceneRenderer::TargetHandle window = scene.createTarget();
    scene.setTarget(window);
    scene.ensureTarget(W, H);
    float x = 0.0f;
    auto show = [&](const QualityLevel& q, uint32_t frames) {
        scene.setQuality(q);
        generation.request(device, "c-second", "", frames);
        view.time += view.deltaTime;
        items[0].instance.position[0] = x += 0.1f;
        app.pollEvents({});
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) {
            scene.setGenerateFrames(true);
            scene.render(cmd, frameIndex, view, items);
            scene.setGenerateFrames(false);
        });
    };
    for (const AntiAliasing aa : {AntiAliasing::FXAA, AntiAliasing::MSAA4, AntiAliasing::TAA}) {
        QualityLevel q = native;
        q.antiAliasing = aa;
        second.frames.clear();
        second.counts.clear();
        for (int i = 0; i < 4; ++i) show(q, 9);
        CHECK(generation.active() == &second && generation.frames() == 3);  // (at most what it can)
        CHECK(second.frames.size() >= 3 && second.counts.back() == 3);
        const TemporalFrame& g = second.frames.back();
        CHECK(g.renderWidth == W && device.textureDesc(g.hudless.texture).width == W && !g.reset);
        CHECK(aa == AntiAliasing::TAA || (g.jitterX == 0.0f && g.jitterY == 0.0f));
        CHECK(second.frames[second.frames.size() - 2].frame + 1 == g.frame);
    }
    CHECK(second.presented > 0 && second.markers > 0 && second.swapchains == 1);
    // a frame sent in many submissions (a generator with a queue of its own gets in between them) is the same picture: what
    // one pass leaves bound for the next is bound again
    {
        VulkanContext& context = *vulkanContext(device);
        QualityLevel q = native;
        q.antiAliasing = AntiAliasing::None;
        const auto picture = [&](uint32_t parts) {
            context.setFrameParts(parts);
            for (int i = 0; i < 3; ++i) {  // (the first one counts the work the next ones divide)
                x = -0.1f;
                show(q, 1);
            }
            device.waitIdle();
            return readback(device, scene.colorImage(), W, H);
        };
        const Image whole = picture(0);
        CHECK(context.lastFrameParts() == 1);
        const Image parts = picture(8);
        std::printf("  a frame in %u submissions\n", context.lastFrameParts());
        CHECK(context.lastFrameParts() > 3 && context.lastFrameParts() <= 9);
        int most = 0;  // (the noise that hides banding changes from frame to frame)
        for (size_t i = 0; i < whole.rgba.size(); ++i) most = std::max(most, std::abs(whole.rgba[i] - parts.rgba[i]));
        CHECK(most <= 2);
        context.setFrameParts(0);
    }
    // the statistic of what the display gets counts the new frames too: here four pictures for every drawn frame
    const auto shownPerDrawn = [&](uint32_t frames) {
        const auto start = std::chrono::steady_clock::now();
        double seconds = 0;
        int drawn = 0;
        for (; seconds < 0.8; ++drawn, seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count()) show(native, frames);
        return perf::current(perf::id(perf::Stat::ShownFps)) * seconds / drawn;
    };
    const double four = shownPerDrawn(3);
    CHECK(four > 2.5 && four < 6.0);  // (frames differ in length: the statistic looks at the last half second)
    // HDR turned on and off while frames are generated, at the window's resolution and under it: the pictures handed over fit the
    // frame and can be copied (a generator that presents through another API does that)
    HdrState hdr;
    hdr.active = true;
    hdr.output = HdrOutput::Hdr10;
    hdr.format = rhi::Format::RGB10A2Unorm;
    hdr.paperWhite = hdr.uiWhite = 200;
    hdr.peak = 1000;
    for (const float scale : {1.0f, 0.5f})
        for (const HdrState& state : {HdrState{}, hdr, HdrState{}}) {
            QualityLevel q = native;
            q.antiAliasing = AntiAliasing::TAA;
            q.renderScale = scale;
            scene.setHdr(state);
            scene.ensureTarget(W, H);
            for (int i = 0; i < 2; ++i) show(q, 1);
            const TemporalFrame& g = second.frames.back();
            CHECK(g.renderWidth == static_cast<uint32_t>(std::lround(W * scale)));
            for (const rhi::Texture image : {g.depth.texture, g.motion.texture, g.hudless.texture})
                CHECK((device.textureDesc(image).usage & rhi::texture_usage::TransferSrc) != 0);
            for (const rhi::Texture image : {g.depth.texture, g.motion.texture})
                CHECK(device.textureDesc(image).width == g.renderWidth && device.textureDesc(image).height == g.renderHeight);
        }
    const size_t prepared = second.frames.size();
    show(native, 0);
    show(native, 0);
    CHECK(generation.active() == nullptr && second.frames.size() == prepared && second.swapchains == 0);
    const double one = shownPerDrawn(0);
    CHECK(one > 0.6 && one < 1.5);
    // a generator whose swapchain cannot be made: the game goes on without it, and it is not asked every frame
    second.broken = true;
    second.attempts = 0;
    for (int i = 0; i < 3; ++i) show(native, 1);
    CHECK(generation.active() != &second && generation.failure() == "broken" && second.attempts == 1);
    generation.stop();
    show(native, 0);
    for (WatchingGenerator* g : {&absent, &first, &second}) generation.remove(g);
    CHECK(generation.generators().empty());
    app.device().waitIdle();
    scene.setTarget(0);
    scene.destroyTarget(window);
    scene.setQuality(qualityBefore);
}
