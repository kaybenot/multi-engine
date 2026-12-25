#pragma once
// The volumes of a world as the renderer takes them (LightProbeExtension.cpp). Registered while the package is loaded.
#include <cstddef>

namespace me {
class World;
}
namespace me::render {
void registerLightProbeRendering();
void unregisterLightProbeRendering();
/// Tiles of the world's LightProbeField that still wait for light: without any, and with the light of before a change. -1: no field yet.
std::ptrdiff_t lightProbeFieldWaits(const World& world);
}  // namespace me::render
