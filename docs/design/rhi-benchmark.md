# Pomiary renderera (RHI)

Punkt odniesienia i pomiary po każdym etapie prac nad RHI ([rhi.md](rhi.md)).

## Metoda

- Program: `build\Release\bin\render_bench.exe` (źródło `packages/me.render.universal/tests/RenderBench.cpp`), Release, 1920×1080, vsync wyłączony, prawdziwe klatki (2 ramki w locie).
- Sceny (stała kamera, stały zegar 1/60 s na klatkę):
  - **simple**: podłoże i 4 bryły, słońce z cieniami, niebo fizyczne, automatyczna ekspozycja, ACES, bloom, TAA,
  - **many**: 6000 obiektów 49 siatek (49 draw calls z instancingiem), 400 świateł punktowych i reflektorów (24 z cieniami), GTAO,
  - **outdoor**: teren 1025² (1 km), ocean, chmury wolumetryczne (jakość 2), mgła wolumetryczna, GTAO, SSR, 300 obiektów,
  - **vfx**: 11 skompilowanych efektów projektu MultiShowcase (`Library/Imported/*.vfxc`) na podłożu, zmierzch.
- CPU: czas `SceneRenderer::render()` (budowanie grafu + nagranie wszystkich passów), mediana z klatek pomiarowych.
- GPU: znaczniki czasu passów grafu; „GPU frame” to mediana sumy passów klatki.
- Obok median: **percentyl 10** (p10) czasu CPU i GPU klatek przebiegu. To koszt klatki, gdy nic nie przeszkadza (inne programy, niższe taktowanie karty); między przebiegami jest kilka razy stabilniejszy niż mediana (np. scena simple: GPU p10 0,835 ± 0,001 ms w 8 przebiegach, mediana 0,78–3,4 ms). Porównania A/B używają p10.
- Obraz: po pomiarze każda scena renderuje stałą sekwencję 90 klatek od tej samej chwili (efekty od początku, bez historii TAA) i zapisuje ostatnią klatkę (`<scena>.ppm`). `--compare <folder>` porównuje je z obrazami wzorcowymi: średnia różnica na kanał ≤ 1,5 (0..255) i ≤ 1% pikseli z różnicą > 24. Dwa przebiegi tej samej wersji: różnica 0 (VFX: 0,04% pikseli, kolejność cząstek z GPU).
- 120 klatek rozgrzewki, 400 klatek pomiaru, 5 przebiegów na przemian (simple, many, outdoor, vfx, simple, ...). Wynik sceny to najlepszy przebieg; obok podane są wszystkie przebiegi (rozrzut).
- Polecenie:

```bat
render_bench.exe --runs 5 --frames 400 --vfx D:\important\MultiShowcase\Library\Imported --out <folder>
```

### Szum pomiaru na tej maszynie

Karta zmienia taktowanie z obciążeniem: przy lekkich scenach sterownik schodzi z P0 (1725 MHz) do P3 (855 MHz), więc wszystkie passy tej samej sceny potrafią być naraz 2–3× wolniejsze (sprawdzone `nvidia-smi` w trakcie pomiaru). Czas CPU też się waha (inne programy na pulpicie). Dlatego:

1. punkt odniesienia jest zachowany jako kopia binariów (`build\rhi-baseline\bin` + `shaders`, z opcją `--shaders`),
2. po każdym etapie stara i nowa wersja są mierzone **naprzemiennie w jednej sesji** (A, B, A, B, ...), a porównuje się najlepsze przebiegi i rozrzut,
3. cel ±2% GPU / ±3% CPU jest sprawdzalny wiarygodnie dopiero przy zablokowanym taktowaniu karty (otwarta sprawa w `rhi.md`).

## Punkt odniesienia (przed etapem 1, commit bc946cb)

GPU: NVIDIA GeForce RTX 3070, sterownik NVIDIA 616.92, Vulkan 1.4.351. Windows 11 Pro 10.0.26200.

| scena | CPU nagranie (ms) | GPU klatka (ms) | CPU przebiegi | GPU przebiegi | passy | draw calls | instancje | trójkąty |
|---|---|---|---|---|---|---|---|---|
| simple | 0.153 | 0.876 | 0.153 / 0.206 / 0.249 / 0.241 / 0.245 | 0.876 / 3.409 / 1.289 / 1.150 / 1.641 | 28 | 1 | 5 | 60 |
| many | 2.807 | 5.956 | 2.932 / 2.807 / 3.142 / 3.197 / 3.070 | 5.974 / 5.956 / 6.966 / 7.004 / 7.019 | 31 | 49 | 6001 | 8687584 |
| outdoor | 0.545 | 3.654 | 0.545 / 0.552 / 0.598 / 0.608 / 0.590 | 5.390 / 4.019 / 4.191 / 3.654 / 4.238 | 45 | 5 | 300 | 62992 |
| vfx | 0.588 | 2.140 | 0.588 / 0.606 / 0.612 / 0.629 / 0.603 | 2.610 / 2.140 / 2.322 / 2.454 / 2.164 | 32 | 16 | 12 | 144 |

Czasy GPU passów (mediana, najlepszy przebieg):

<details><summary>simple: GPU per pass (median, best run)</summary>

```
    Shadows                        0.049 ms
    Sky View                       0.013 ms
    Sky Cubemap                    0.033 ms
    Sky Harmonics                  0.011 ms
    Aerial Perspective             0.005 ms
    Opaque                         0.157 ms
    Camera Motion                  0.040 ms
    Sky                            0.017 ms
    Aerial Perspective (apply)     0.029 ms
    TAA Resolve                    0.226 ms
    Exposure Histogram Clear       0.002 ms
    Exposure Histogram             0.021 ms
    Exposure                       0.004 ms
    Exposure Readback              0.004 ms
    Bloom Prefilter                0.067 ms
    Bloom Down                     0.018 ms
    Bloom Up                       0.129 ms
    Uber Post                      0.052 ms
```
</details>

<details><summary>many: GPU per pass (median, best run)</summary>

```
    Shadows                        2.535 ms
    Sky View                       0.012 ms
    Sky Cubemap                    0.030 ms
    Sky Harmonics                  0.010 ms
    Aerial Perspective             0.011 ms
    Depth Prepass                  0.916 ms
    GTAO                           0.099 ms
    GTAO Blur                      0.087 ms
    Opaque                         1.672 ms
    Camera Motion                  0.043 ms
    Sky                            0.020 ms
    Aerial Perspective (apply)     0.027 ms
    TAA Resolve                    0.206 ms
    Exposure Histogram Clear       0.002 ms
    Exposure Histogram             0.029 ms
    Exposure                       0.003 ms
    Exposure Readback              0.004 ms
    Bloom Prefilter                0.060 ms
    Bloom Down                     0.012 ms
    Bloom Up                       0.123 ms
    Uber Post                      0.051 ms
```
</details>

<details><summary>outdoor: GPU per pass (median, best run)</summary>

```
    Shadows                        0.165 ms
    Sky View                       0.014 ms
    Sky Cubemap                    0.034 ms
    Sky Harmonics                  0.011 ms
    Aerial Perspective             0.013 ms
    Cloud Shadows                  0.040 ms
    Cloud Ambient                  0.048 ms
    Clouds                         0.343 ms
    Fog Inject                     0.116 ms
    Fog Integrate                  0.045 ms
    Water Spectrum                 0.059 ms
    Water Waves                    0.007 ms
    Water Slopes                   0.002 ms
    Depth Prepass                  0.047 ms
    GTAO                           0.093 ms
    GTAO Blur                      0.110 ms
    SSR                            0.155 ms
    Opaque                         0.897 ms
    Camera Motion                  0.043 ms
    Sky                            0.029 ms
    Clouds (apply)                 0.034 ms
    Water Background               0.065 ms
    Water                          0.261 ms
    Aerial Perspective (apply)     0.031 ms
    Fog                            0.052 ms
    SSR History                    0.036 ms
    TAA Resolve                    0.229 ms
    Exposure Histogram Clear       0.002 ms
    Exposure Histogram             0.025 ms
    Exposure                       0.004 ms
    Exposure Readback              0.005 ms
    Bloom Prefilter                0.068 ms
    Bloom Down                     0.018 ms
    Bloom Up                       0.135 ms
    Uber Post                      0.054 ms
```
</details>

<details><summary>vfx: GPU per pass (median, best run)</summary>

```
    VFX Simulation                 0.107 ms
    Shadows                        0.087 ms
    Sky View                       0.018 ms
    Sky Cubemap                    0.045 ms
    Sky Harmonics                  0.014 ms
    Aerial Perspective             0.017 ms
    VFX Lights & Sort              0.605 ms
    Opaque                         0.240 ms
    Camera Motion                  0.055 ms
    Sky                            0.037 ms
    Aerial Perspective (apply)     0.040 ms
    VFX Depth                      0.033 ms
    Transparent                    0.042 ms
    TAA Resolve                    0.297 ms
    Exposure Histogram Clear       0.003 ms
    Exposure Histogram             0.025 ms
    Exposure                       0.005 ms
    Exposure Readback              0.006 ms
    Bloom Prefilter                0.091 ms
    Bloom Down                     0.025 ms
    Bloom Up                       0.178 ms
    Uber Post                      0.071 ms
```
</details>

Obrazy ostatniej klatki każdej sceny (`simple.ppm`, `many.ppm`, `outdoor.ppm`, `vfx.ppm`) są w `build\bench-baseline\` i służą jako obrazy wzorcowe testów obrazem w etapie 2.

## Etap 1: Vulkan 1.2 z rozszerzeniami (A = punkt odniesienia, B = etap 1)

`scripts\render-bench-ab.ps1 -Rounds 4`, A i B na przemian w jednej sesji, p10 (najlepszy z 4 przebiegów). Etap 1 nie zmienia kodu wykonywanego w klatce (tylko wybór urządzenia i włączane funkcje), więc różnice to szum.

Vulkan 1.3 (B na tym samym urządzeniu co A):

| scena | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.132 | 0.128 | -3.0% | 0.835 | 0.835 | +0.0% |
| many | 2.654 | 2.578 | -2.9% | 5.843 | 5.843 | +0.0% |
| outdoor | 0.486 | 0.479 | -1.4% | 4.072 | 4.123 | +1.3% |
| vfx | 0.512 | 0.503 | -1.8% | 1.508 | 1.970 | (szum VFX, przebiegi A: 1.51–2.34) |

Ścieżka 1.2 (B z `ME_VULKAN_MAX_API=1.2`: dynamic rendering i synchronization2 z rozszerzeń KHR):

| scena | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.132 | 0.133 | +0.8% | 0.837 | 0.836 | -0.1% |
| many | 2.666 | 2.660 | -0.2% | 5.814 | 5.938 | +2.1% (przebiegi A: 5.81–5.97) |
| outdoor | 0.487 | 0.488 | +0.2% | 4.420 | 4.400 | -0.5% |
| vfx | 0.498 | 0.505 | +1.4% | 2.128 | 2.156 | +1.3% |

Obrazy (`--compare` z obrazami punktu odniesienia): na 1.3 i na 1.2 wszystkie sceny „same”, średnia różnica 0.000 (VFX 0.04–0.08, 0.03–0.10% pikseli: kolejność cząstek).

## Etap 2: warstwa RHI, cały renderer na RHI (A = punkt odniesienia, B = etap 2)

`scripts\render-bench-ab.ps1 -Rounds 6`, p10, najlepszy z 6 przebiegów. CPU w B to zapis listy poleceń (`SceneRenderer::render`) **plus** jej tłumaczenie na `vkCmd*` w backendzie (`Device::lastTranslateMs()`, przy wysłaniu klatki) — razem to, co kosztowało samo `render()` w A. Tłumaczenie obejmuje też pusty pass UI (ImGui), którego A nie mierzyło.

| scena | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.128 | 0.130 | +1.6% | 0.784 | 0.784 | +0.0% |
| many | 2.637 | 2.644 | +0.3% | 5.807 | 5.832 | +0.4% |
| outdoor | 0.485 | 0.487 | +0.4% | 2.991 | 3.063 | +2.4% (przebiegi A: 2.99–4.84) |
| vfx | 0.506 | 0.520 | +2.8% | 1.360 | 1.405 | +3.3% (przebiegi A: 1.36–5.48) |

- CPU w granicach ±3%. VFX (+2.8%) jest najbliżej granicy: symulacja cząstek to wiele małych poleceń (dispatch, bariery, push constants), więc koszt zapisu do listy jest tu najbardziej widoczny. Pozostaje pod obserwacją w kolejnych etapach.
- GPU: polecenia wysyłane do GPU są te same (te same `vkCmd*` w tej samej kolejności, obrazy identyczne), więc różnice to szum; przy scenach „outdoor” i „vfx” przebiegi samego A różnią się 1.6–4×.
- Obrazy (`--compare`): simple, many, outdoor — różnica 0.000; vfx 0.079 (0.08% pikseli, kolejność cząstek).
- Pierwszy pomiar etapu 2 mierzył tylko zapis listy i pokazywał −50…−75% CPU — to było porównanie nieuczciwe (tłumaczenie poza pomiarem), dlatego dodane `lastTranslateMs()`.

## Etap 3: poziom Compat (A = punkt odniesienia, B = etap 3)

### Full

`scripts\render-bench-ab.ps1 -Rounds 6 -Frames 400 -Vfx D:\important\MultiShowcase\Library\Imported`, p10, najlepszy z 6 przebiegów.

| scena | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.126 | 0.128 | +1.6% | 0.805 | 0.799 | -0.7% |
| many | 2.561 | 2.614 | +2.1% | 5.905 | 5.947 | +0.7% |
| outdoor | 0.387 | 0.388 | +0.3% | 2.852 | 2.873 | +0.7% |
| vfx | 0.404 | 0.415 | +2.7% | 1.373 | 1.373 | +0.0% |

- Wszystko w granicach ±3% CPU i ±2% GPU. Ścieżka Full nie zmieniła się w etapie 3 (te same shadery: `ME_TIER_COMPAT=0`; limity i wiązania 16 / 17 VFX tylko na Compat), więc różnice CPU to rozrzut przebiegów (many B: 2.61–2.79).
- Obrazy: etap 3 i punkt odniesienia z tą samą liczbą klatek pomiaru — simple 0.000, many 0.000, outdoor 0.006, vfx 0.010 (0.01% pikseli, kolejność cząstek). Uwaga: obraz końcowy `render_bench` zależy od `--frames` (stan sceny po pomiarze, np. adaptacja ekspozycji, wpływa na sekwencję obrazu), więc obrazy porównuje się tylko między przebiegami z tym samym `--frames`. Efekty MultiShowcase zostały w tym etapie przekompilowane przez edytor (nowa biblioteka shaderów), stąd inne obrazy niż zapisane w `build\img-stage2`.

### Compat na tej samej karcie

`render_bench --runs 3 --frames 400 --vfx ...`, p10 (ms), najlepszy z 3 przebiegów. „Compat” = `--tier=compat` (karta 1.3: dynamic rendering, synchronization2, limity Compat); „Compat 1.1” = `ME_VULKAN_MAX_API=1.1` (render passy z pamięci podręcznej, klasyczne bariery, SPIR-V 1.3).

| scena | Full CPU | Full GPU | Compat CPU | Compat GPU | Compat 1.1 CPU | Compat 1.1 GPU | passy Full / Compat |
|---|---|---|---|---|---|---|---|
| simple | 0.131 | 0.791 | 0.126 | 0.760 | 0.126 | 0.768 | 28 / 28 |
| many | 2.650 | 5.971 | 2.441 | 4.380 | 2.491 | 4.382 | 31 / 28 |
| outdoor | 0.392 | 2.940 | 0.357 | 2.096 | 0.360 | 2.110 | 45 / 40 |
| vfx | 0.420 | 1.379 | 0.416 | 1.342 | 0.424 | 1.345 | 32 / 32 |

- Compat oszczędza GPU tam, gdzie są drogie efekty: many −27% (bez GTAO i prepassu, 2 kaskady zamiast 4), outdoor −29% (chmury jakość 1, mgła 16 px / 32 plastry, bez GTAO / SSR, woda jakość 1).
- Ścieżka 1.1 kosztuje tyle samo co Compat z dynamic rendering: GPU w granicach 1%, CPU (z tłumaczeniem listy) +0–2% (wyszukanie render passa i framebuffera w pamięci podręcznej przy każdym passie).
- Poprawność: `render_tests --gpu --validation` na `ME_VULKAN_MAX_API=1.1` i na warstwie Khronos Profiles (`VP_LUNARG_desktop_baseline_2022`): 0 błędów walidacji, obrazy ścieżki 1.1 bez limitów identyczne z Full co do piksela (sprawdzone przed dodaniem limitów); z limitami testy sprawdzają, że GTAO / SSR nie działają i są 2 kaskady. `render_tests --vfx` (15 efektów, w tym Position: Mesh) na 1.1: 0 błędów walidacji, obrazy różnią się od Full o ≤ 0.62% pikseli (kolejność cząstek).

Polecenia testów na warstwie Profiles:

```bat
set VK_LAYER_PATH=D:\Apps\VulkanSDK\Bin
set VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_profiles
set VK_KHRONOS_PROFILES_PROFILE_FILE=D:\Apps\VulkanSDK\Config\VK_LAYER_KHRONOS_profiles\VP_LUNARG_desktop_baseline.json
set VK_KHRONOS_PROFILES_PROFILE_NAME=VP_LUNARG_desktop_baseline_2022
set VK_KHRONOS_PROFILES_SIMULATE_CAPABILITIES=SIMULATE_API_VERSION_BIT,SIMULATE_FEATURES_BIT,SIMULATE_PROPERTIES_BIT,SIMULATE_EXTENSIONS_BIT,SIMULATE_FORMATS_BIT
render_tests.exe --gpu out\p11 --validation
```

## Etap 4: backend WebGPU (A = punkt odniesienia, B = etap 4)

### Full (Vulkan)

`scripts\render-bench-ab.ps1 -Rounds 6 -Frames 400 -Vfx D:\important\MultiShowcase\Library\Imported`, p10, najlepszy z 6 przebiegów.

| scena | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.128 | 0.129 | +0.8% | 0.800 | 0.799 | -0.1% |
| many | 2.614 | 2.631 | +0.7% | 5.880 | 5.918 | +0.6% |
| outdoor | 0.389 | 0.387 | -0.5% | 2.853 | 2.872 | +0.7% |
| vfx | 0.400 | 0.417 | +4.2% | 1.366 | 1.376 | +0.7% |

- GPU w granicach ±2%, CPU w granicach ±3% poza sceną vfx. Dodatkowo 6 par A/B samej sceny vfx: A 0.400–0.409 ms, B 0.413–0.430 ms (najlepsze +3.2%). Wartości B są takie same jak w pomiarze etapu 3 (0.415–0.422 ms), a ścieżka Full nie zmieniła się w tym etapie (`AppWindow` woła backend dwa razy na klatkę, shadery Full są te same). Odchylenie od punktu odniesienia to narzut zapisu listy poleceń z etapu 2 przy setkach małych poleceń symulacji (tam +2.8%), dziś wyższy, bo A wypadło szybciej. Przypadek graniczny: do ponownego sprawdzenia przy zablokowanym taktowaniu (otwarta sprawa w `rhi.md`).
- Obrazy etapu 4 wobec etapu 3 (ta sama liczba klatek): simple 0.000, many 0.000, outdoor 0.006, vfx 0.005 (kolejność cząstek).

### WebGPU wobec Vulkana Compat

`render_bench --runs 3 --frames 400 --vfx <15 efektów vfx_graph_tests>`, p10 (ms), najlepszy z 3 przebiegów. Scena vfx używa tu efektów z testów (mają warianty WGSL), więc nie porównuje się z tabelą Full. D3D11 w Dawnie nie ma zapytań czasu (GPU: brak).

| scena | Vulkan Compat CPU | GPU | WebGPU D3D12 CPU | GPU | WebGPU D3D11 CPU | WebGPU Vulkan CPU | GPU |
|---|---|---|---|---|---|---|---|
| simple | 0.127 | 0.810 | 0.342 | 1.114 | 0.221 | 0.272 | 0.786 |
| many | 2.433 | 4.532 | 2.727 | 6.029 | 2.543 | 2.642 | 4.850 |
| outdoor | 0.360 | 2.093 | 0.681 | 3.604 | 0.520 | 0.598 | 2.753 |
| vfx | 0.438 | 1.296 | 1.471 | 2.359 | 1.027 | 2.589 | 1.966 |

- WebGPU kosztuje więcej CPU (tłumaczenie na WebGPU + walidacja w Dawnie przy każdym poleceniu) i GPU (D3D12: shadery przez FXC, kopie argumentów pośrednich, blok push jako uniform). Najwięcej przy VFX: setki małych dispatchy, z których każdy pośredni kończy pass compute (otwarta sprawa w `rhi.md`).
- Poprawność: `render_tests --gpu --vfx` na D3D12, D3D11, Vulkanie przez Dawna i WARP: 755–757 sprawdzeń, 0 niezaliczonych, 0 błędów WebGPU; obrazy D3D12 wobec Vulkana Compat: średnia różnica ≤ 0.31 (0..255), najwyżej 0.23% pikseli z różnicą > 8 (woda).

## Etap 5: wybór backendu (A = punkt odniesienia, B = etap 5)

Etap 5 zmienia tylko start (`AppWindow::init`, wybór adaptera WebGPU), nie pętlę klatki. Pomiar sprawdza, że Full się nie zmienił.

`scripts\render-bench-ab.ps1 -Rounds 6 -Frames 400 -Vfx D:\important\MultiShowcase\Library\Imported`, p10, najlepszy z 6 przebiegów.

| scena | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.128 | 0.129 | +0.8% | 0.799 | 0.798 | -0.1% |
| many | 2.631 | 2.623 | -0.3% | 5.926 | 5.974 | +0.8% |
| outdoor | 0.392 | 0.392 | +0.0% | 2.877 | 2.877 | +0.0% |
| vfx | 0.404 | 0.414 | +2.5% | 1.373 | 1.380 | +0.5% |

- Wszystkie sceny w granicach ±2% GPU / ±3% CPU (vfx: B 0.414–0.424 ms, jak w etapach 3 i 4).

### Paczka gry

Kopia projektu MultiShowcase, build przez edytor (Debug):

| | pliki | Dawn | `.wgsl` |
|---|---|---|---|
| bez pakietu `me.graphics.webgpu` | bez zmian | brak | 0 |
| z pakietem | + `webgpu_dawn.dll` (10 838 016 B), `me.graphics.webgpu.dll` | jest | 75 |

- `dumpbin /dependents` na wszystkich 236 plikach .exe / .dll builda z pakietem: żaden nie importuje `vulkan-1.dll`.
- Klient z `SDL_VULKAN_LIBRARY=me-no-vulkan-here.dll` (SDL nie znajduje Vulkana, jak bez Vulkan Runtime): `graphics: WebGPU (D3D12) on NVIDIA GeForce RTX 3070, tier Compat (...); chosen by: fallback: Vulkan: cannot open a window for it (...): no Vulkan driver on this computer`; menu gry i scena rysują się (234 FPS w Debug).
- `graphics.api = webgpu` w `prefs.json` gracza: WebGPU D3D12, „chosen by: the player's setting”; drugi klient z `--rhi=vulkan` w tym samym czasie: Vulkan 1.3 Full. `fullTier: false` w ustawieniach Rendering: Vulkan, poziom Compat („Project Settings > Rendering > Full tier off”).

## Etap 6: renderer w przeglądarce

Próba `packages/me.graphics.webgpu/web` (`build.bat web`, Emscripten 7.0.0, emdawnwebgpu v20261113.214538, `-O3`, `-sASYNCIFY`) w Chromium 156 na tej samej karcie (RTX 3070), canvas 1280×720, `?bench` (klatki bez czekania na odświeżenie), średnia z 30 klatek po rozgrzaniu. Poziom Compat.

| scena | klatka | CPU `SceneRenderer::render` | CPU tłumaczenie | GPU |
|---|---|---|---|---|
| simple | 1.93 ms | 0.09 ms | 0.26 ms | 0.67 ms |
| many | 6.98 ms | 3.95 ms | 0.38 ms | 4.50 ms |

- Nie porównuje się wprost z tabelami desktopowymi (inna rozdzielczość, średnia zamiast p10, inny kompilator i środowisko). Rząd wielkości: nagrywanie sceny many w wasm ok. 1,5× dłużej niż natywnie na WebGPU D3D12 (2.73 ms p10 w 1920×1080, etap 4).
- 0 błędów WebGPU w obu scenach. Rozmiar: wasm 3.0 MB (1.05 MB gzip), js 232 KB, shadery 0.5 MB.
- Desktop po zmianach etapu 6 (`init()` z limitami poziomu, zapasowe zapytanie znaczników czasu): `render_tests --gpu` na Vulkanie Compat i WebGPU D3D12: 706 sprawdzeń, 0 niezaliczonych; Vulkan Full: 707, tylko znany test GTAO (`rhi.md`, otwarte sprawy). Ścieżka Full bez zmian (limity działają tylko na Compat).

## Etap 7: pełny zestaw


### Full (Vulkan): główne kryterium (A = punkt odniesienia, B = etap 7)

`scriptsender-bench-ab.ps1 -Rounds 6 -Frames 400 -Vfx D:importantMultiShowcaseLibraryImported`, p10, najlepszy z 6 przebiegów (przebieg powtórzony: w pierwszym w tle działała próba w przeglądarce, a taktowanie karty skakało, np. vfx GPU 1.8–5.2 ms w jednej wersji).

| scena | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.132 | 0.129 | -2.3% | 0.835 | 0.829 | -0.7% |
| many | 2.634 | 2.598 | -1.4% | 5.853 | 5.838 | -0.3% |
| outdoor | 0.400 | 0.399 | -0.3% | 2.878 | 2.881 | +0.1% |
| vfx | 0.401 | 0.418 | +4.2% | 1.374 | 1.381 | +0.5% |

- GPU we wszystkich scenach w ±2%. CPU w ±3% poza sceną vfx: +4.2% tutaj, +2.5% w etapie 5, +4.2% w etapie 4 (wartości B 0.414–0.424 ms od etapu 3, A 0.400–0.409 ms). To narzut zapisu listy poleceń RHI przy setkach małych poleceń symulacji cząstek (etap 2), nie zmiana z etapów 4–7; przypadek graniczny opisany w otwartych sprawach `rhi.md`.

### Wszystkie kombinacje

`render_bench --runs 3 --frames 400 --vfx <efekty MultiShowcase skompilowane ponownie z wariantem WGSL>` z `--tier=compat`, `ME_VULKAN_MAX_API=1.1`, `--rhi=webgpu`, `--rhi=webgpu-d3d11`; p10 (ms), najlepszy z 3 przebiegów, 1920×1080, RTX 3070. Scena vfx ma tu te same 11 efektów co tabela Full. D3D11 w Dawnie nie ma zapytań czasu (GPU: brak).

| scena | Vulkan Compat CPU | GPU | Vulkan Compat 1.1 CPU | GPU | WebGPU D3D12 CPU | GPU | WebGPU D3D11 CPU |
|---|---|---|---|---|---|---|---|
| simple | 0.128 | 0.812 | 0.136 | 0.812 | 0.347 | 1.114 | 0.248 |
| many | 2.444 | 4.426 | 2.528 | 4.450 | 2.708 | 6.029 | 2.559 |
| outdoor | 0.455 | 2.331 | 0.457 | 2.300 | 0.713 | 3.408 | 0.556 |
| vfx | 0.509 | 1.791 | 0.525 | 1.804 | 1.307 | 2.228 | 0.986 |

### Testy obrazem

`render_bench --compare`: średnia różnica na kanał (0..255) i odsetek pikseli różniących się o więcej niż 24; próg: ≤ 1.5 i ≤ 1%.

| porównanie | simple | many | outdoor | vfx |
|---|---|---|---|---|
| Vulkan Full (etap 7) wobec punktu odniesienia | 0.000 / 0% | 0.020 / 0% | 0.027 / 0% | 0.251 / 0.345% |
| Vulkan Compat 1.1 wobec Vulkan Compat | 0.000 / 0% | 0.002 / 0% | 0.005 / 0% | 0.058 / 0.053% |
| WebGPU D3D12 wobec Vulkan Compat | 0.034 / 0.004% | 0.175 / 0.002% | 0.049 / 0.002% | 0.951 / 0.912% |
| WebGPU D3D11 wobec Vulkan Compat | 0.034 / 0.004% | 0.175 / 0.002% | 0.049 / 0.002% | 0.282 / 0.290% |

Wszystkie w tolerancji (VFX: kolejność cząstek z GPU). Poza tym `render_tests --gpu` (z obrazami i sprawdzeniami pikseli): Vulkan Full 707 sprawdzeń (1 niezaliczone: znany test GTAO z punktu odniesienia), Vulkan Compat 706 / 0, WebGPU D3D12 706 / 0, WebGPU D3D11 706 / 0; `--vfx` na wszystkich adapterach WebGPU w etapie 4.

### Tryb gry: dwóch klientów na różnych API

Build kopii MultiShowcase (z pakietem WebGPU, bez logowania me.auth, żeby klienci weszli bez klikania), serwer dedykowany i dwóch klientów z `--connect 127.0.0.1:7777`: jeden `--rhi=vulkan` (Vulkan 1.3, Full), drugi `--rhi=webgpu-d3d11` (WebGPU D3D11, Compat). Oba weszły do gry na tej samej mapie i widzą się nawzajem (nazwa drugiego gracza nad postacią); obraz obu zgodny. Klientów uruchomił też edytor (Build Settings → Grafika klientów: każdy z własną flagą `--rhi`).
