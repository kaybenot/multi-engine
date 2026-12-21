#pragma once
// Package me.graphics.webgpu: the WebGPU backend of AppWindow (WindowBackend.h) through Dawn.
//
// Loading the package registers it (a game client with the package can then run with --rhi=webgpu,
// or fall back to it). Programs that link the package without loading it as one (tests, tools) call
// registerWebGpuBackend() themselves:
//
//   me::render::registerWebGpuBackend();
//   settings.context.backend = rhi::BackendChoice::WebGPU;
//   settings.context.webgpuAdapter = "d3d11";   // or d3d12 (default), vulkan, warp
//   app.init(settings, &error);

#include <string>

namespace me::render {

/// Registers (and removes) the WebGPU WindowBackend. Counted: as many unregisters as registers.
void registerWebGpuBackend();
void unregisterWebGpuBackend();

/// In a browser the adapter and the device come from promises, answered only after the page's task has ended,
/// and nothing may wait for them there: a web game calls this every frame until it is Ready and only then
/// starts its AppWindow (which takes that device). The first call asks for them; allowCpu also takes an adapter
/// that draws on the processor (tests in a headless browser). Outside a browser: always Ready.
enum class BrowserDeviceState { Pending, Ready, Failed };
BrowserDeviceState prepareBrowserDevice(bool allowCpu = false, std::string* error = nullptr);

/// WebGPU errors so far in this process (validation, out of memory); they are logged as "[webgpu] ...".
unsigned webGpuErrorCount();

}  // namespace me::render
