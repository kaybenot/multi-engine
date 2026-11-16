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
