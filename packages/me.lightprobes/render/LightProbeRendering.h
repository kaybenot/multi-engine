#pragma once
// The volumes of a world as the renderer takes them (LightProbeExtension.cpp). Registered while the package is loaded.
#include <cstddef>

namespace me {
class World;
}
namespace me::render {
void registerLightProbeRendering();
void unregisterLightProbeRendering();
/// Work the world's LightProbeField still has to do: tiles without light or with the light of before a change, and bakes that run.
/// 0: all is there. -1: no field yet.
std::ptrdiff_t lightProbeFieldWaits(const World& world);
}  // namespace me::render
