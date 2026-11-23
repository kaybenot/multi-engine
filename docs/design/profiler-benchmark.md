# Pomiary: Frame Debugger, profiler, API wydajności

Pomiary do prac z [profiler-frame-debugger.md](profiler-frame-debugger.md).

## Metoda

- Program: `build\Release\bin\render_bench.exe` (opis w [rhi-benchmark.md](rhi-benchmark.md)): sceny simple, many, outdoor, vfx (efekty MultiShowcase: `--vfx D:\important\MultiShowcase\Library\Imported`), interior, forest, crowd; 1920×1080, Release, vsync wyłączony, 2 ramki w locie, stała kamera i stały zegar.
- CPU: czas `SceneRenderer::render()` (budowanie grafu + nagranie passów). GPU: suma znaczników czasu passów.
- Porównanie: najlepszy przebieg i percentyl 10 (p10), bo karta zmienia taktowanie (opis szumu w [rhi-benchmark.md](rhi-benchmark.md)). Wersja odniesienia jest zachowana jako kopia binariów w `build\prof-baseline` (`bin` + `shaders`), a po każdym etapie obie wersje są mierzone na przemian w jednej sesji.
- Cel: bez nagrywania i bez przechwytywania ±3% CPU i ±2% GPU (p10); zawsze włączone statystyki (etap 8): ≤ 0,05 ms CPU na klatkę.

## Punkt odniesienia (etap 0, commit 37db309)

GPU: NVIDIA GeForce RTX 3070, sterownik NVIDIA 616.92, Vulkan 1.3 (poziom Full). Windows 11 Pro 10.0.26200. `render_bench --runs 3 --frames 300 --vfx ...`.

| scena | CPU nagranie (ms) | GPU klatka (ms) | CPU przebiegi | GPU przebiegi | passy | draw calls | CPU p10 (ms) | GPU p10 (ms) |
|---|---|---|---|---|---|---|---|---|
| simple | 0.281 | 1.038 | 0.290 / 0.281 / 0.286 | 1.086 / 1.038 / 1.065 | 31 | 1 | 0.197 | 0.999 |
| many | 4.265 | 5.664 | 4.567 / 4.384 / 4.265 | 5.664 / 7.108 / 7.135 | 34 | 49 | 3.450 | 4.978 |
| outdoor | 0.657 | 2.974 | 0.772 / 0.657 / 0.663 | 2.974 / 3.581 / 3.438 | 49 | 5 | 0.559 | 2.939 |
| vfx | 0.765 | 1.652 | 0.876 / 0.765 / 0.824 | 1.652 / 1.868 / 1.712 | 35 | 16 | 0.539 | 1.581 |
| interior | 0.420 | 1.578 | 0.426 / 0.421 / 0.420 | 1.578 / 1.856 / 1.765 | 34 | 1 | 0.301 | 1.498 |
| forest | 6.299 | 2.669 | 6.299 / 6.567 / 6.590 | 2.669 / 3.060 / 2.964 | 34 | 2 | 5.099 | 2.275 |
| crowd | 0.994 | 2.353 | 1.274 / 0.994 / 1.016 | 2.353 / 2.723 / 2.695 | 36 | 201 | 0.876 | 2.325 |

Rozrzut między przebiegami (np. many GPU 5.66–7.14 ms) jest większy niż cel ±2%, więc porównania A/B robi się naprzemiennie i na p10.
