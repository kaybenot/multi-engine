// Loading screens from C# (docs/design/loading-screens.md): a small C# game (managed/Engine.Managed.LoadingTestGame)
// played by a server and a client in this process, over a network with loss and delay.
//
//   managed_loading_tests      (after the C# build: bin/managed and bin/tests must exist)
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "me/core/Log.h"
#include "me/packages/Package.h"
#include "me/runtime/LoadingScreen.h"
#include "me/runtime/PlaySession.h"
#include "me/scripting/ManagedModule.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"

using namespace me;
namespace fs = std::filesystem;

namespace {
struct Probe {  // LoadingProbe of the C# game
    int32_t order = 0, state = 0, behind = 0, loaded = 0, ticks = 0;
};

double var(const LoadingScreen& screen, const char* name) {
    const auto it = screen.vars().find(name);
    return it == screen.vars().end() ? -1.0 : it->second.number;
}
}  // namespace

int main() {
    setLogLevel(LogLevel::Warn);
    const fs::path managed = ME_MANAGED_DIR;
    const fs::path project = fs::temp_directory_path() / "me_managed_loading_test";
    fs::remove_all(project);
    fs::create_directories(project);
    const fs::path game = managed.parent_path() / "tests" / "Engine.Managed.LoadingTestGame.dll";
    CHECK(fs::exists(game));
    std::string error;
    auto module = ManagedModule::load(managed, project / "Library" / "Managed", &error, {game});
    if (!module) {
        std::printf("cannot load C#: %s\n", error.c_str());
        return 1;
    }
    {
        PlaySettings settings;
        settings.gameType = GameType::Singleplayer;
        settings.network = {.latencyMs = 40, .jitterMs = 15, .lossPercent = 5};
        settings.maps = {PlayMap::fromScene("Town", R"({"entities": []})")};
        PlaySession session(*module, settings);
        CHECK(session.start());
        LoadingScreen& screen = session.loadingScreen(0);
        auto frame = [&] {
            session.update(1.0f / 60.0f);
            screen.present();
            for (const LoadingStage stage : {LoadingStage::Models, LoadingStage::Shaders}) screen.stage(stage, 1.0f);
            screen.viewWaits(0);
            screen.drawn();
        };
        auto until = [&](auto&& done, int frames = 600) {
            for (int i = 0; i < frames && !done(); ++i) frame();
            return done();
        };

        // the client's own: covered before the work, gone after it, also when the work throws; the events of both screens and
        // of the start
        CHECK(until([&] { return var(screen, "done") == 1.0; }));
        CHECK(var(screen, "covered") == 1.0 && var(screen, "gone") == 1.0 && var(screen, "threw") == 1.0);
        CHECK(var(screen, "progress_seen") > 0.4);
        CHECK(screen.vars().count("tip") && screen.vars().at("tip").text == "A tip");
        until([&] { return !screen.shown(); });
        frame();
        CHECK(var(screen, "shown") >= 2.0 && var(screen, "shown") == var(screen, "hidden"));

        // the server's: the player is moved behind the screen
        MapInstance* town = session.server().instanceOf(session.client(0).id());
        CHECK(town != nullptr);
        if (!town) return 1;
        const EntityId player = town->viewerOf(session.client(0).id());
        const ComponentId id = session.components().idOf("Test.Loading");
        CHECK(id != kInvalidComponent && session.components().get(id).size == sizeof(Probe));
        auto probe = [&] { return static_cast<Probe*>(town->world().get(id, player)); };
        CHECK(probe() && probe()->loaded == 1);
        for (const int order : {1, 2}) {
            town->world().get<Transform>(player)->position = {1, 0, 1};
            until([] { return false; }, 60);
            probe()->state = 0;
            probe()->order = order;
            CHECK(until([&] { return probe()->state == 1; }));
            CHECK(screen.covers() && screen.step() == "@test.travel" && probe()->behind == 1);
            bool seen = false;  // the place before the move, without the screen
            CHECK(until([&] {
                const Transform* t = session.client(0).world().get<Transform>(player);
                seen = seen || (!screen.covers() && t && std::abs(t->position.x - 50.0) > 0.1);
                return probe()->state == 2 && !screen.shown();
            }));
            CHECK(!seen);
            CHECK(var(screen, "spawned") >= 1.0 && var(screen, "changed") >= 1.0);  // told of the player and of its moves
            CHECK(probe()->ticks == 9);  // the first of ten pieces runs in the tick that starts the work
            CHECK(!town->holdsLoading());
        }

        // The code is reloaded while the server holds a screen: nobody is left to end it, so it ends.
        probe()->order = 1;
        CHECK(until([&] { return screen.covers(); }));
        CHECK(module->reload(false));
        CHECK(until([&] { return !screen.shown() && !town->holdsLoading(); }));
        // the new systems are told of changes as the old ones were (they count from 0)
        town->world().get<Transform>(player)->position = {7, 0, 7};
        CHECK(until([&] { return var(screen, "changed") == 1.0; }));
        session.stop();
    }
    module.reset();
    std::error_code ec;
    fs::remove_all(project, ec);
    std::printf("managed loading screens: %d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
