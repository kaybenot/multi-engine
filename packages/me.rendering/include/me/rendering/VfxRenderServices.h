#pragma once
// What the Universal Render Pipeline's GPU particles (me.render.universal/src/Vfx.cpp) call in package
// me.vfx's state. The renderer does not know me.vfx: the effect format (VfxEffect.h) and this interface are
// rendering's, and the package hands the renderer these functions as the services of its renderer extension
// "me.vfx" (me/render/RendererExtension.h) when it is loaded, so a project without visual effects can turn
// the package off.
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "me/rendering/VfxEffect.h"

namespace me::vfx {

struct RenderServices {
    // particles alive of a playing effect (VfxRuntime::report: C# Vfx.IsAlive, OnFinished)
    void (*report)(uint64_t effectId, uint32_t alive, bool finished) = nullptr;
};

}  // namespace me::vfx
