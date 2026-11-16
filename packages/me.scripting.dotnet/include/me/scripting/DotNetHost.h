#pragma once
#include <filesystem>
#include <string>

namespace me {

// Hosts the .NET runtime inside the engine process via hostfxr (the official native hosting
// API). Needs only the .NET runtime installed at *run* time — no SDK headers or libraries at
// build time: hostfxr is located and loaded dynamically.
//
// Lookup order for the runtime: DOTNET_ROOT env var, then the default install locations.
class DotNetHost {
public:
    DotNetHost() = default;
    ~DotNetHost();
    DotNetHost(const DotNetHost&) = delete;
    DotNetHost& operator=(const DotNetHost&) = delete;

    // `runtimeConfig` is the <Assembly>.runtimeconfig.json produced next to the managed DLL.
    bool initialize(const std::filesystem::path& runtimeConfig, std::string* error);

    // Returns a native-callable pointer to a static C# method marked [UnmanagedCallersOnly].
    // typeName is assembly-qualified, e.g. "MultiEngine.Interop.Bootstrap, Engine.Managed".
    void* getFunction(const std::filesystem::path& assembly, const std::string& typeName, const std::string& method,
                      std::string* error);

    bool initialized() const { return loadAssemblyAndGetFunctionPointer_ != nullptr; }

private:
    void* library_ = nullptr;
    void* closeFn_ = nullptr;
    void* hostContext_ = nullptr;
    void* loadAssemblyAndGetFunctionPointer_ = nullptr;
};

// Finds hostfxr: first the runtime a game build carries (<program folder>/dotnet, see
// bundledDotnetRoot), then DOTNET_ROOT and the installed one (e.g. C:\Program Files\dotnet\host\fxr\8.0.x\hostfxr.dll).
// The .NET root (the folder with host/ and shared/) is the hostfxr's fourth parent. Empty on failure.
std::filesystem::path findHostFxr(std::string* error);
// <the running program's folder>/dotnet: where a game build keeps its own .NET runtime (players install nothing).
std::filesystem::path bundledDotnetRoot();

}  // namespace me
