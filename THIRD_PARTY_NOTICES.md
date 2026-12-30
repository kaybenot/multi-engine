# Third-party software

Multi Engine itself is under the [Multi Engine License](LICENSE). It is built with the libraries below, which keep their own
licenses. None of them is copyleft, so games made with the engine can be closed source and sold; shipping a game (or a
build of the engine) means keeping these libraries' copyright and license notices with it.

The build downloads each library at the version pinned in `cmake/Dependencies*.cmake` or in a package's
`CMakeLists.txt`. Installing the engine (`cmake --install`, `build.bat sdk`, `deploy.bat`, the release archives) copies
the license files that ship with those sources into `licenses/<library>/`.

Keep this list in step with the pinned versions: a new dependency gets a row here.

## C and C++ libraries

| Library | Version | License | Used by |
|---|---|---|---|
| [SDL](https://github.com/libsdl-org/SDL) | 3.4.20 | Zlib | windows and input (editor, game client) |
| [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) | SDK 1.4.363.0 | Apache-2.0 OR MIT | Vulkan backend (`me.graphics`) |
| [volk](https://github.com/zeux/volk) | SDK 1.4.363.0 | MIT | Vulkan loader (`me.graphics`) |
| [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator) | 3.5.0 | MIT | Vulkan backend (`me.graphics`) |
| [MoltenVK](https://github.com/KhronosGroup/MoltenVK) | 1.4.1 | Apache-2.0 | Vulkan on macOS (prebuilt library next to the executables) |
| [Dawn](https://github.com/google/dawn) | v20261113.214538 | BSD-3-Clause | WebGPU backend (`me.graphics.webgpu`), browser build |
| [Slang](https://github.com/shader-slang/slang) | 2026.21 | Apache-2.0 WITH LLVM-exception | shader compiler (`me.render.universal`, Shader Graph) |
| [Dear ImGui](https://github.com/ocornut/imgui) | 1.93.0 (docking) | MIT | editor UI, debug UI |
| [ImGuizmo](https://github.com/CedricGuillemet/ImGuizmo) | commit 105e4fd | MIT | editor gizmos |
| [nlohmann/json](https://github.com/nlohmann/json) | 3.12.0 | MIT | scenes, settings, every JSON file |
| [ENet6](https://github.com/SirLynix/enet6), a fork of [ENet](https://github.com/lsalzman/enet) with IPv6 | 6.1.4 (commit 32db48d) | MIT | UDP transport (`me.net.enet`) |
| [Monocypher](https://github.com/LoupVaillant/Monocypher) | 4.0.3 | BSD-2-Clause OR CC0-1.0 | connection encryption (`me.netcode`: SecureChannel, used by `me.net.enet` and `me.net.websocket`), signed packages (`me.core`, with its optional Ed25519) |
| [zstd](https://github.com/facebook/zstd) | 1.5.7 | BSD-3-Clause (dual-licensed with GPL-2.0; used under BSD) | `.mepak` content packages (core) |
| [Jolt Physics](https://github.com/jrouwe/JoltPhysics) | 5.7.0 | MIT | `me.physics` |
| [Recast & Detour](https://github.com/recastnavigation/recastnavigation) | 1.6.0 (Detour altered by the build: calculates in `double`) | Zlib | `me.navigation` |
| [Open Asset Import Library (assimp)](https://github.com/assimp/assimp) | 6.0.5 | BSD-3-Clause | model import (editor only) |
| [meshoptimizer](https://github.com/zeux/meshoptimizer) | 1.3 | MIT | simplified copies of models at import and of meshes made in code |
| [xatlas](https://github.com/jpcy/xatlas) | commit f700c77 | MIT | places in lightmaps for the triangles of models (editor only) |
| bc7e_scalar of [Basis Universal](https://github.com/BinomialLLC/basis_universal) | 2.50 | Apache-2.0 | texture compression at import: BC7 (editor only) |
| rgbcx of [bc7enc_rdo](https://github.com/richgel999/bc7enc_rdo) | commit b943862 | MIT OR Unlicense | texture compression at import: BC1, BC5 (editor only) |
| [bcdec](https://github.com/iOrange/bcdec) | commit 80859ed | MIT OR Unlicense | unpacks compressed textures (`me.rendering`) |
| [miniaudio](https://github.com/mackron/miniaudio) | 0.11.26 | Unlicense OR MIT-0 | `me.audio` |
| [Signalsmith Linear](https://github.com/Signalsmith-Audio/linear) | 0.6.4 | MIT | `me.audio` (time stretching) |
| [Signalsmith Stretch](https://github.com/Signalsmith-Audio/signalsmith-stretch) | 1.4.0 | MIT | `me.audio` (time stretching) |
| [libogg](https://github.com/xiph/ogg) | 1.3.6 | BSD-3-Clause | `me.audio` (Ogg Vorbis) |
| [libvorbis](https://github.com/xiph/vorbis) | 1.3.7 | BSD-3-Clause | `me.audio` (Ogg Vorbis) |
| [TinySoundFont](https://github.com/schellingb/TinySoundFont) | commit a3621a1 | MIT | `me.audio.music` (SoundFont synthesis) |
| [Steam Audio](https://github.com/ValveSoftware/steam-audio) | 4.8.1 | Apache-2.0 | `me.audio.steamaudio` (prebuilt library) |
| [Open Image Denoise](https://github.com/RenderKit/oidn) (with oneTBB and oneDNN, Apache-2.0) | 2.5.1 | Apache-2.0 | `me.lightbaking` (prebuilt library, editor only) |

Headers kept in the repository (`packages/<package>/third_party`), without the libraries they belong to:

| Library | Version | License | Used by |
|---|---|---|---|
| [NVIDIA Streamline](https://github.com/NVIDIA-RTX/Streamline) (headers) | 2.14.16 | MIT | `me.upscaling.dlss` |
| [AMD FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) (headers) | 2.4.0 | MIT | `me.upscaling.fsr` |
| [Intel XeSS SDK](https://github.com/intel/xess) (headers) | 3.0.2 | MIT | `me.upscaling.xess` |

**The libraries of these three are not part of the engine and not under its license.** Whoever makes a game accepts the
vendor's license and downloads them in the Package Manager (`vendorFiles` in the package's `package.json`): NVIDIA's own
license for DLSS and Reflex, AMD's license of the FSR SDK, the Intel Simplified Software License for XeSS. Game builds
carry the license files next to the libraries (`Vendor/<package>/`).

## Fonts

| Font | Version | License | Used by |
|---|---|---|---|
| [DejaVu Sans, DejaVu Sans Mono](https://github.com/dejavu-fonts/dejavu-fonts) | 2.37 | Bitstream Vera and Arev licenses, changes in the public domain ([text](packages/me.graphics/fonts/LICENSE)) | compiled into `me.graphics`: the editor's UI and the default font of games without a system font |

## .NET libraries

| Library | Version | License | Used by |
|---|---|---|---|
| [.NET runtime](https://github.com/dotnet/runtime) (hostfxr) | 8+ | MIT | C# scripting (installed separately, not shipped) |
| [Microsoft.Data.Sqlite](https://github.com/dotnet/efcore) | 8.0.31 | MIT | database drivers, account service |
| [SQLitePCLRaw](https://github.com/ericsink/SQLitePCL.raw) (with Microsoft.Data.Sqlite) | | Apache-2.0 | SQLite bindings |
| [SQLite](https://sqlite.org) (with SQLitePCLRaw) | | Public domain | SQLite engine |
| [Npgsql](https://github.com/npgsql/npgsql) | 8.0.9 | PostgreSQL | PostgreSQL driver |
| [MySqlConnector](https://github.com/mysql-net/MySqlConnector) | 2.6.2 | MIT | MySQL driver |
| [Konscious.Security.Cryptography.Argon2](https://github.com/kmaragon/Konscious.Security.Cryptography) | 1.3.1 | MIT | account service (password hashing) |
| [Roslyn](https://github.com/dotnet/roslyn) (Microsoft.CodeAnalysis) | 4.8.0 | MIT | code generator and linter (the language server uses the Roslyn of the installed .NET SDK) |
