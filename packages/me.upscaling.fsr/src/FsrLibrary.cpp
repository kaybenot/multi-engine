#include "FsrLibrary.h"

#include <vector>

#include "me/core/Log.h"
#include "me/packages/Package.h"
#include "me/packages/VendorFiles.h"
#include "me/render/VulkanAddon.h"

namespace me::render::fsr {
// the loader finds the other two by name among the libraries already loaded: they go first
const std::vector<std::string>& files() {
    static const std::vector<std::string> list = {"amd_fidelityfx_upscaler_vk.dll", "amd_fidelityfx_framegeneration_vk.dll", "amd_fidelityfx_loader_vk.dll"};
    return list;
}

const std::vector<std::string>& direct3DFiles() {
    static const std::vector<std::string> list = {"amd_fidelityfx_framegeneration_dx12.dll", "amd_fidelityfx_loader_dx12.dll"};
    return list;
}

namespace {

bool found([[maybe_unused]] const std::vector<std::string>& names) {
#ifdef _WIN32
    return !findVendorFiles(kPackage, kSdkVersion, names).empty();
#else
    return false;
#endif
}

struct Loaded {
    Library lib;
    std::string problem;
    bool tried = false;

    const Library& get([[maybe_unused]] const std::vector<std::string>& names, std::string* why) {
        if (!tried) {
#ifdef _WIN32
            const std::filesystem::path folder = findVendorFiles(kPackage, kSdkVersion, names);
            if (folder.empty()) {
                problem = "AMD's FSR files are not installed";  // (asked again: they may be downloaded meanwhile)
            } else {
                tried = true;
                void* loader = nullptr;
                for (const std::string& file : names) {
                    loader = native::open(folder / file, &problem);
                    if (!loader) break;
                }
                if (loader) {
                    lib.create = reinterpret_cast<PfnFfxCreateContext>(native::symbol(loader, "ffxCreateContext"));
                    lib.destroy = reinterpret_cast<PfnFfxDestroyContext>(native::symbol(loader, "ffxDestroyContext"));
                    lib.configure = reinterpret_cast<PfnFfxConfigure>(native::symbol(loader, "ffxConfigure"));
                    lib.query = reinterpret_cast<PfnFfxQuery>(native::symbol(loader, "ffxQuery"));
                    lib.dispatch = reinterpret_cast<PfnFfxDispatch>(native::symbol(loader, "ffxDispatch"));
                }
                if (!lib) {
                    problem = "AMD's FSR library could not be loaded: " + (problem.empty() ? std::string("it is another version") : problem);
                    logWarn("{}", problem);
                    lib = {};
                }
            }
#else
            tried = true;
            problem = "FSR runs on Windows only";
#endif
        }
        if (why && !lib) *why = problem;
        return lib;
    }
};

}  // namespace

bool installed() { return found(files()); }
bool direct3DInstalled() { return found(direct3DFiles()); }

const Library& library(std::string* why) {
    static Loaded loaded;
    return loaded.get(files(), why);
}

const Library& direct3DLibrary(std::string* why) {
    static Loaded loaded;
    return loaded.get(direct3DFiles(), why);
}

VkDeviceContext deviceContext(VulkanContext& context) { return {context.device(), context.physicalDevice(), vulkanDeviceProcAddr()}; }

uint64_t versions(VulkanContext& context, uint64_t createType) {
    const Library& lib = library();
    if (!lib) return 0;
    VkDeviceContext device = deviceContext(context);
    uint64_t count = 0;
    ffxQueryDescGetVersions query{};
    query.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    query.createDescType = createType;
    query.device = &device;
    query.outputCount = &count;
    return lib.query(nullptr, &query.header) == FFX_API_RETURN_OK ? count : 0;
}

const char* resultText(ffxReturnCode_t code) {
    switch (code) {
        case FFX_API_RETURN_OK: return "ok";
        case FFX_API_RETURN_ERROR_UNKNOWN_DESCTYPE: return "unknown request";
        case FFX_API_RETURN_ERROR_RUNTIME_ERROR: return "the graphics driver refused";
        case FFX_API_RETURN_NO_PROVIDER: return "no version of it runs on this graphics card";
        case FFX_API_RETURN_ERROR_MEMORY: return "out of memory";
        case FFX_API_RETURN_ERROR_PARAMETER: return "invalid parameter";
        default: return "error";
    }
}

FfxApiResource resource(VulkanContext& context, const FrameImage& image, uint32_t state) {
    if (!image) return {};
    const rhi::TextureDesc& d = context.textureDesc(image.texture);
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = static_cast<VkFormat>(d.format);
    info.extent = {d.width, d.height, 1};
    info.mipLevels = d.mips;
    info.arrayLayers = d.layers;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    if (state == FFX_API_RESOURCE_STATE_UNORDERED_ACCESS) info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    const VkImage handle = context.nativeImage(image.texture);
    return ffxApiGetResourceVK(reinterpret_cast<void*>(handle), ffxApiGetImageResourceDescriptionVK(handle, info, 0), state);
}

void message(uint32_t type, const wchar_t* text) {
    std::string line;
    for (const wchar_t* c = text; c && *c; ++c) line += *c < 128 ? static_cast<char>(*c) : '?';
    if (type == FFX_API_MESSAGE_TYPE_ERROR) logError("FSR: {}", line);
    else logWarn("FSR: {}", line);
}

}  // namespace me::render::fsr
