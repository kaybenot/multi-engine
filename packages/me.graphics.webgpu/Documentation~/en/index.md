# Graphics (WebGPU)

A second graphics API for the renderer: WebGPU through Dawn, with Direct3D 12, Direct3D 11, Vulkan or WARP (Direct3D 12 on the CPU) underneath. A game with this package also runs on computers without a usable Vulkan driver, at the Compat tier of the renderer ([Graphics](package:me.graphics), [Universal Render Pipeline](package:me.render.universal)): the same scenes, materials, terrain, water and VFX, with the most expensive effects simplified.

The package is optional: a game build carries Dawn (`webgpu_dawn.dll`, about 11 MB), `me.graphics.webgpu.dll` and the `.wgsl` shaders only when the project enables the package. No file of the build imports `vulkan-1.dll`, so a game with the package starts on Windows without Vulkan.

## How to use it

Once loaded, the package registers an `AppWindow` backend. The game client goes over to WebGPU by itself when Vulkan cannot run (no Vulkan driver, a card without Vulkan 1.1): it tries Direct3D 12, then Direct3D 11, then Vulkan through Dawn, graphics cards only. `client.log` and the F3 overlay say why it chose WebGPU. A game can also start with WebGPU: Project Settings → Rendering → Graphics API → WebGPU first, or the player's choice (C# `GraphicsSettings.SetApi`, [rendering data](package:me.rendering)). A flag forces one API (without going back to Vulkan, for testing):

```
Game.exe --rhi=webgpu            Direct3D 12 (the default)
Game.exe --rhi=webgpu-d3d11      Direct3D 11
Game.exe --rhi=webgpu-vulkan     Vulkan through Dawn
Game.exe --rhi=webgpu-warp       Direct3D 12 on the CPU (WARP, no graphics card needed)
```

In the editor: Build Settings → Graphics of the clients: each Build And Run client with its own API (e.g. one on Vulkan and one on WebGPU D3D11 on the same server). The editor itself draws with Vulkan.

The log (`client.log`) says what the game draws with, e.g. `WebGPU: NVIDIA GeForce RTX 3070 (WebGPU (D3D12), ...)`. In C#, `Graphics.Backend` is then `GraphicsBackend.WebGPU` and `Graphics.Tier` is `GraphicsTier.Compat`.

Programs that link the package without loading it as a package (tests, tools) register the backend themselves:

```cpp
#include "me/render/WebGpuBackend.h"

me::render::registerWebGpuBackend();
me::render::AppWindowSettings settings;
settings.context.backend = me::rhi::BackendChoice::WebGPU;
settings.context.webgpuAdapter = "d3d11";  // or d3d12, vulkan, warp
app.init(settings, &error);
```

## Shaders

Every engine shader has a WGSL variant (`<file>.<entry>.wgsl`), and Shader Graph and VFX Graph store one in their compiled assets next to the SPIR-V. Slang compiles them with `ME_TIER_COMPAT=1` and `ME_BACKEND_WEBGPU=1`. Code that has to differ on WebGPU checks `#if ME_BACKEND_WEBGPU`. The most common differences have macros in `me_tier.slang`:

| Macro | Why |
|---|---|
| `ME_WRITE_TEXTURE(Texture2D)<float4>` + `.Store(coord, value)` | a write-only storage texture (WGSL has `read_write` only for a few 32-bit formats) |
| `ME_LOAD(tex, int3(x, y, mip))` | a texel fetch from a combined texture + sampler |
| `ME_MS_TEXTURE(float4)` | a multisampled texture read with `Load(pixel, sample)` |
| `ME_DEPTH_TEXTURE(Texture2DArray)` | a depth texture sampled with a comparison (shadow maps) |

Atomics on a buffer (`InterlockedAdd`) need an atomic type in WGSL: on WebGPU the buffer is declared `RWStructuredBuffer<Atomic<uint>>`.

## How the backend maps the renderer's model

The renderer writes to the RHI with Vulkan semantics. The backend does the rest:

- Upload and Readback buffers stay mapped: the CPU writes a copy, and before submitting the backend sends the pages written since the last time. Reads happen once the GPU is done.
- Resource sets are mutable. WebGPU bind groups are made from them when something draws, for the layout of the pipeline drawing, and cached until the set changes.
- Push constants are a uniform block in group 0 with a dynamic offset into a per-frame ring.
- Barriers and image layouts do nothing. WebGPU tracks them itself.
- Direct3D shaders are compiled by FXC (`d3dcompiler_47.dll`, part of Windows), not DXC.

Details and limits: `docs/design/rhi.md`.

## Tests

`webgpu_tests` checks the adapters (D3D12, D3D11, Vulkan, WARP), the WGSL fixes and the choice of API (Vulkan hidden from SDL: Auto ends on WebGPU, `--rhi=vulkan` ends with a message), and compiles every engine shader in Dawn; `--wgsl <folder>` adds the files of the Shader Graph / VFX Graph tests. Rendering is tested by `render_tests --gpu <prefix> --rhi=webgpu` (and `webgpu-d3d11`, `webgpu-vulkan`, `webgpu-warp`).

## In a browser

Games run in a browser through this backend: Build Settings → Web makes a site with the engine, the game's C# and the renderer in one WebAssembly module, drawing with the browser's WebGPU (Chrome and Edge 137 or newer; Firefox and Safari 18.4 or newer where WebGPU is on). An installed engine has all it takes: no other tools, and this package is part of every Web build, also when the project has it off. (The engine's sources build the engine for the browser once: `build.bat web`, with emsdk, Emscripten 6.0.2 in `EMSDK`, and `dotnet workload install wasm-tools`.) **Build And Run** opens the game in the browser. Players get `Builds/Web/<Game>/` from any web server. A multiplayer game joins its dedicated server over WebSocket ([WebSocket transport](package:me.net.websocket)). How it works and what is still missing: `docs/design/web-builds.md`.

`packages/me.graphics.webgpu/web` still builds the renderer probe (`me_web_probe.html` in `build\web\bin`): the engine's test scenes without C#. `?scene=many` picks the second scene, `?bench` draws without waiting for the display refresh, `?cpu` allows a software adapter.
