// The window as a player sets it (AppWindow::setWindowMode): what fits on a display, and frames that go on after every change.
// The second part needs a GPU and a desktop: without them it passes, with --gpu a missing one is a failure
// (ME_TEST_SKIP_GPU=1 skips it).
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "me/core/Log.h"
#include "me/render/AppWindow.h"
#include "me/testing/Check.h"

using namespace me;

namespace {

int g_errors = 0;
void sink(LogLevel level, std::string_view message) {
    if (level < LogLevel::Error) return;
    ++g_errors;
    std::printf("  log: %.*s\n", static_cast<int>(message.size()), message.data());
}

void testFit() {
    const auto is = [](render::WindowSize s, int w, int h) { return s.width == w && s.height == h; };
    // a display of 2560x1440 whose task bar and window frame leave 2544x1361
    CHECK(is(render::fitWindow(1600, 900, 2544, 1361), 1600, 900));
    CHECK(is(render::fitWindow(2544, 1361, 2544, 1361), 2544, 1361));
    CHECK(is(render::fitWindow(2560, 1440, 2544, 1361), 2419, 1361));  // the display's size: the same proportions
    CHECK(is(render::fitWindow(1920, 1440, 2544, 1361), 1814, 1361));  // only too high
    CHECK(is(render::fitWindow(3840, 1000, 2544, 1361), 2544, 662));   // only too wide
    CHECK(is(render::fitWindow(1600, 900, 0, 0), 1600, 900));          // a display that does not say
    for (int w = 320; w < 4000; w += 37) {
        const render::WindowSize s = render::fitWindow(w, 2000, 1901, 997);
        CHECK(s.width > 0 && s.width <= 1901 && s.height > 0 && s.height <= 997);
    }
}

void testModes(render::AppWindow& app) {
    const auto frames = [&] {
        const uint64_t before = app.device().frameNumber();
        for (int i = 0; i < 6; ++i) {
            app.pollEvents({});
            app.beginUi();
            app.endFrame({});
        }
        CHECK(app.device().frameNumber() > before);
    };
    app.show(false);
    frames();
    const std::vector<render::DisplayResolution> all = app.displayResolutions();
    if (all.empty()) return;
    int w = 0, h = 0;
    using Mode = render::WindowMode;
    for (const Mode mode : {Mode::Borderless, Mode::Windowed, Mode::Fullscreen, Mode::Borderless, Mode::Windowed}) {
        if (std::string why; !app.setWindowMode(mode, all[0].width, all[0].height, &why)) {
            std::printf("  %s: not here (%s)\n", render::windowModeName(mode), why.c_str());
            continue;
        }
        frames();
        app.sizeInPixels(w, h);
        std::printf("  %s: %dx%d on a display of %dx%d\n", render::windowModeName(mode), w, h, all[0].width, all[0].height);
        CHECK(app.windowMode() == mode);
        CHECK(w <= all[0].width && h <= all[0].height);
    }
    CHECK(app.setWindowMode(Mode::Windowed, 320, 200));
    frames();
    app.sizeInPixels(w, h);
    CHECK(w == 320 && h == 200);
}

}  // namespace

int main(int argc, char** argv) {
    testFit();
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
        std::printf("window_tests: no window (ME_TEST_SKIP_GPU)\n");
        return me::testing::report("window_tests");
    }
    ws.title = "window_tests";
    ws.width = 320;
    ws.height = 200;
    ws.context.vsync = false;
    ws.shaderDirectory = ME_SHADER_DIR;
    ws.errorDialogs = false;
    render::AppWindow app;
    std::string error;
    if (!app.init(ws, &error)) {
        std::printf("  no GPU test: %s\n", error.c_str());
        CHECK(!must);
        return me::testing::report("window_tests");
    }
    setLogSink(sink);
    testModes(app);
    app.device().waitIdle();
    app.shutdown();
    CHECK(g_errors == 0);
    setLogSink(nullptr);
    return me::testing::report("window_tests");
}
