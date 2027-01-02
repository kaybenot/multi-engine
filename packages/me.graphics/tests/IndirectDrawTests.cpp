// Draws whose arguments are in a buffer, one after another: what a call draws does not depend on the calls before it.
// Uploads beside frames that are held back (AppWindow::holdSubmits).
//
//   indirect_draw_tests [--gpu] [--validation] [--rhi=...] [--tier=compat]
//
// Needs a GPU: without one it passes, with --gpu a missing one is a failure (ME_TEST_SKIP_GPU=1 skips it). Mesa's lavapipe
// keeps the count of a draw with a count for the ones after it (VulkanContext::fillCaps works around it): particles were
// not drawn after culled objects of which none was left.
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "me/core/Log.h"
#include "me/render/AppWindow.h"
#include "me/rhi/Rhi.h"
#include "me/testing/Check.h"

using namespace me;

namespace {

int g_apiErrors = 0;
void sink(LogLevel level, std::string_view message) {
    if (level < LogLevel::Error) return;
    ++g_apiErrors;
    std::printf("  log: %.*s\n", static_cast<int>(message.size()), message.data());
}

// Argument records as the GPU reads them.
struct Arguments {
    uint32_t draw[2][4] = {{3, 0, 0, 0}, {3, 1, 0, 0}};                 // nothing, then a triangle over everything
    uint32_t indexed[2][5] = {{3, 0, 0, 0, 0}, {3, 1, 0, 0, 0}};        // the same with indices
    uint32_t counts[2] = {0, 1};
    uint32_t indices[3] = {0, 1, 2};
};
constexpr uint64_t kDraw = offsetof(Arguments, draw), kIndexed = offsetof(Arguments, indexed), kCounts = offsetof(Arguments, counts),
                   kIndices = offsetof(Arguments, indices);

// Draws into one pixel each, side by side; the depth of a pixel says whether something was drawn there.
void testDraws(rhi::Device& device, const std::string& shaderDirectory) {
    constexpr uint32_t kPixels = 8;
    constexpr rhi::Format kFormat = rhi::Format::D32Float;
    std::ifstream file(shaderDirectory + "/display.vsDisplay" + rhi::shaderFileSuffix(device.caps()), std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    std::vector<uint32_t> words(bytes.size() / 4);
    std::memcpy(words.data(), bytes.data(), words.size() * 4);
    CHECK(!words.empty());
    if (words.empty()) return;
    const rhi::ShaderModule shader = device.createShader({words, {}}, "vsDisplay");  // a triangle over the whole viewport, at depth 0
    const rhi::PipelineLayout layout = device.createPipelineLayout({});
    rhi::GraphicsPipelineDesc pd;
    pd.vertex = shader;
    pd.vertexEntry = "vsDisplay";
    pd.layout = layout;
    pd.depthTest = pd.depthWrite = true;
    pd.depthCompare = rhi::CompareOp::Always;
    pd.depthFormat = kFormat;
    pd.name = "Indirect draw test";
    const rhi::Pipeline pipeline = device.createGraphicsPipeline(pd);

    const rhi::Buffer arguments = device.createBuffer({sizeof(Arguments), rhi::buffer_usage::Indirect | rhi::buffer_usage::Index, rhi::Memory::Upload, "arguments"});
    const rhi::Buffer read = device.createBuffer({kPixels * sizeof(float), rhi::buffer_usage::TransferDst, rhi::Memory::Readback, "depth"});
    rhi::TextureDesc td;
    td.width = kPixels;
    td.height = 1;
    td.format = kFormat;
    td.usage = rhi::texture_usage::DepthStencilAttachment | rhi::texture_usage::TransferSrc;
    const rhi::Texture depth = device.createTexture(td);
    const rhi::TextureView view = device.createView(depth, {});
    CHECK(pipeline && arguments && read && depth && view);
    if (!pipeline || !arguments || !read || !depth || !view) return;
    const Arguments values;
    std::memcpy(device.mapped(arguments), &values, sizeof(values));
    device.flush(arguments, 0, sizeof(values));

    const bool counts = device.caps().drawIndirectCount;
    device.immediate([&](rhi::CommandList& cmd) {
        rhi::imageBarrier(cmd, depth, rhi::aspect::Depth, rhi::Layout::Undefined, rhi::Layout::DepthStencilAttachment, rhi::stage::TopOfPipe, 0,
                          rhi::stage::EarlyFragmentTests | rhi::stage::LateFragmentTests, rhi::access::DepthStencilAttachmentWrite);
        rhi::RenderingInfo info;
        info.width = kPixels;
        info.height = 1;
        info.hasDepth = true;
        info.depth.view = view;
        info.depth.load = rhi::LoadOp::Clear;
        info.depth.clearDepth = 1.0f;
        info.depthFormat = kFormat;
        cmd.beginRendering(info);
        cmd.bindPipeline(rhi::BindPoint::Graphics, pipeline);
        cmd.setViewport({0, 0, static_cast<float>(kPixels), 1, 0, 1});
        cmd.bindIndexBuffer(arguments, kIndices, rhi::IndexType::Uint32);
        auto at = [&](uint32_t pixel) { cmd.setScissor({static_cast<int32_t>(pixel), 0, 1, 1}); };
        auto counted = [&](uint32_t count) {  // both records, of which counts[count] are drawn: neither draws anything
            if (counts) cmd.drawIndexedIndirectCount(arguments, kIndexed, arguments, kCounts + count * 4, 2, 20);
        };
        at(0);
        cmd.drawIndirect(arguments, kDraw + 16, 1, 16);
        at(1);
        cmd.drawIndirect(arguments, kDraw, 1, 16);  // no instances
        at(2);
        counted(0);
        at(3);
        cmd.drawIndirect(arguments, kDraw + 16, 1, 16);
        at(4);
        cmd.drawIndexedIndirect(arguments, kIndexed + 20, 1, 20);
        at(5);
        counted(1);
        at(6);
        cmd.drawIndirect(arguments, kDraw, 2, 16);
        at(7);
        cmd.drawIndexedIndirect(arguments, kIndexed, 2, 20);
        cmd.endRendering();
        rhi::imageBarrier(cmd, depth, rhi::aspect::Depth, rhi::Layout::DepthStencilAttachment, rhi::Layout::TransferSrc,
                          rhi::stage::EarlyFragmentTests | rhi::stage::LateFragmentTests, rhi::access::DepthStencilAttachmentWrite, rhi::stage::Copy,
                          rhi::access::TransferRead);
        rhi::BufferTextureCopy copy;
        copy.texture.aspect = rhi::aspect::Depth;
        copy.texture.width = kPixels;
        copy.texture.height = 1;
        cmd.copyTextureToBuffer(depth, rhi::Layout::TransferSrc, read, std::span<const rhi::BufferTextureCopy>(&copy, 1));
    });
    device.invalidate(read, 0, kPixels * sizeof(float));
    float pixels[kPixels] = {};
    std::memcpy(pixels, device.mapped(read), sizeof(pixels));
    std::printf("  counts in a buffer: %s; drawn:", counts ? "yes" : "no");
    for (const float p : pixels) std::printf(" %d", p < 0.5f ? 1 : 0);
    std::printf("\n");
    CHECK(pixels[0] < 0.5f && pixels[1] > 0.5f && pixels[2] > 0.5f && pixels[5] > 0.5f);
    CHECK(pixels[3] < 0.5f);  // after a count of 0
    CHECK(pixels[4] < 0.5f);
    CHECK(pixels[6] < 0.5f);  // the second record, after a count of 1
    CHECK(pixels[7] < 0.5f);

    device.destroyView(view);
    device.destroyTexture(depth);
    device.destroyBuffer(read);
    device.destroyBuffer(arguments);
    device.destroyPipeline(pipeline);
    device.destroyPipelineLayout(layout);
    device.destroyShader(shader);
}

// Uploads beside held frames (AppWindow::holdSubmits): they go to the GPU with the next frame, in their order, and whoever
// waits for one or needs its result at once gets it.
void testHeldUploads(render::AppWindow& app) {
    rhi::Device& device = app.device();
    constexpr rhi::BufferUsage kFrom = rhi::buffer_usage::TransferSrc, kTo = rhi::buffer_usage::TransferDst;
    const rhi::Buffer first = device.createBuffer({4, kFrom, rhi::Memory::Upload, "one"}), second = device.createBuffer({4, kFrom, rhi::Memory::Upload, "two"}),
                      at = device.createBuffer({4, kFrom | kTo, rhi::Memory::GpuOnly, "copied to"}),
                      back = device.createBuffer({4, kTo, rhi::Memory::Readback, "read back"});
    const auto put = [&](rhi::Buffer b, uint32_t v) {
        std::memcpy(device.mapped(b), &v, 4);
        device.flush(b, 0, 4);
    };
    const auto copy = [&](rhi::Buffer from, rhi::Buffer to) {
        return [from, to](rhi::CommandList& cmd) {
            const rhi::BufferCopy all{0, 0, 4};
            cmd.copyBuffer(from, to, std::span<const rhi::BufferCopy>(&all, 1));
            const rhi::MemoryBarrier seen{rhi::stage::AllTransfer, rhi::access::TransferWrite, rhi::stage::AllTransfer | rhi::stage::Host,
                                          rhi::access::TransferRead | rhi::access::TransferWrite | rhi::access::HostRead};
            cmd.barrier(seen);
        };
    };
    const auto read = [&] {
        uint32_t v = 0;
        device.invalidate(back, 0, 4);
        std::memcpy(&v, device.mapped(back), 4);
        return v;
    };
    const auto frame = [&] {
        app.pollEvents({});
        app.beginUi();
        app.endFrame({});
    };
    put(first, 1);
    put(second, 2);
    const bool holds = app.holdSubmits(true);
    for (int i = 0; i < 4; ++i) frame();

    device.immediate(copy(second, back));
    // held: not sent before the frame is, whatever the GPU has time for; with it, in the order they came
    const uint64_t a = device.submitAsync(copy(second, at)), b = device.submitAsync(copy(first, at)), c = device.submitAsync(copy(at, back));
    if (holds) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(!device.finished(a) && !device.finished(b) && !device.finished(c) && read() == 2);
    }
    frame();
    device.wait(c);
    CHECK(device.finished(a) && device.finished(b) && device.finished(c) && read() == 1);

    // without a frame: waiting for one sends it, and a list that runs at once finds what was uploaded before it
    device.wait(device.submitAsync(copy(second, back)));
    CHECK(read() == 2);
    device.submitAsync(copy(first, at));
    device.immediate(copy(at, back));
    CHECK(read() == 1);
    // more than a few without any frame (a minimized window), then everything done
    uint64_t last = 0;
    for (int i = 0; i < 200; ++i) last = device.submitAsync(copy(i % 2 ? second : first, back));
    device.waitIdle();
    CHECK(device.finished(last) && read() == 2);
    // not held: it runs by itself
    app.holdSubmits(false);
    const uint64_t alone = device.submitAsync(copy(first, back));
    for (int i = 0; i < 2000 && !device.finished(alone); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(device.finished(alone) && read() == 1);
    for (const rhi::Buffer x : {first, second, at, back}) device.destroyBuffer(x);
}

// Held frames that wait for the present before them too (AppWindow::holdPresents): every way, switched between frames and
// with swapchains made again meanwhile, and no wait that runs out of time.
void testHeldPresents(render::AppWindow& app) {
    using Hold = render::WindowBackend::PresentHold;
    const auto frame = [&] {
        app.pollEvents({});
        app.beginUi();
        app.endFrame({});
    };
    if (!app.holdSubmits(true)) return;
    const std::pair<Hold, const char*> ways[] = {{Hold::Shown, "shown"}, {Hold::Released, "released"}, {Hold::Pause, "a pause"}, {Hold::None, "none"}};
    for (const auto& [how, name] : ways) {
        const bool can = app.holdPresents({how});
        for (int i = 0; i < 4; ++i) frame();
        double longest = 0;
        for (int i = 0; i < 12; ++i) {
            frame();
            longest = std::max(longest, app.held().ms);
        }
        std::printf("  the present before: %s%s, at most %.2f ms\n", name, can ? "" : " (not with this driver)", longest);
        if (how == Hold::Pause) CHECK(longest >= 1.0);
        app.setVsync(true);
        for (int i = 0; i < 3; ++i) frame();
        app.setVsync(false);
        for (int i = 0; i < 3; ++i) frame();
    }
    // in parts: the first of them before the wait, or none waits (the picture is checked by upscaling_tests' frame in parts)
    for (const Hold how : {Hold::Pause, Hold::None}) {
        app.holdPresents({how, 4, 300});
        for (int i = 0; i < 6; ++i) frame();
        if (how == Hold::Pause) CHECK(app.held().ms >= 0.3);
    }
    // and the window closes right after such a frame, as a game does: its present's fence outlives the swapchain
    if (app.holdPresents({Hold::Released}))
        for (int i = 0; i < 4; ++i) frame();
}

}  // namespace

int main(int argc, char** argv) {
    render::AppWindowSettings ws;
    bool must = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--gpu") must = true;
        else if (arg == "--validation") ws.context.validation = true;
        else if (std::string flagError; render::parseGraphicsFlag(argv[i], ws.context, &flagError) && !flagError.empty())
            std::printf("%s\n", flagError.c_str());
    }
    const char* skip = std::getenv("ME_TEST_SKIP_GPU");
    if (!must && skip && *skip && *skip != '0') {
        std::printf("indirect_draw_tests: skipped (ME_TEST_SKIP_GPU)\n");
        return 0;
    }
    setLogSink(sink);
    ws.title = "indirect_draw_tests";
    ws.width = 320;
    ws.height = 200;
    ws.context.vsync = false;
    ws.shaderDirectory = ME_SHADER_DIR;
    ws.errorDialogs = false;
    render::AppWindow app;
    std::string error;
    if (!app.init(ws, &error)) {
        std::printf("  no GPU test: %s\n", error.c_str());
        return must ? 1 : 0;
    }
    g_apiErrors = 0;
    std::printf("indirect draws on %s\n", app.device().caps().adapterName.c_str());
    testDraws(app.device(), ws.shaderDirectory);
    testHeldUploads(app);
    testHeldPresents(app);
    app.device().waitIdle();
    app.shutdown();
    CHECK(g_apiErrors == 0);
    setLogSink(nullptr);
    return me::testing::report("indirect_draw_tests");
}
