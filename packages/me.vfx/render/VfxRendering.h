#pragma once
// Package me.vfx's part of the Universal Render Pipeline (built with the renderer only:
// ME_VFX_RENDERING). Registers the renderer extension "me.vfx" (VfxExtension.cpp: the effects of a
// view, their simulation and drawing); counted, so every package object (one per PackageSet)
// registers and removes it.

namespace me::render {

void registerVfxRendering();
void unregisterVfxRendering();

}  // namespace me::render
