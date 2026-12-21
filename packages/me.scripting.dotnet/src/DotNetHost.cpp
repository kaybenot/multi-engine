#include "me/scripting/DotNetHost.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <vector>

#include <map>
#include <utility>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#elif !defined(__EMSCRIPTEN__)
#include <dlfcn.h>
#endif

namespace me {

namespace {
// the entry points the browser's .NET runtime handed over (registerFunction)
std::map<std::pair<std::string, std::string>, void*>& registeredFunctions() {
    static std::map<std::pair<std::string, std::string>, void*> functions;
    return functions;
}
}  // namespace

void DotNetHost::registerFunction(const std::string& typeName, const std::string& method, void* function) {
    registeredFunctions()[{typeName, method}] = function;
}

#ifdef __EMSCRIPTEN__
// In a browser .NET is already running: it started the engine (WebHost.Run in Engine.Managed).
DotNetHost::~DotNetHost() = default;

bool DotNetHost::initialize(const std::filesystem::path&, std::string* error) {
    if (registeredFunctions().empty()) {
        if (error) *error = "no .NET runtime handed over its entry points (a web game starts from C#: WebHost.Run)";
        return false;
    }
    loadAssemblyAndGetFunctionPointer_ = &registeredFunctions();  // (only "initialized")
    return true;
}

void* DotNetHost::getFunction(const std::filesystem::path&, const std::string& typeName, const std::string& method, std::string* error) {
    const auto it = registeredFunctions().find({typeName, method});
    if (it != registeredFunctions().end()) return it->second;
    if (error) *error = std::format("{}::{} was not handed over by the browser's .NET runtime", typeName, method);
    return nullptr;
}

std::filesystem::path findHostFxr(std::string* error) {
    if (error) *error = "a browser has no hostfxr";
    return {};
}

std::filesystem::path bundledDotnetRoot() { return {}; }

}  // namespace me
#else

// --- Minimal declarations from hostfxr.h / coreclr_delegates.h (stable public ABI), so the
// --- engine builds without the .NET SDK installed.
namespace {
#ifdef _WIN32
using char_t = wchar_t;
#define ME_HOSTFXR_CALLTYPE __cdecl
#define ME_CORECLR_CALLTYPE __stdcall
#else
using char_t = char;
#define ME_HOSTFXR_CALLTYPE
#define ME_CORECLR_CALLTYPE
#endif
using string_t = std::basic_string<char_t>;

enum hostfxr_delegate_type { hdt_load_assembly_and_get_function_pointer = 5 };

using hostfxr_initialize_for_runtime_config_fn = int32_t(ME_HOSTFXR_CALLTYPE*)(const char_t* runtimeConfigPath,
                                                                                const void* parameters, void** hostContext);
using hostfxr_get_runtime_delegate_fn = int32_t(ME_HOSTFXR_CALLTYPE*)(void* hostContext, hostfxr_delegate_type type,
                                                                       void** delegate);
using hostfxr_close_fn = int32_t(ME_HOSTFXR_CALLTYPE*)(void* hostContext);
struct hostfxr_initialize_parameters {
    size_t size;
    const char_t* host_path;
    const char_t* dotnet_root;
};
using load_assembly_and_get_function_pointer_fn = int(ME_CORECLR_CALLTYPE*)(const char_t* assemblyPath,
                                                                            const char_t* typeName,
                                                                            const char_t* methodName,
                                                                            const char_t* delegateTypeName,
                                                                            void* reserved, void** delegate);
const char_t* const kUnmanagedCallersOnly = reinterpret_cast<const char_t*>(-1);

string_t toNative(const std::string& utf8) {
#ifdef _WIN32
    if (utf8.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), w.data(), n);
    return w;
#else
    return utf8;
#endif
}

void* loadLibrary(const std::filesystem::path& p) {
#ifdef _WIN32
    return ::LoadLibraryW(p.wstring().c_str());
#else
    return ::dlopen(p.string().c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

void* getSymbol(void* lib, const char* name) {
#ifdef _WIN32
    return reinterpret_cast<void*>(::GetProcAddress(static_cast<HMODULE>(lib), name));
#else
    return ::dlsym(lib, name);
#endif
}

std::string hex(int32_t rc) { return std::format("{:#010x}", static_cast<uint32_t>(rc)); }

// "8.0.11" > "8.0.2"; prerelease suffixes are compared as text after the numbers.
bool versionLess(const std::string& a, const std::string& b) {
    auto parts = [](const std::string& s) {
        std::vector<long> out;
        size_t i = 0;
        while (i < s.size() && out.size() < 4) {
            out.push_back(std::strtol(s.c_str() + i, nullptr, 10));
            size_t dot = s.find('.', i);
            if (dot == std::string::npos) break;
            i = dot + 1;
        }
        return out;
    };
    auto pa = parts(a), pb = parts(b);
    if (pa != pb) return pa < pb;
    return a < b;
}
}  // namespace

namespace {
// The folder of the running program (a game build keeps its own .NET runtime in <that>/dotnet).
std::filesystem::path programDirectory() {
#ifdef _WIN32
    wchar_t buffer[32768];
    const DWORD n = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    return n ? std::filesystem::path(std::wstring(buffer, n)).parent_path() : std::filesystem::path();
#else
    std::error_code ec;
    return std::filesystem::read_symlink("/proc/self/exe", ec).parent_path();
#endif
}
}  // namespace

std::filesystem::path bundledDotnetRoot() {
    const std::filesystem::path dir = programDirectory();
    return dir.empty() ? dir : dir / "dotnet";
}

std::filesystem::path findHostFxr(std::string* error) {
    namespace fs = std::filesystem;
    std::vector<fs::path> roots;
    // a game build's own runtime first (players need no .NET installed), then the installed ones
    if (fs::path bundled = bundledDotnetRoot(); !bundled.empty()) roots.push_back(bundled);
    if (const char* env = std::getenv("DOTNET_ROOT"); env && *env) roots.emplace_back(env);
#ifdef _WIN32
    if (const char* pf = std::getenv("ProgramW6432"); pf && *pf) roots.emplace_back(fs::path(pf) / "dotnet");
    if (const char* pf = std::getenv("ProgramFiles"); pf && *pf) roots.emplace_back(fs::path(pf) / "dotnet");
    const char* libName = "hostfxr.dll";
#elif defined(__APPLE__)
    roots.emplace_back("/usr/local/share/dotnet");
    roots.emplace_back("/opt/homebrew/opt/dotnet/libexec");
    if (const char* home = std::getenv("HOME")) roots.emplace_back(fs::path(home) / ".dotnet");
    const char* libName = "libhostfxr.dylib";
#else
    roots.emplace_back("/usr/share/dotnet");
    roots.emplace_back("/usr/lib/dotnet");
    roots.emplace_back("/usr/local/share/dotnet");
    roots.emplace_back("/opt/dotnet");
    if (const char* home = std::getenv("HOME")) roots.emplace_back(fs::path(home) / ".dotnet");
    const char* libName = "libhostfxr.so";
#endif

    std::error_code ec;
    for (const fs::path& root : roots) {
        fs::path fxrDir = root / "host" / "fxr";
        if (!fs::is_directory(fxrDir, ec)) continue;
        std::string best;
        for (const auto& entry : fs::directory_iterator(fxrDir, ec)) {
            if (!entry.is_directory()) continue;
            std::string v = entry.path().filename().string();
            if (fs::exists(entry.path() / libName, ec) && (best.empty() || versionLess(best, v))) best = v;
        }
        if (!best.empty()) return fxrDir / best / libName;
    }
    if (error) *error = "the .NET runtime was not found (install .NET 8 or newer, or set DOTNET_ROOT)";
    return {};
}

DotNetHost::~DotNetHost() {
    // The CLR itself cannot be unloaded from a process; we only release the host context.
    if (hostContext_ && closeFn_) reinterpret_cast<hostfxr_close_fn>(closeFn_)(hostContext_);
}

bool DotNetHost::initialize(const std::filesystem::path& runtimeConfig, std::string* error) {
    if (initialized()) return true;
    std::filesystem::path fxrPath = findHostFxr(error);
    if (fxrPath.empty()) return false;

    library_ = loadLibrary(fxrPath);
    if (!library_) {
        if (error) *error = "could not load " + fxrPath.string();
        return false;
    }
    auto init = reinterpret_cast<hostfxr_initialize_for_runtime_config_fn>(
        getSymbol(library_, "hostfxr_initialize_for_runtime_config"));
    auto getDelegate =
        reinterpret_cast<hostfxr_get_runtime_delegate_fn>(getSymbol(library_, "hostfxr_get_runtime_delegate"));
    closeFn_ = getSymbol(library_, "hostfxr_close");
    if (!init || !getDelegate || !closeFn_) {
        if (error) *error = "hostfxr is missing expected exports (is it older than .NET 5?)";
        return false;
    }

#ifdef _WIN32
    string_t config = runtimeConfig.wstring();
    // <root>/host/fxr/<version>/hostfxr.dll: frameworks come from <root>/shared (the build's own runtime too)
    string_t root = fxrPath.parent_path().parent_path().parent_path().parent_path().wstring();
#else
    string_t config = runtimeConfig.string();
    string_t root = fxrPath.parent_path().parent_path().parent_path().parent_path().string();
#endif
    hostfxr_initialize_parameters parameters{sizeof(hostfxr_initialize_parameters), nullptr, root.c_str()};
    int32_t rc = init(config.c_str(), &parameters, &hostContext_);
    if (rc < 0 || !hostContext_) {  // 0 = ok, 1/2 = ok (runtime already loaded)
        if (error) {
            *error = "hostfxr_initialize_for_runtime_config failed with " + hex(rc) + " for " + runtimeConfig.string();
            if (static_cast<uint32_t>(rc) == 0x80008096u)  // FrameworkMissingFailure
                *error += ": no .NET 8 or newer in " + fxrPath.parent_path().parent_path().parent_path().parent_path().string() +
                          " (install the .NET Desktop Runtime 8 or newer from https://dotnet.microsoft.com/download, "
                          "or build the game again: builds carry their own runtime in dotnet/)";
        }
        return false;
    }
    rc = getDelegate(hostContext_, hdt_load_assembly_and_get_function_pointer, &loadAssemblyAndGetFunctionPointer_);
    if (rc < 0 || !loadAssemblyAndGetFunctionPointer_) {
        if (error) *error = "hostfxr_get_runtime_delegate failed with " + hex(rc);
        loadAssemblyAndGetFunctionPointer_ = nullptr;
        return false;
    }
    return true;
}

void* DotNetHost::getFunction(const std::filesystem::path& assembly, const std::string& typeName,
                              const std::string& method, std::string* error) {
    if (!initialized()) {
        if (error) *error = "runtime not initialized";
        return nullptr;
    }
    auto load = reinterpret_cast<load_assembly_and_get_function_pointer_fn>(loadAssemblyAndGetFunctionPointer_);
#ifdef _WIN32
    string_t asmPath = assembly.wstring();
#else
    string_t asmPath = assembly.string();
#endif
    string_t type = toNative(typeName);
    string_t name = toNative(method);
    void* fn = nullptr;
    int rc = load(asmPath.c_str(), type.c_str(), name.c_str(), kUnmanagedCallersOnly, nullptr, &fn);
    if (rc < 0 || !fn) {
        if (error) *error = std::format("could not get {}::{} from {} ({})", typeName, method, assembly.string(), hex(rc));
        return nullptr;
    }
    return fn;
}

}  // namespace me
#endif  // __EMSCRIPTEN__
