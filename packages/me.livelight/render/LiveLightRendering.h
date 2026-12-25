#pragma once
// Registers the renderer extension "me.livelight" while the package is loaded (LiveLight.cpp).
namespace me::render {
void registerLiveLight();
void unregisterLiveLight();
}  // namespace me::render
