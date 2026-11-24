#include "me/render/ExternalCapture.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace me::render {

namespace {

// The start of RenderDoc's in-app API table (renderdoc_app.h, RENDERDOC_API_1_1_2): the functions the
// engine calls, in their order.
struct RenderDocApi {
    void* getApiVersion;
    void* setCaptureOptionU32;
    void* setCaptureOptionF32;
    void* getCaptureOptionU32;
    void* getCaptureOptionF32;
    void* setFocusToggleKeys;
    void* setCaptureKeys;
    void* getOverlayBits;
    void* maskOverlayBits;
    void* removeHooks;
    void* unloadCrashHandler;
    void* setCaptureFilePathTemplate;
    void* getCaptureFilePathTemplate;
    unsigned (*getNumCaptures)();
    void* getCapture;
    void (*triggerCapture)();
    unsigned (*isTargetControlConnected)();
    unsigned (*launchReplayUI)(unsigned connectTargetControl, const char* commandLine);
};

RenderDocApi* renderDoc() {
    static RenderDocApi* api = [] () -> RenderDocApi* {
        using GetApi = int (*)(int version, void** out);
        GetApi get = nullptr;
#ifdef _WIN32
        if (HMODULE m = GetModuleHandleA("renderdoc.dll")) get = reinterpret_cast<GetApi>(GetProcAddress(m, "RENDERDOC_GetAPI"));
#else
        if (void* m = dlopen("librenderdoc.so", RTLD_NOW | RTLD_NOLOAD)) get = reinterpret_cast<GetApi>(dlsym(m, "RENDERDOC_GetAPI"));
#endif
        void* table = nullptr;
        if (!get || get(10102 /* eRENDERDOC_API_Version_1_1_2 */, &table) != 1) return nullptr;
        return static_cast<RenderDocApi*>(table);
    }();
    return api;
}

}  // namespace

std::string ExternalCapture::tool() { return renderDoc() ? "RenderDoc" : ""; }

bool ExternalCapture::trigger() {
    RenderDocApi* api = renderDoc();
    if (!api) return false;
    api->triggerCapture();
    return true;
}

int ExternalCapture::captureCount() {
    RenderDocApi* api = renderDoc();
    return api ? static_cast<int>(api->getNumCaptures()) : 0;
}

bool ExternalCapture::openTool() {
    RenderDocApi* api = renderDoc();
    if (!api) return false;
    if (!api->isTargetControlConnected()) api->launchReplayUI(1, nullptr);
    return true;
}

}  // namespace me::render
