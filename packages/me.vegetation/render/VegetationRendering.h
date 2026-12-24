#pragma once
// Package me.vegetation's part of the Universal Render Pipeline (built with the renderer only: ME_VEGETATION_RENDERING).
// Registers the renderer extension "me.vegetation"; counted, so every package object registers and removes it.

namespace me::render {

void registerVegetationRendering();
void unregisterVegetationRendering();

}  // namespace me::render
