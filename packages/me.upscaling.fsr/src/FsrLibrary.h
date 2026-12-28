#pragma once
// AMD's FSR libraries (third_party/fidelityfx has their headers, MIT), loaded at run time: they are vendor files of the
// package (package.json), not a part of the engine.
#include <string>
#include <vector>

#include "FsrHeaders.h"
#include "me/render/TemporalFrame.h"
#include "me/render/VulkanContext.h"

namespace me::render::fsr {

inline constexpr const char* kPackage = "me.upscaling.fsr";
inline constexpr const char* kSdkVersion = "2.4.0";  // package.json "vendorFiles"

struct Library {
    PfnFfxCreateContext create = nullptr;
    PfnFfxDestroyContext destroy = nullptr;
    PfnFfxConfigure configure = nullptr;
    PfnFfxQuery query = nullptr;
    PfnFfxDispatch dispatch = nullptr;
    explicit operator bool() const { return create && destroy && configure && query && dispatch; }
};

/// The library, loaded with the first call; `why`: in words for the player, when it is not there.
const Library& library(std::string* why = nullptr);
/// AMD's libraries, in the order they are loaded.
const std::vector<std::string>& files();
/// Whether AMD's files are on this computer (nothing is loaded).
bool installed();

/// The same for Direct3D 12, which frame generation presents with where it can (FsrPresenter.h).
const Library& direct3DLibrary(std::string* why = nullptr);
const std::vector<std::string>& direct3DFiles();
bool direct3DInstalled();

/// How many versions of an effect this device can run (its create descriptor's type).
uint64_t versions(VulkanContext& context, uint64_t createType);
#ifndef ME_FSR_DIRECT3D
VkDeviceContext deviceContext(VulkanContext& context);
#endif
const char* resultText(ffxReturnCode_t code);
/// A texture of the renderer; `state`: FFX_API_RESOURCE_STATE_COMPUTE_READ (ShaderReadOnly) or _UNORDERED_ACCESS (General).
FfxApiResource resource(VulkanContext& context, const FrameImage& image, uint32_t state);
void message(uint32_t type, const wchar_t* text);  // AMD's messages, into the log

}  // namespace me::render::fsr
