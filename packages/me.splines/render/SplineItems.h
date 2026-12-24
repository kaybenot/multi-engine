#pragma once
// Package me.splines's part of the Universal Render Pipeline (built with the renderer only: ME_SPLINES_RENDERING): what is
// placed and bent along curves, handed to the renderer as objects of the scene (ExtensionType::items). Counted.

namespace me::render {

void registerSplineItems();
void unregisterSplineItems();

}  // namespace me::render
