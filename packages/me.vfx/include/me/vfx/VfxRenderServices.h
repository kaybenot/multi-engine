#pragma once
// What the Universal Render Pipeline's GPU particles (me.render.universal/src/Vfx.cpp) call in package
// me.vfx's state. The renderer does not link me.vfx (only its effect format, me_vfx_effect): the
// package hands it these functions as the services of its renderer extension "me.vfx"
// (me/render/RendererExtension.h) when it is loaded, so a project without visual effects can turn
// the package off.
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "me/vfx/VfxEffect.h"

namespace me::vfx {

struct RenderServices {
    // particles alive of a playing effect (VfxRuntime::report: C# Vfx.IsAlive, OnFinished)
    void (*report)(uint64_t effectId, uint32_t alive, bool finished) = nullptr;
};

}  // namespace me::vfx
