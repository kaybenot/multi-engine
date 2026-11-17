# Grafika (WebGPU)

Drugie API grafiki dla renderera: WebGPU przez Dawn, z Direct3D 12, Direct3D 11, Vulkanem albo WARP (Direct3D 12 na procesorze) pod spodem. Gra z tym pakietem działa też na komputerach bez używalnego sterownika Vulkana, na poziomie Compat renderera ([Grafika](package:me.graphics), [Universal Render Pipeline](package:me.render.universal)): te same sceny, materiały, teren, woda i efekty VFX, z uproszczonymi najdroższymi efektami.

Pakiet jest opcjonalny: build gry zawiera Dawn (`webgpu_dawn.dll`, ok. 11 MB), `me.graphics.webgpu.dll` i shadery `.wgsl` tylko wtedy, gdy pakiet jest włączony w projekcie. Żaden plik builda nie importuje `vulkan-1.dll`, więc gra z pakietem startuje na Windows bez Vulkana.

## Jak go użyć

Załadowany pakiet rejestruje backend `AppWindow`. Klient gry przechodzi na WebGPU sam, gdy Vulkan nie działa (brak sterownika Vulkana, karta bez Vulkana 1.1): próbuje Direct3D 12, potem Direct3D 11, potem Vulkana przez Dawn, tylko z kartą grafiki. Dlaczego wybrał WebGPU, mówi `client.log` i nakładka F3. Gra może też zaczynać od WebGPU: Ustawienia projektu → Rendering → Graphics API → WebGPU first, albo wybór gracza (C# `GraphicsSettings.SetApi`, [dane renderowania](package:me.rendering)). Flaga wymusza konkretne API (bez przejścia na Vulkana, do testów):

```
Gra.exe --rhi=webgpu            Direct3D 12 (domyślnie)
Gra.exe --rhi=webgpu-d3d11      Direct3D 11
Gra.exe --rhi=webgpu-vulkan     Vulkan przez Dawn
Gra.exe --rhi=webgpu-warp       Direct3D 12 na procesorze (WARP, bez karty grafiki)
```

W edytorze: Build Settings → Grafika klientów: każdy klient Build And Run z własnym API (np. jeden na Vulkanie, drugi na WebGPU D3D11, na jednym serwerze). Edytor sam rysuje Vulkanem.

Log (`client.log`) mówi, czym gra rysuje, np. `WebGPU: NVIDIA GeForce RTX 3070 (WebGPU (D3D12), ...)`. W C# `Graphics.Backend` to wtedy `GraphicsBackend.WebGPU`, a `Graphics.Tier` to `GraphicsTier.Compat`.

Programy, które linkują pakiet bez ładowania go jako pakietu (testy, narzędzia), rejestrują backend same:

```cpp
#include "me/render/WebGpuBackend.h"

me::render::registerWebGpuBackend();
me::render::AppWindowSettings settings;
settings.context.backend = me::rhi::BackendChoice::WebGPU;
settings.context.webgpuAdapter = "d3d11";  // albo d3d12, vulkan, warp
app.init(settings, &error);
```

## Shadery

Każdy shader silnika ma wariant WGSL (`<plik>.<wejście>.wgsl`), a Shader Graph i VFX Graph zapisują go w skompilowanych assetach obok SPIR-V. Kompiluje je Slang z `ME_TIER_COMPAT=1` i `ME_BACKEND_WEBGPU=1`. Kod, który musi się różnić na WebGPU, sprawdza `#if ME_BACKEND_WEBGPU`. Najczęstsze różnice mają makra w `me_tier.slang`:

| Makro | Po co |
|---|---|
| `ME_WRITE_TEXTURE(Texture2D)<float4>` + `.Store(coord, value)` | tekstura storage tylko do zapisu (WGSL ma `read_write` tylko dla kilku formatów 32-bitowych) |
| `ME_LOAD(tex, int3(x, y, mip))` | odczyt teksela z łączonej tekstury + samplera |
| `ME_MS_TEXTURE(float4)` | tekstura wielopróbkowa czytana przez `Load(pixel, sample)` |
| `ME_DEPTH_TEXTURE(Texture2DArray)` | tekstura głębi próbkowana porównaniem (mapy cieni) |

Atomowe operacje na buforze (`InterlockedAdd`) wymagają w WGSL typu atomowego: na WebGPU bufor deklaruje się jako `RWStructuredBuffer<Atomic<uint>>`.

## Jak backend odwzorowuje model renderera

Renderer pisze do RHI w semantyce Vulkana. Backend robi resztę:

- Bufory Upload i Readback pozostają zmapowane: procesor pisze do kopii, a backend przed wysłaniem pracy wysyła strony zapisane od poprzedniego razu. Odczyt następuje, gdy GPU skończy.
- Zestawy zasobów są zmienne. Grupy wiązań WebGPU powstają z nich przy rysowaniu, dla układu potoku, który rysuje, i są trzymane w pamięci podręcznej do następnej zmiany zestawu.
- Push constants to blok uniform w grupie 0 z dynamicznym przesunięciem w pierścieniu na klatkę.
- Bariery i układy obrazów nic nie robią. WebGPU śledzi je samo.
- Shadery Direct3D kompiluje FXC (`d3dcompiler_47.dll`, część Windows), nie DXC.

Szczegóły i ograniczenia: `docs/design/rhi.md`.

## Testy

`webgpu_tests` sprawdza adaptery (D3D12, D3D11, Vulkan, WARP), poprawki WGSL, łańcuch wyboru API (Vulkan ukryty przed SDL: wybór automatyczny daje WebGPU, `--rhi=vulkan` kończy się komunikatem) i kompiluje w Dawnie każdy shader silnika; `--wgsl <folder>` dorzuca pliki z testów Shader Graph / VFX Graph. Renderowanie sprawdza `render_tests --gpu <prefiks> --rhi=webgpu` (oraz `webgpu-d3d11`, `webgpu-vulkan`, `webgpu-warp`).

## W przeglądarce (próba)

`packages/me.graphics.webgpu/web` buduje renderer C++ z tym backendem dla przeglądarki (Emscripten, WebGPU przeglądarki przez emdawnwebgpu): sceny testowe silnika, bez C# i sieci. To sprawdzenie, czy renderer i RHI nadają się do przeglądarki, a nie eksport gry. Budowanie: `build.bat web` (wymaga emsdk: `set EMSDK=<folder emsdk>`), potem serwer http w `build\web` (np. `py -m http.server -d build\web`) i `me_web_probe.html` w przeglądarce z WebGPU. `?scene=many` wybiera drugą scenę, `?bench` rysuje bez czekania na odświeżenie ekranu. Wyniki i to, czego jeszcze brakuje do gry w przeglądarce: `docs/design/rhi.md` §13.
