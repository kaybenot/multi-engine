#include "OidnDenoiser.h"

#include <OpenImageDenoise/oidn.h>

#include <memory>
#include <type_traits>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace me::lightbaking {
namespace {

#if defined(_WIN32)
constexpr const char* kLibrary = "OpenImageDenoise.dll";
#elif defined(__APPLE__)
constexpr const char* kLibrary = "libOpenImageDenoise.2.dylib";
#else
constexpr const char* kLibrary = "libOpenImageDenoise.so.2";
#endif

class Oidn {
public:
    explicit Oidn(std::filesystem::path file) : file_(std::move(file)) {}
    ~Oidn() {
        if (device_) releaseDevice_(device_);  // the library itself stays loaded: its threads may still be ending
    }
    Oidn(const Oidn&) = delete;
    Oidn& operator=(const Oidn&) = delete;

    bool run(DenoiseKind kind, uint32_t width, uint32_t height, const float* pixels, float* out, std::string* error) {
        if (!device_ && !open(error)) return false;
        const size_t bytes = size_t{width} * height * 3 * sizeof(float);
        OIDNFilter filter = newFilter_(device_, "RTLightmap");
        // (the input is only read; the library has one function for both)
        setImage_(filter, "color", const_cast<float*>(pixels), OIDN_FORMAT_FLOAT3, width, height, 0, 0, 0);
        setImage_(filter, "output", out, OIDN_FORMAT_FLOAT3, width, height, 0, 0, 0);
        if (kind == DenoiseKind::Direction) setBool_(filter, "directional", true);
        commitFilter_(filter);
        executeFilter_(filter);
        releaseFilter_(filter);
        const char* message = nullptr;
        if (getError_(device_, &message) == OIDN_ERROR_NONE) return true;
        if (error) *error = std::string("Open Image Denoise: ") + (message ? message : "it failed") + " (" + std::to_string(bytes >> 20) + " MB image)";
        return false;
    }

private:
    bool open(std::string* error) {
        const auto fail = [&](const std::string& why) {
            if (error) *error = "Open Image Denoise cannot be used: " + why;
            return false;
        };
#ifdef _WIN32
        // (its own folder first: the other libraries of the denoiser are there)
        if (!library_) library_ = LoadLibraryExW(file_.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!library_) return fail("error " + std::to_string(GetLastError()) + " when loading it");
        const auto symbol = [&](const char* name) { return reinterpret_cast<void*>(GetProcAddress(library_, name)); };
#else
        if (!library_) library_ = dlopen(file_.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!library_) {
            const char* why = dlerror();
            return fail(why ? why : "it does not load");
        }
        const auto symbol = [&](const char* name) { return dlsym(library_, name); };
#endif
        bool complete = true;
        const auto get = [&](auto& function, const char* name) {
            function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(symbol(name));
            complete = complete && function;
        };
        get(newDevice_, "oidnNewDevice");
        get(commitDevice_, "oidnCommitDevice");
        get(releaseDevice_, "oidnReleaseDevice");
        get(getError_, "oidnGetDeviceError");
        get(newFilter_, "oidnNewFilter");
        get(setImage_, "oidnSetSharedFilterImage");
        get(setBool_, "oidnSetFilterBool");
        get(commitFilter_, "oidnCommitFilter");
        get(executeFilter_, "oidnExecuteFilter");
        get(releaseFilter_, "oidnReleaseFilter");
        if (!complete) return fail("it is another version");
        OIDNDevice device = newDevice_(OIDN_DEVICE_TYPE_CPU);
        const char* message = nullptr;
        if (device) commitDevice_(device);
        if (getError_(device, &message) != OIDN_ERROR_NONE || !device) {
            const std::string why = message ? message : "this processor is not supported";
            if (device) releaseDevice_(device);
            return fail(why);
        }
        device_ = device;
        return true;
    }

    std::filesystem::path file_;
#ifdef _WIN32
    HMODULE library_ = nullptr;
#else
    void* library_ = nullptr;
#endif
    OIDNDevice device_ = nullptr;
    decltype(&oidnNewDevice) newDevice_ = nullptr;
    decltype(&oidnCommitDevice) commitDevice_ = nullptr;
    decltype(&oidnReleaseDevice) releaseDevice_ = nullptr;
    decltype(&oidnGetDeviceError) getError_ = nullptr;
    decltype(&oidnNewFilter) newFilter_ = nullptr;
    decltype(&oidnSetSharedFilterImage) setImage_ = nullptr;
    decltype(&oidnSetFilterBool) setBool_ = nullptr;
    decltype(&oidnCommitFilter) commitFilter_ = nullptr;
    decltype(&oidnExecuteFilter) executeFilter_ = nullptr;
    decltype(&oidnReleaseFilter) releaseFilter_ = nullptr;
};

}  // namespace

Denoiser oidnDenoiser(const std::filesystem::path& folder) {
    std::error_code ec;
    const std::filesystem::path file = folder / kLibrary;
    if (!std::filesystem::exists(file, ec)) return {};
    return [oidn = std::make_shared<Oidn>(file)](DenoiseKind kind, uint32_t width, uint32_t height, const float* pixels, float* out, std::string* error) {
        return oidn->run(kind, width, height, pixels, out, error);
    };
}

}  // namespace me::lightbaking
