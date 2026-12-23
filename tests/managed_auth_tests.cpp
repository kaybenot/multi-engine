// Accounts end to end, with .NET: the C# package me.auth behind the netcode (me.scripting.dotnet's
// ManagedAuth.cpp). A play session of two test clients signs both in with dev accounts, the server
// knows who is who, and a ban through the admin path kicks the player with the code "banned".
//
//   managed_auth_tests            (build.bat test runs it after the C# build: bin/managed must exist)
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

#include "me/core/Log.h"
#include "me/replication/ServerAdmin.h"
#include "me/runtime/PlaySession.h"
#include "me/runtime/ProjectSettings.h"
#include "me/scripting/ManagedModule.h"
#include "me/testing/Check.h"

using namespace me;
namespace fs = std::filesystem;

int main() {
    setLogLevel(LogLevel::Warn);
    const fs::path managed = ME_MANAGED_DIR;
    const fs::path project = fs::temp_directory_path() / "me_managed_auth_test";
    fs::remove_all(project);
    fs::create_directories(project);

    std::string error;
    auto module = ManagedModule::load(managed, project / "Library" / "Managed", &error, {managed / "MultiEngine.Auth.dll"});
    if (!module) {
        std::printf("cannot load C#: %s\n", error.c_str());
        return 1;
    }
    ProjectSettings settings;
    settings.section("Auth") = nlohmann::json::parse(R"({"editor": {"providers": ["dev"]}, "dev": {"accounts": ["Ala", "Ola"]}})");
    module->configure("editor", project, "Auth Test", settings, {"me.auth", "me.netcode", "me.scripting.dotnet"}, nlohmann::json::object());

    PlaySettings ps;
    ps.clientCount = 2;
    PlaySession session(*module, ps);
    CHECK(session.start());
    CHECK(session.server().authenticator() != nullptr);
    auto run = [&](int frames) {
        for (int i = 0; i < frames; ++i) session.update(1.0f / 60.0f);
    };
    // Verification runs on worker threads: give it real time too.
    for (int i = 0; i < 200 && (session.server().clients().size() < 2 || !session.client(1).connected()); ++i) {
        run(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(session.server().clients().size() == 2);
    CHECK(session.client(0).connected() && session.client(1).connected());
    CHECK(session.client(0).account().accountId == "dev:1" && session.client(0).account().displayName == "Ala");
    CHECK(session.client(1).account().accountId == "dev:2" && session.client(1).account().displayName == "Ola");
    const ClientId first = session.client(0).id();
    const PlayerAccount* account = session.server().accountOf(first);
    CHECK(account && account->accountId == "dev:1" && account->provider == "dev");

    // The admin path: who plays as whom, then a ban (kept in Saved/Auth/bans.json of the project).
    const nlohmann::json sessions = runAdminCommand(session.server(), {{"command", "sessions"}});
    CHECK(sessions.value("ok", false) && sessions["sessions"].size() == 2);
    const nlohmann::json ban = runAdminCommand(session.server(), {{"command", "ban"}, {"player", first}, {"reason", "testing bans"}, {"duration", "1h"}});
    CHECK(ban.value("ok", false) && ban["ban"].value("accountId", std::string()) == "dev:1");
    run(30);
    CHECK(session.client(0).closed() && session.client(0).rejectCode() == reject::kBanned);
    CHECK(session.client(0).closeReason().find("testing bans") != std::string::npos);
    CHECK(session.server().clients().size() == 1);
    const nlohmann::json bans = runAdminCommand(session.server(), {{"command", "bans"}});
    CHECK(bans.value("ok", false) && bans["bans"].size() == 1);

    // A new test client is dev:3 (not banned) and joins.
    session.addClient();
    for (int i = 0; i < 200 && !session.client(2).connected(); ++i) {
        run(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(session.client(2).connected() && session.client(2).account().accountId == "dev:3");

    CHECK(runAdminCommand(session.server(), {{"command", "unban"}, {"account", "dev:1"}}).value("ok", false));
    session.stop();

    // Play again in the same editor: the clients do not bring the last server's session tickets
    // (this server has another key) and the lifted ban lets the first one back in.
    {
        PlaySession again(*module, ps);
        CHECK(again.start());
        for (int i = 0; i < 200 && (again.server().clients().size() < 2 || !again.client(1).connected()); ++i) {
            again.update(1.0f / 60.0f);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(again.client(0).connected() && again.client(0).account().provider == "dev");
        CHECK(again.client(1).connected() && again.client(1).account().provider == "dev");
        // another person on the first client's screen (C#: LocalPlayers) signs in with an account of their own
        std::string joinError;
        CHECK(again.addLocalPlayer(again.client(0), LocalPlayer::kNoGamepad, false, &joinError) == 1);
        for (int i = 0; i < 200 && (again.clientCount() < 3 || !again.client(2).connected()); ++i) {
            again.update(1.0f / 60.0f);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(again.clientCount() == 3 && again.screenOf(2) == 0);
        if (again.clientCount() == 3) {
            CHECK(again.client(2).connected() && again.client(2).account().provider == "dev");
            CHECK(again.client(2).account().accountId != again.client(0).account().accountId);
            CHECK(again.client(2).account().accountId != again.client(1).account().accountId);
        }
        again.stop();
    }
    module.reset();
    std::error_code ec;
    fs::remove_all(project, ec);
    std::printf("managed auth: %d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
