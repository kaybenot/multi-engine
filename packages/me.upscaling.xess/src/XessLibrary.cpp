#include "XessLibrary.h"

#include "me/core/Log.h"
#include "me/packages/Package.h"
#include "me/packages/VendorFiles.h"

namespace me::render::xess {

const std::vector<std::string>& files() {
    static const std::vector<std::string> list = {"libxess.dll", "libxess_fg.dll", "libxell.dll"};
    return list;
}

const Library& library(std::string* why) {
    static Library lib;
    static std::string problem;
#ifdef _WIN32
    static bool tried = false;
    if (!tried) {
        const std::filesystem::path folder = findVendorFiles(kPackage, kSdkVersion, files());
        if (folder.empty()) {
            problem = "Intel's XeSS files are not installed";  // (asked again: they may be downloaded meanwhile)
        } else {
            tried = true;
            if (void* dll = native::open(folder / files().front(), &problem)) {
                lib.loaded = true;
#define ME_XESS_LOAD(name)                                                                                                               \
    lib.name = reinterpret_cast<decltype(lib.name)>(native::symbol(dll, #name));                                                         \
    lib.loaded = lib.loaded && lib.name;
                ME_XESS_FUNCTIONS(ME_XESS_LOAD)
#undef ME_XESS_LOAD
            }
            if (!lib.loaded) {
                problem = "Intel's XeSS library could not be loaded: " + (problem.empty() ? std::string("it is another version") : problem);
                logWarn("{}", problem);
            }
        }
    }
#else
    problem = "XeSS runs on Windows only";
#endif
    if (why && !lib) *why = problem;
    return lib;
}

const char* resultText(xess_result_t result) {
    switch (result) {
        case XESS_RESULT_SUCCESS: return "ok";
        case XESS_RESULT_ERROR_UNSUPPORTED_DEVICE: return "XeSS does not run on this graphics card";
        case XESS_RESULT_ERROR_UNSUPPORTED_DRIVER: return "XeSS needs a newer graphics driver";
        case XESS_RESULT_ERROR_DEVICE_OUT_OF_MEMORY: return "out of graphics memory";
        case XESS_RESULT_ERROR_INVALID_ARGUMENT: return "invalid parameter";
        case XESS_RESULT_ERROR_DEVICE: return "the graphics driver refused";
        default: return "error";
    }
}

}  // namespace me::render::xess
