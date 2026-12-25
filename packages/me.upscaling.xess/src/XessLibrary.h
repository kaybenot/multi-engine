#pragma once
// Intel's XeSS library (third_party/xess has its headers, MIT), loaded at run time: it is a vendor file of the package
// (package.json), not a part of the engine.
#include <string>
#include <vector>

#include <volk.h>
#include <xess/xess_vk.h>

namespace me::render::xess {

inline constexpr const char* kPackage = "me.upscaling.xess";
inline constexpr const char* kSdkVersion = "3.0.2";  // package.json "vendorFiles"

struct Library {
#define ME_XESS_FUNCTIONS(X)                                                                                                             \
    X(xessVKGetRequiredInstanceExtensions)                                                                                               \
    X(xessVKGetRequiredDeviceExtensions)                                                                                                 \
    X(xessVKGetRequiredDeviceFeatures)                                                                                                   \
    X(xessVKCreateContext)                                                                                                               \
    X(xessVKInit)                                                                                                                        \
    X(xessVKExecute)                                                                                                                     \
    X(xessDestroyContext)                                                                                                                \
    X(xessGetVersion)                                                                                                                    \
    X(xessGetOptimalInputResolution)                                                                                                     \
    X(xessSetVelocityScale)                                                                                                              \
    X(xessSetLoggingCallback)                                                                                                            \
    X(xessIsOptimalDriver)
#define ME_XESS_POINTER(name) decltype(&::name) name = nullptr;
    ME_XESS_FUNCTIONS(ME_XESS_POINTER)
#undef ME_XESS_POINTER
    bool loaded = false;
    explicit operator bool() const { return loaded; }
};

/// The library, loaded with the first call; `why`: in words for the player, when it is not there.
const Library& library(std::string* why = nullptr);
const std::vector<std::string>& files();
const char* resultText(xess_result_t result);

}  // namespace me::render::xess
