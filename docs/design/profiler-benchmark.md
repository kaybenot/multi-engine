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


## Etap 10: pomiar końcowy

Ta sama maszyna i metoda co w punkcie odniesienia (`render_bench`, sceny simple … crowd z MultiShowcase, 2 przebiegi × 300 klatek, **trzy rundy na przemian** A / B / P / R / S, mediana z rund wartości p10). CPU = nagranie klatki przez renderer + tłumaczenie listy poleceń (i dla P / R / S: `perf::frame()` + `SceneRenderer::reportPerformance`). Wersje:

- **A**: punkt odniesienia (commit 37db309, `build/prof-baseline`),
- **B**: obecna wersja, jak gra bez profilera i bez przechwytywania,
- **P**: B + statystyki zawsze włączone tak jak w kliencie (`--perf`),
- **R**: P + nagrywanie profilera (strefy, liczniki, tor GPU z grupami etykiet; `--profile`),
- **S**: R + próbkowanie C++ 1 kHz (`--sample`).

| scena | CPU A | CPU B | Δ B | CPU P | Δ P−B | CPU R | Δ R−B | CPU S | Δ S−B | GPU A | GPU B | Δ B | GPU R | Δ R−B |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| simple | 0.171 | 0.169 | −1.2% | 0.169 | +0 µs | 0.177 | +8 µs | 0.180 | +11 µs | 0.921 | 0.850 | −7.7% | 0.848 | −0.2% |
| many | 2.494 | 2.472 | −0.9% | 2.466 | −6 µs | 2.500 | +28 µs | 2.556 | +84 µs | 5.853 | 5.764 | −1.5% | 5.714 | −0.9% |
| outdoor | 0.492 | 0.490 | −0.4% | 0.497 | +7 µs | 0.529 | +39 µs | 0.533 | +43 µs | 5.002 | 4.980 | −0.4% | 4.847 | −2.7% |
| vfx | 0.531 | 0.525 | −1.1% | 0.531 | +6 µs | 0.575 | +50 µs | 0.571 | +46 µs | 5.384 | 5.139 | −4.6% | 5.066 | −1.4% |
| interior | 0.267 | 0.264 | −1.1% | 0.265 | +1 µs | 0.291 | +27 µs | 0.294 | +30 µs | 5.670 | 5.422 | −4.4% | 5.381 | −0.8% |
| forest | 4.503 | 4.534 | +0.7% | 4.509 | −25 µs | 4.577 | +43 µs | 5.105 | +571 µs | 4.032 | 4.036 | +0.1% | 3.783 | −6.3% |
| crowd | 0.800 | 0.787 | −1.6% | 0.799 | +12 µs | 0.851 | +64 µs | 0.855 | +68 µs | 4.024 | 4.066 | +1.0% | 3.768 | −7.3% |

(GPU tej maszyny w tej sesji pracował wolniej niż przy pomiarze odniesienia — wyższe wartości bezwzględne w obu wersjach; porównanie jest między rundami na przemian.)

Wnioski:

- **Bez nagrywania i bez przechwytywania** CPU −1,6…+0,7%, GPU −7,7…+1,0% względem punktu odniesienia: w granicach szumu (±3% CPU, ±2% GPU, a zmiany w dół to szum). Wynik +3,7% CPU w scenie crowd z pomiaru po etapie 2 się nie powtórzył (−1,6%).
- **Statystyki zawsze włączone** (`perf::frame()` i raport renderera): różnica P−B od −25 do +12 µs, czyli w szumie pomiaru; osobny pomiar w `engine_tests` daje **0,12 µs** na `perf::frame()` przy 32 metrykach. Budżet 50 µs spełniony z dużym zapasem.
- **Strefa** (`engine_tests`, 200 tys. stref): **2,0 ns** bez odbiorcy, **102 ns** podczas nagrywania.
- **Nagrywanie** (R−B): **+8…+64 µs na klatkę**, czyli 0,9–10% samego nagrywania renderingu w tych scenach (najwięcej przy wielu małych passach: interior, vfx). Względem całej klatki CPU edytora w MultiShowcase (CPU głównego wątku 2,8 ms w trybie gry, `profiler_record` z etapu 6) to ≤ 2,3%: w budżecie 5%. Tor GPU nie zmienia czasu GPU (R−B od −7,3 do −0,2%: szum).
- **Próbkowanie C++** (S−R): −4…+56 µs w pozostałych scenach, **+528 µs (12%) w scenie forest** (4,5 ms CPU na klatkę, 4–5 próbek wątku głównego na klatkę). Wstrzymanie wątku i odczyt kontekstu kosztują w Windows dziesiątki do setek µs, gdy wątek mocno pracuje; dlatego próbkowanie jest opcją do włączenia na czas szukania problemu (opis w oknie podaje 5–12%).
- **Głębokie profilowanie C#**: każda metoda skryptu kosztuje bez nagrywania jedno wywołanie `ProfileActive` (wskaźnik funkcji, kilka ns), a podczas nagrywania strefę (~100 ns) i odczyt `GC.GetAllocatedBytesForCurrentThread`; skrypt z 10 tys. wywołań metod na klatkę zwalnia więc o ok. 1 ms tylko podczas nagrywania. Nigdy nie trafia do buildu gry.
- **Wykresy nakładki**: 3 wykresy pełnej nakładki (240 wartości) **0,089 ms CPU** na klatkę (`chart_tests`); budżet 0,2 ms. Koszt GPU (kilka tysięcy trójkątów w passie UI) nie jest mierzony: pass UI nie ma znaczników czasu (Otwarte sprawy).

### Przechwycenie klatki (1920×1080, wszystkie efekty, `frame_capture_tests --costs`)

| backend | AA | czas | migawki | pamięć GPU migawek |
|---|---|---|---|---|
| Vulkan Full | TAA | 0,07 s | 84 | 692 MB |
| Vulkan Full | MSAA 4× | 0,09 s | 87 | 859 MB |
| Vulkan Compat | TAA | 0,06 s | 81 | 535 MB |
| Vulkan Compat | MSAA 4× | 0,08 s | 85 | 717 MB |
| WebGPU (D3D12) | TAA | 0,05 s | 78 | 448 MB |
| WebGPU (D3D12) | MSAA 4× | 0,06 s | 82 | 622 MB |
| WebGPU (D3D11) | TAA | 0,04 s | 78 | 448 MB |
| WebGPU (D3D11) | MSAA 4× | 0,05 s | 82 | 622 MB |

Czas: od żądania do kompletnego przechwycenia (klatka z kopiami). Cel ≤ 2 s spełniony; limit pamięci (1,5 GB) nie został przekroczony w żadnej konfiguracji. Migawki bez kopii (12–15) to zasoby bez zawartości na początku klatki i bufory odczytu CPU; na WebGPU dodatkowo tekstury MSAA, których WebGPU nie kopiuje (podgląd po resolve).

## Stabilność i okna (zadanie „Frame Debugger i Profiler: stabilność, struktura, wygoda”)

Środowisko tych pomiarów: kontener Linux bez GPU — Vulkan przez llvmpipe (Mesa 25.2, LLVM 20, 4 rdzenie), warstwa walidacji Khronos, build Debug, `frame_capture_tests` w oknie 640×360 (Xvfb). Wartości bezwzględne nie są porównywalne z RTX 3070 z punktu odniesienia; porównania przed / po są robione w tym samym środowisku. Pomiar czasu klatki na maszynie odniesienia (Windows, `render_bench`, A/B na przemian) trzeba powtórzyć tam: procedura jak w „Etap 10”.

### Etap 0: odniesienie (commit 262d639)

| co | wynik |
|---|---|
| odtworzenie passa do ostatniego polecenia (42 passy, scena simple, wszystkie efekty) | średnio 32,5 ms, najdłużej 145 ms, z oczekiwaniem na GPU w wątku UI |
| historia piksela `Camera Color` (320, 180), 8 kroków | 309 ms, w wątku UI |
| test obciążeniowy (`--stress-only --validation`) | awaria procesu (SIGSEGV) po 67 nieudanych sprawdzeniach `staleViews() == 0` i błędzie walidacji `BoundResourceFreedMemoryAccess` |

### Etap 1: stabilność (to samo środowisko)

| co | przed (262d639) | po |
|---|---|---|
| pierwsze odtworzenie passa, synchroniczne (`replay`, 42 passy) | 32,5 ms średnio, 145 ms najdłużej | 31,1 ms średnio, 157 ms najdłużej (kopie dla wszystkich poleceń passa) |
| kolejne odtworzenia w tym samym passie (test obciążeniowy, 160 odtworzeń) | (każde jak pierwsze) | 13,4 ms średnio, 89 ms najdłużej |
| czekanie w wątku UI przy zmianie zaznaczenia | cały czas odtworzenia, przy każdym kroku strzałki | 0 (podanie bez czekania po 150 ms spokoju) |
| historia piksela `Camera Color`, 8 kroków | 309 ms w wątku UI | 222–357 ms w tle (jedno odtworzenie na podanie, postęp, anulowanie) |
| test obciążeniowy `--stress --validation` | awaria procesu | przechodzi, 0 błędów walidacji, bez wycieków |

### Etap 4: wydajność okna Frame Debuggera (to samo środowisko)

Przechwycenie sceny crowd z 600 postaciami (`frame_capture_tests --costs`, `testTreeCost`): 28 849 poleceń, 5 251 draw, drzewo 6 140 węzłów.

| co | przed (okno bez modelu) | po (model drzewa) |
|---|---|---|
| teksty poleceń przy aktywnym wyszukiwaniu albo rozwiniętym drzewie | 88,3 ms **co klatkę** (`eventText` dla każdego polecenia, stan potoku liczony od początku passa: O(n²)) | 123 ms **raz na przechwycenie** (model, teksty jednym przejściem przez każdy pass, punkty kontrolne stanu co 64 polecenia) |
| zmiana tekstu wyszukiwania | (w kosztach co klatkę) | 0,2 ms raz, po 150 ms przerwy w pisaniu |
| rysowanie drzewa | wszystkie widoczne wiersze | tylko wiersze w polu widzenia (`ImGuiListClipper`) |

Okno w edytorze (Debug, llvmpipe, `profiler_record` przez MCP, okno Frame Debuggera otwarte z przechwyceniem i aktywnym wyszukiwaniem, rozwinięte dopasowania): strefa `me.profiler: drawWindows` (rysowanie okna) średnio **0,86 ms** na klatkę edytora, najwięcej 3,48 ms w klatce, w której zmieniło się wyszukiwanie (przeliczenie filtra i wierszy). Cel ≤ 2 ms na klatkę spełniony średnio; koszt klatki nie zależy od liczby poleceń przechwycenia (rysowane są tylko widoczne wiersze, teksty są gotowe). Pomiar w buildzie Release na maszynie odniesienia — do powtórzenia tam (koszt budowy modelu w Release będzie kilka razy mniejszy).

### Etap 6: koszt grup passów w klatce bez przechwytywania (to samo środowisko)

A/B na jednej binarce: tymczasowy przełącznik (zmienna środowiskowa, poza repozytorium) wyłączał `beginGroup` / `endGroup`; `render_bench --scene simple --frames 40 --warmup 10 --runs 2 --no-images`, 1920×1080, trzy pary przebiegów na przemian. „CPU” to nagrywanie klatki (budowa grafu, polecenia, tłumaczenie przez backend), średnia z median przebiegów i z p10.

| wersja | CPU, mediana | CPU, p10 | GPU klatki |
|---|---|---|---|
| grupy bez optymalizacji: z grupami / bez | 1,720 / 1,653 ms (+4,1%) | 1,538 / 1,505 ms (+2,2%) | w szumie (llvmpipe, ±5%) |
| ścieżka grupy liczona raz na zmianę grupy | 1,706 / 1,658 ms (+2,9%) | 1,556 / 1,490 ms (+4,4%) | w szumie |
| + polecenia etykiet grup tylko z debug markerami, ścieżka tylko przy nagrywaniu toru GPU (wersja w repozytorium) | 1,745 / 1,767 ms (−1,2%) | 1,542 / 1,491 ms (+3,4%) | w szumie |

W tym środowisku rasteryzacja llvmpipe zajmuje te same 4 rdzenie co wątek nagrywania, więc rozrzut median między przebiegami tej samej wersji (1,63–2,0 ms) jest większy niż mierzony efekt; p10 pokazuje stałe ok. +0,04 ms w buildzie Debug (≈ 20 grup na klatkę: nazwa grupy, kopia opisu grup do `RGExecutionInfo`). Po zmianach grupy w klatce bez narzędzi to tylko nazwy i indeksy: bez poleceń w liście (bez debug markerów), bez budowania ścieżek, bez alokacji po pierwszej klatce; GPU nie dostaje nic (czas grupy to rozpiętość jej passów, bez własnych zapytań). Kryterium ±3% CPU / ±2% GPU trzeba potwierdzić w Release na maszynie odniesienia (`render_bench` A/B na przemian, procedura jak w „Etap 10”) — tutaj nie da się go rozstrzygnąć.
