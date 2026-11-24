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

## Etapy 1–2: etykiety, nazwy, metadane, przechwytywanie (bez przechwytywania w klatce)

Trzy wersje na przemian w jednej sesji (A, B, C, A, B, C, A, B, C), po 2 przebiegi × 300 klatek, najlepszy p10 z 6 przebiegów każdej wersji:

- **A**: punkt odniesienia (`build\prof-baseline`),
- **B**: nowa wersja, urządzenie jak w grze (bez `--debug-markers`, bez `--frame-capture`): etykieta wokół każdego passa w liście poleceń (backend ją pomija), rejestr obiektów RHI (nazwy, opisy, refleksja przy tworzeniu), pomiar wszystkich grafów, `objectTag` sprawdzane przy każdym draw,
- **C**: nowa wersja z ustawieniami urządzenia edytora: `VK_EXT_debug_utils` (etykiety i nazwy w sterowniku) i `TransferSrc` w każdej teksturze i buforze.

| scena | CPU p10 A | CPU p10 B | Δ B | CPU p10 C | GPU p10 A | GPU p10 B | Δ B | GPU p10 C | Δ C |
|---|---|---|---|---|---|---|---|---|---|
| simple | 0.142 | 0.138 | −2.8% | 0.141 | 0.817 | 0.736 | −9.9% | 0.732 | −10.4% |
| many | 2.548 | 2.573 | +1.0% | 2.594 | 5.011 | 5.009 | 0.0% | 5.037 | +0.5% |
| outdoor | 0.531 | 0.451 | −15.1% | 0.517 | 2.942 | 2.881 | −2.1% | 2.892 | −1.7% |
| vfx | 0.552 | 0.477 | −13.6% | 0.536 | 1.359 | 1.318 | −3.0% | 1.294 | −4.8% |
| interior | 0.283 | 0.222 | −21.6% | 0.280 | 1.297 | 1.241 | −4.3% | 1.239 | −4.5% |
| forest | 4.751 | 4.757 | +0.1% | 4.610 | 2.261 | 2.201 | −2.7% | 2.203 | −2.6% |
| crowd | 0.780 | 0.809 | +3.7% | 0.816 | 2.320 | 2.275 | −1.9% | 2.258 | −2.7% |

Wniosek: bez przechwytywania czasy są w granicach szumu tej maszyny (rozrzut tej samej wersji między przebiegami sięga 20%, np. A interior 0.283–0.359 ms). Jedyny wynik ponad ±3% CPU to crowd (+3,7%, 29 µs): scena z 2015 draw callami i 44 kafelkami atlasu (etykieta na kafelek); do sprawdzenia w pomiarze końcowym (etap 10) przy większej liczbie przebiegów. GPU: etykiety w sterowniku i `TransferSrc` (wersja C) nie zmieniają czasu GPU.

Pierwsza wersja rejestru (blokada i mapa przy każdym `allocateSet` / `updateSet`, także dla zestawów z pul per klatka) kosztowała do +10% CPU w scenach z wieloma małymi passami (interior, vfx); obecna sprawdza bez blokady, czy pula jest trwała albo czy trwa przechwycenie (`DebugRegistry::recordsPool`), a `updateSet` zaraz po `allocateSet` nie dotyka rejestru.

### Przechwycenie

`frame_capture_tests`, scena simple ze wszystkimi efektami (SSGI, SSR, GTAO, contact shadows, mgła wolumetryczna, DOF, motion blur), 640×360: 42 passy, 51 zasobów, 79 migawek, 265,9 MB pamięci GPU na migawki (głównie mapy cieni: kaskady 4 × 2048² i atlas 4096² w stanie z początku klatki, po każdej kaskadzie i po passie). Migawka „Camera Output” po ostatnim passie jest identyczna bajt w bajt z obrazem widoku. Po zwolnieniu przechwycenia liczba obiektów RHI wraca do stanu sprzed (tekstury 75 → 75, bufory 150 → 150).

## Etap 8: statystyki w grze i wykresy

- **Zawsze włączone statystyki**: `perf::frame()` z 32 metrykami (wbudowane i jedna testowa) kosztuje **0,12 µs** na klatkę (`engine_tests`, test „performance”, 2000 klatek, Release); zapis metryk przez źródła (`set` / `add`, kilkanaście atomowych zapisów na klatkę) i jedno wywołanie C# (sterta, GC) są poniżej 1 µs. Budżet: 50 µs.
- **Obserwowane strefy bez obserwacji**: żadnego dodatkowego odbiorcy (`profiling::sink()` zostaje `nullptr`, sprawdzane w teście), koszt strefy bez zmian.
- **Wykresy**: trzy wykresy pełnej nakładki (słupki 240 wartości z progami, słupki skumulowane 3 × 240 z legendą, linia 240) w 1080p: **0,089 ms CPU** na klatkę na budowanie geometrii (`chart_tests`, 300 klatek). Koszt GPU i całej nakładki w grze: pomiar w etapie 10.

