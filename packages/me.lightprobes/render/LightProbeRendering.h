#pragma once
// The volumes of a world as the renderer takes them (LightProbeExtension.cpp). Registered while the package is loaded.
namespace me::render {
void registerLightProbeRendering();
void unregisterLightProbeRendering();
}  // namespace me::render
