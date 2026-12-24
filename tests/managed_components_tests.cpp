// The C# mirrors of the engine's components have the layout of the C++ ones: every package that runs in a game is switched
// on and its C# types are registered next to its native components, as when a game starts.
//
//   managed_components_tests      (after the C# build: bin/managed must exist)
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "me/core/Log.h"
#include "me/packages/Package.h"
#include "me/runtime/ProjectSettings.h"
#include "me/scripting/ManagedModule.h"
#include "me/testing/Check.h"
#include "me/world/Builtins.h"

using namespace me;
namespace fs = std::filesystem;

int main() {
    setLogLevel(LogLevel::Warn);
    const fs::path managed = ME_MANAGED_DIR;
    const fs::path project = fs::temp_directory_path() / "me_managed_components_test";
    fs::remove_all(project);
    fs::create_directories(project);
    {
        PackageCatalog& catalog = PackageCatalog::instance();
        catalog.scanEngine(ME_PACKAGES_DIR, native::executableDirectory());
        ProjectSettings settings;
        for (const PackageManifest& p : catalog.packages()) settings.packages.enabled[p.id] = true;
        PackageSet packages;
        std::vector<std::string> warnings;
        packages.load(settings, kContextServer | kContextClient, &warnings);
        for (const std::string& w : warnings) std::printf("  %s\n", w.c_str());

        std::vector<fs::path> assemblies = ManagedModule::packageAssemblies(packages, managed, kContextServer | kContextClient);
        CHECK(assemblies.size() >= 15);
        const size_t packageCount = assemblies.size();
        const fs::path game = managed.parent_path() / "tests" / "Engine.Managed.Tests.dll";  // Test.Priority, as a game would have it
        CHECK(fs::exists(game));
        assemblies.push_back(game);
        std::string error;
        auto module = ManagedModule::load(managed, project / "Library" / "Managed", &error, assemblies);
        if (!module) {
            std::printf("cannot load C#: %s\n", error.c_str());
            return 1;
        }
        ComponentRegistry components;
        RpcRegistry rpcs;
        registerBuiltins(components);
        packages.registerComponents(components);
        CHECK(module->registerTypes(components, rpcs));  // (a mirror of another size: false, and a line that names it)
        const ComponentDesc* probe = components.findRegistered("Test.Priority");  // [Component(NetPriority = 4)]
        CHECK(probe && probe->netPriority == 4.0f);
        const ComponentDesc* transform = components.findRegistered(kTransformName);
        CHECK(transform && transform->netPriority == 1.0f);
        std::printf("%zu packages with C#, %zu components\n", packageCount, components.count());
    }
    std::error_code ec;
    fs::remove_all(project, ec);
    std::printf("managed components: %d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
