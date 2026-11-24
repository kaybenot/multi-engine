// The Frame Debugger's stress test (included by FrameCaptureTests.cpp; docs/design/profiler-frame-debugger.md,
// "Stabilność"): what the window does with a capture, done to every pass and command, run with
// validation (--validation; synchronization and GPU-assisted validation through VK_LAYER_ENABLES).
// Nothing may crash, lose the device or leave API errors; the preview never uses a view of a
// destroyed image and nothing is left behind.

struct StressStats {
    size_t replays = 0, replayFailures = 0, previews = 0, texels = 0, histories = 0, captures = 0;
    double replayMs = 0, worstReplayMs = 0, historyMs = 0;
};

// A preview of each texture in `textures`, in a visualization mode each (every mode across the run),
// recorded into one frame (as the window does in renderOffscreen), with the probe read back.
void previewFrame(AppWindow& app, SceneRenderer& renderer, Scene& s, TexturePreview& preview, const std::vector<rhi::Texture>& textures,
                  StressStats& st, int modeOffset) {
    rhi::Device& device = app.device();
    app.pollEvents({});
    app.beginUi();
    app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) {
        renderer.render(cmd, frameIndex, s.view, s.items);
        int n = 0;
        for (rhi::Texture t : textures) {
            const auto info = device.debug().texture(t);
            CHECK(info.has_value());  // never a destroyed texture
            if (!info) continue;
            TexturePreview::Params p;
            p.mode = static_cast<rhi::VisualizeHint>((modeOffset + n++) % 11);
            p.probeX = static_cast<int>(info->desc.width / 2);
            p.probeY = static_cast<int>(info->desc.height / 2);
            p.layer = std::max(info->desc.layers, 1u) - 1;
            p.mip = std::max(info->desc.mips, 1u) - 1;
            if (preview.record(cmd, frameIndex, t, info->desc, p)) ++st.previews;
            if (n >= 48) break;  // the preview's set pool: 64 a frame
        }
        if (n > 0) CHECK(preview.staleViews() == 0);  // every kept view belongs to a live texture (the same object)
    });
}

void testStress(AppWindow& app, SceneRenderer& renderer, bool full) {
    std::printf("stress\n");
    rhi::Device& device = app.device();
    StressStats st;
    TexturePreview preview;
    std::string error;
    CHECK(preview.init(device, ME_SHADER_DIR, &error));
    Scene s = simpleScene();
    everything(s);
    renderer.setQuality(s.quality);
    renderer.setShadowSettings(s.shadows);
    renderer.setLabel("Scene view");
    auto frames = [&](int n) {
        for (int f = 0; f < n; ++f) {
            app.pollEvents({});
            app.beginUi();
            app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) { renderer.render(cmd, frameIndex, s.view, s.items); });
        }
    };
    frames(20);
    device.waitIdle();
    device.flushDeferred();
    const size_t texturesBefore = device.debug().count(rhi::ObjectType::Texture);
    const size_t buffersBefore = device.debug().count(rhi::ObjectType::Buffer);
    const size_t viewsBefore = device.debug().count(rhi::ObjectType::TextureView);
    const int errorsBefore = g_apiErrors;
    const bool replay = device.caps().frameCaptureReplay;
    {
        std::shared_ptr<FrameCapture> capture = captureFrame(app, renderer, s, "Scene view");
        CHECK(capture != nullptr);
        if (!capture || capture->graphs.empty()) return;
        capture->onRelease = [&](rhi::Texture t) { preview.forget(t); };  // as the window does
        const CaptureGraph& g = capture->graphs[0];
        std::map<std::string, size_t> reasons;
        // ---- every pass, its commands (all with --stress-full, else up to 24 spread over the pass):
        // replay, replay of the command before, previews of what it wrote, a texel of each
        for (uint32_t pi = 0; pi < g.passes.size(); ++pi) {
            const CapturePass& p = g.passes[pi];
            std::vector<rhi::Texture> shown;
            for (uint32_t snap : p.after)
                if (snap < capture->snapshots.size() && capture->snapshots[snap].texture) shown.push_back(capture->snapshots[snap].texture);
            if (p.culled || p.events.empty() || !replay) {
                if (!shown.empty()) previewFrame(app, renderer, s, preview, shown, st, static_cast<int>(pi));
                continue;
            }
            std::vector<uint32_t> events;
            for (uint32_t ei = 0; ei < p.events.size(); ++ei) {
                const CaptureEventKind k = p.events[ei].kind;
                const bool interesting = k == CaptureEventKind::Draw || k == CaptureEventKind::Dispatch || k == CaptureEventKind::Clear ||
                                         k == CaptureEventKind::Copy || k == CaptureEventKind::RenderPass || ei == 0 || ei + 1 == p.events.size();
                if (full || interesting) events.push_back(ei);
            }
            if (!full && events.size() > 24) {
                std::vector<uint32_t> spread;
                for (size_t k = 0; k < 24; ++k) spread.push_back(events[k * (events.size() - 1) / 23]);
                events = spread;
            }
            for (uint32_t ei : events) {
                const CaptureReplay& r = capture->replay(0, pi, ei, 0);
                ++st.replays;
                st.replayMs += r.milliseconds;
                st.worstReplayMs = std::max(st.worstReplayMs, r.milliseconds);
                if (!r.valid()) {
                    ++st.replayFailures;
                    ++reasons[r.error];
                    continue;
                }
                std::vector<rhi::Texture> textures = shown;
                for (const auto& [res, tex] : r.textures) textures.push_back(tex);
                if (ei > 0) {
                    const CaptureReplay& b = capture->replay(0, pi, ei - 1, 1);
                    for (const auto& [res, tex] : b.textures) textures.push_back(tex);
                }
                previewFrame(app, renderer, s, preview, textures, st, static_cast<int>(ei));
                for (const auto& [res, tex] : capture->lastReplay(0).textures) {
                    const auto info = device.debug().texture(tex);
                    float v[4];
                    if (info && info->desc.samples == 1 && capture->readTexel(tex, info->desc, info->desc.width / 2, info->desc.height / 2, 0, 0, v))
                        ++st.texels;
                }
            }
        }
        std::printf("  %zu replays (%zu could not run), %zu previews, %zu texels; replay %.1f ms on average, %.1f ms at worst\n", st.replays,
                    st.replayFailures, st.previews, st.texels, st.replays ? st.replayMs / static_cast<double>(st.replays) : 0.0, st.worstReplayMs);
        for (const auto& [why, n] : reasons) std::printf("    not replayed (%zu): %s\n", n, why.c_str());
        // ---- pixel history: a color target, the depth, an array (the cascades), a small mip chain
        if (replay)
            for (const char* name : {"Camera Color", "Camera Depth", "Shadow Cascades", "Bloom Mip 1"}) {
                uint32_t res = UINT32_MAX;
                for (uint32_t r = 0; r < g.resources.size(); ++r)
                    if (g.resources[r].name == name) res = r;
                if (res == UINT32_MAX) continue;
                const rhi::TextureDesc& d = g.resources[res].desc;
                const auto t0 = std::chrono::steady_clock::now();
                const std::vector<PixelHistoryEntry> h = capture->pixelHistory(0, res, d.width / 2, d.height / 2, std::max(d.layers, 1u) - 1);
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                st.historyMs += ms;
                ++st.histories;
                std::printf("  pixel history of %s: %zu steps in %.0f ms\n", name, h.size(), ms);
            }
        // ---- the view changes size while a replay is shown, then replays go on
        if (replay) (void)capture->replay(0, static_cast<uint32_t>(g.passes.size() - 1), UINT32_MAX, 0);
        renderer.ensureTarget(W / 2, H / 2);
        frames(4);
        for (uint32_t pi = 0; pi < g.passes.size() && replay; pi += 7) {
            if (g.passes[pi].culled) continue;
            const CaptureReplay& r = capture->replay(0, pi, UINT32_MAX, 0);
            std::vector<rhi::Texture> textures;
            for (const auto& [res, tex] : r.textures) textures.push_back(tex);
            previewFrame(app, renderer, s, preview, textures, st, 3);
        }
        renderer.ensureTarget(W, H);
        frames(2);
        // ---- the capture dropped while its replay is shown (the window forgets its views first)
        for (const auto& [res, tex] : capture->lastReplay(0).textures) preview.forget(tex);
        for (const auto& [res, tex] : capture->lastReplay(1).textures) preview.forget(tex);
        for (const CaptureSnapshot& sn : capture->snapshots)
            if (sn.texture) preview.forget(sn.texture);
        capture.reset();
        frames(3);
    }
    // ---- captures in a row (100 with --stress-full), every other one of every graph of a frame of two views
    auto second = [&](rhi::CommandList& cmd, uint32_t frameIndex) {
        renderer.setLabel("Game view");
        renderer.render(cmd, frameIndex, s.view, s.items);
        renderer.setLabel("Scene view");
    };
    const int rounds = full ? 100 : 20;
    for (int i = 0; i < rounds; ++i) {
        auto c = captureFrame(app, renderer, s, i % 2 ? "" : "Scene view", i % 2 ? second : std::function<void(rhi::CommandList&, uint32_t)>{});
        CHECK(c != nullptr);
        if (!c) continue;
        ++st.captures;
        if (!c->graphs.empty() && replay && i % 5 == 0) {
            const uint32_t gi = static_cast<uint32_t>(c->graphs.size() - 1);
            const CaptureReplay& r = c->replay(gi, static_cast<uint32_t>(c->graphs[gi].passes.size() - 1), UINT32_MAX, 0);
            std::vector<rhi::Texture> textures;
            for (const auto& [res, tex] : r.textures) textures.push_back(tex);
            previewFrame(app, renderer, s, preview, textures, st, i);
            for (rhi::Texture t : textures) preview.forget(t);
        }
    }
    // ---- a capture cancelled while it waits, one cancelled in the middle of its frame
    {
        FrameCapture::Settings settings;
        auto c = std::make_shared<FrameCapture>(device, settings);
        frameCaptureHub().request(c);
        frameCaptureHub().cancel(c);
        frames(2);
        CHECK(!c->complete());
        auto d = std::make_shared<FrameCapture>(device, settings);
        frameCaptureHub().request(d);
        app.pollEvents({});
        app.beginUi();
        app.endFrame([&](rhi::CommandList& cmd, uint32_t frameIndex) {
            renderer.render(cmd, frameIndex, s.view, s.items);
            frameCaptureHub().cancel(d);
            second(cmd, frameIndex);
        });
        frames(3);
        d.reset();
        frames(2);
    }
    // ---- over the memory limit: snapshots skipped with a reason, replays still safe
    {
        FrameCapture::Settings settings;
        settings.filter = "Scene view";
        settings.memoryLimit = 8ull << 20;
        auto c = std::make_shared<FrameCapture>(device, settings);
        frameCaptureHub().request(c);
        frames(3);
        frameCaptureHub().update(device, device.frameNumber());
        CHECK(c->complete());
        size_t skipped = 0;
        for (const CaptureSnapshot& sn : c->snapshots) skipped += !sn.skipped.empty();
        CHECK(skipped > 0);
        size_t blocked = 0;
        if (c->complete() && !c->graphs.empty() && replay) {
            const CaptureGraph& g = c->graphs[0];
            for (uint32_t pi = 0; pi < g.passes.size(); ++pi) {
                if (g.passes[pi].culled) continue;
                const CaptureReplay& r = c->replay(0, pi, UINT32_MAX, 0);
                blocked += !r.valid();
                std::vector<rhi::Texture> textures;
                for (const auto& [res, tex] : r.textures) textures.push_back(tex);
                previewFrame(app, renderer, s, preview, textures, st, static_cast<int>(pi));
            }
            for (const auto& [res, tex] : c->lastReplay(0).textures) preview.forget(tex);
        }
        std::printf("  memory limit 8 MB: %zu of %zu snapshots skipped, %zu passes could not replay\n", skipped, c->snapshots.size(), blocked);
    }
    // ---- no buffer copied at all (buffer limit 1 byte): passes whose buffers have no known content
    // either refuse to replay (indices, vertices, indirect arguments) or replay with zeros when asked
    {
        FrameCapture::Settings settings;
        settings.filter = "Scene view";
        settings.bufferLimit = 1;
        auto c = std::make_shared<FrameCapture>(device, settings);
        frameCaptureHub().request(c);
        frames(3);
        frameCaptureHub().update(device, device.frameNumber());
        CHECK(c->complete());
        size_t blocked = 0, overridable = 0, anyway = 0;
        if (c->complete() && !c->graphs.empty() && replay) {
            c->onRelease = [&](rhi::Texture t) { preview.forget(t); };
            const CaptureGraph& g = c->graphs[0];
            for (uint32_t pi = 0; pi < g.passes.size(); ++pi) {
                if (g.passes[pi].culled) continue;
                const CaptureReplay& r = c->replay(0, pi, UINT32_MAX, 0);
                if (!r.valid()) {
                    ++blocked;
                    if (!r.overridable) continue;
                    ++overridable;
                    ReplayOptions anywayOptions;
                    anywayOptions.allowUnknownContent = true;
                    if (!c->replay(0, pi, UINT32_MAX, 0, anywayOptions).valid()) continue;
                    ++anyway;
                }
                std::vector<rhi::Texture> textures;
                for (const auto& [res, tex] : c->lastReplay(0).textures) textures.push_back(tex);
                previewFrame(app, renderer, s, preview, textures, st, static_cast<int>(pi));
            }
        }
        std::printf("  buffer limit 1 B: %zu passes did not replay (%zu could with zeros, %zu did)\n", blocked, overridable, anyway);
        CHECK(anyway == overridable);
    }
    preview.shutdown();
    frames(4);
    device.waitIdle();
    device.flushDeferred();
    const size_t texturesAfter = device.debug().count(rhi::ObjectType::Texture);
    const size_t buffersAfter = device.debug().count(rhi::ObjectType::Buffer);
    const size_t viewsAfter = device.debug().count(rhi::ObjectType::TextureView);
    std::printf("  %zu captures; RHI objects: textures %zu -> %zu, buffers %zu -> %zu, views %zu -> %zu; API errors in the stress test: %d\n",
                st.captures, texturesBefore, texturesAfter, buffersBefore, buffersAfter, viewsBefore, viewsAfter, g_apiErrors - errorsBefore);
    CHECK(texturesAfter <= texturesBefore);
    CHECK(buffersAfter <= buffersBefore);
    CHECK(viewsAfter <= viewsBefore);
    CHECK(g_apiErrors == errorsBefore);
}
