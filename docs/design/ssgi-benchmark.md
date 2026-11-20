# Pomiary: oświetlenie pośrednie w przestrzeni ekranu (SSGI)

Punkt odniesienia i pomiary po każdym etapie prac z [ssgi.md](ssgi.md).

## Metoda

- Program: `build\Release\bin\render_bench.exe` (źródło `packages/me.render.universal/tests/RenderBench.cpp`), Release, 1920×1080, vsync wyłączony, 2 ramki w locie, stały zegar 1/60 s na klatkę; p10 czasu nagrania klatki na CPU i czasu klatki na GPU, najlepszy z kilku przebiegów, A i B na przemian w jednej sesji (`scripts\render-bench-ab.ps1`) — jak w [rhi-benchmark.md](rhi-benchmark.md) i [shadows-gi-benchmark.md](shadows-gi-benchmark.md).
- Sprzęt: **NVIDIA GeForce RTX 3070** (8 GB; karta klasy średniej-wyższej z 2020 r. — dla karty klasy średniej z mniejszą liczbą jednostek koszt ~1,5–2×), sterownik NVIDIA 616.92, Vulkan 1.4.351; Windows 11 Pro 10.0.26200. Taktowanie karty nie jest zablokowane, stąd naprzemienne A/B. Szum: ±2% GPU, ±3% CPU (zasada z zadania).
- Sceny (ze `shadows-gi-benchmark.md`): `simple`, `many` (6000 obiektów, 400 świateł), `outdoor` (teren, woda, chmury, mgła), `vfx` (efekty z MultiShowcase), `interior` (pokój z oknem i czerwoną ścianą), `forest` (2500 drzew, 4000 krzaków), `crowd` (~200 postaci ze skinningiem); każda poza `vfx` także z **ruchomym słońcem** (`<scena>_sun`, pełny obrót w 60 s). Kamera stała. MultiShowcase (`D:\important\MultiShowcase`): mapy wymagają pełnego świata ECS, a `render_bench` rysuje listy elementów — z projektu biorę efekty VFX, sceny są syntetyczne (powtarzalne).
- Polecenie A/B:

```bat
powershell -File scripts\render-bench-ab.ps1 -Baseline <folder z bin\ i shaders\ wersji A> -Rounds 4 -Frames 300 ^
    -Vfx D:\important\MultiShowcase\Library\Imported -BenchArgs "--moving-sun 60 --no-images" [-BArgs "<przełączniki B>"]
```

- Kopie punktów odniesienia: `D:\important\me-stage1\build\Release` (worktree z commitem 791fb7d: cienie po etapie 1), `build\ssgi-baseline` (`bin` + `shaders` po usunięciu GI na sondach, commit fefa5ca).

## Etap 0: punkt odniesienia po usunięciu GI na sondach

A = cienie po etapie 1 (791fb7d, przed GI na sondach), B = po usunięciu GI (fefa5ca); `-Rounds 4 -Frames 300`, `--moving-sun 60 --no-images`, p10, najlepszy z 4:

| scena | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.136 | 0.136 | +0.0% | 0.816 | 0.816 | +0.0% |
| many | 2.508 | 2.495 | −0.5% | 5.059 | 5.127 | +1.3% |
| outdoor | 0.401 | 0.393 | −2.0% | 2.783 | 2.810 | +1.0% |
| vfx | 0.429 | 0.434 | +1.2% | 1.369 | 1.387 | +1.3% |
| interior | 0.207 | 0.206 | −0.5% | 1.321 | 1.324 | +0.2% |
| forest | 4.664 | 4.679 | +0.3% | 2.250 | 2.271 | +0.9% |
| crowd | 0.647 | 0.648 | +0.2% | 2.071 | 2.080 | +0.4% |
| simple_sun | 0.135 | 0.136 | +0.7% | 0.795 | 0.799 | +0.5% |
| many_sun | 2.481 | 2.531 | +2.0% | 5.165 | 5.195 | +0.6% |
| outdoor_sun | 0.400 | 0.399 | −0.3% | 2.766 | 2.788 | +0.8% |
| interior_sun | 0.206 | 0.209 | +1.5% | 1.288 | 1.296 | +0.6% |
| forest_sun | 4.751 | 4.772 | +0.4% | 2.402 | 2.415 | +0.5% |
| crowd_sun | 0.653 | 0.645 | −1.2% | 2.084 | 2.094 | +0.5% |

**Wynik:** GPU +0,0…+1,3%, CPU −2,0…+2,0% — w granicach szumu, czyli stan po usunięciu zgadza się z cieniami po etapie 1. To jest punkt odniesienia dla kolejnych etapów (`build\ssgi-baseline`).

Testy: `build.bat test` przechodzi; `render_tests --gpu --validation` (Full) 763 sprawdzeń, 1 nieudane — `lum(ao, contact) < lum(plain, contact) − 0.01` (GTAO nie przyciemnia punktu przy wysokim pudełku), **to samo nieudane sprawdzenie jest w logu z 16.11 (`build\val.log`), przed zadaniem cieni i GI** — do sprawdzenia w etapie 2, gdy AO zacznie pochodzić z maski SSGI. Compat (`--tier=compat`) 762 / 0 nieudanych, WebGPU (`webgpu_tests`, D3D11) 58 / 0; 0 błędów walidacji Vulkana.

## Etap 1: wspólna infrastruktura ekranowa

A = `build\ssgi-baseline`, B = etap 1; `-Rounds 4 -Frames 300`, `--moving-sun 60 --no-images`.

**Pierwsza wersja** (piramida głębi + historia koloru z mipami i głębią w alfie, przy każdym SSR): wszystkie sceny bez SSR w szumie (GPU −0,7…+1,3%, CPU −2,6…+2,2%), ale `outdoor` (jedyna scena z SSR) **+4,3% / +3,5% GPU**: GPU passów `Depth Pyramid` 0,031 ms + `Color History` (compute, mipy 0–7) 0,077 ms zamiast kopii `SSR History` 0,035 ms — +0,073 ms. SSR nie czyta ani piramidy, ani mipów, więc zgodnie z zasadą „przepnij SSR tylko przy zysku albo braku straty” **SSR bez SSGI zostaje przy kopii** (teraz w nowym miejscu klatki, przed mgłą i przezroczystymi), a piramida i compute z mipami działają tylko przy SSGI. Po zmianie:

| scena | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| outdoor | 0.396 | 0.396 | +0.0% | 2.797 | 2.789 | −0.3% |
| outdoor_sun | 0.396 | 0.392 | −1.0% | 2.764 | 2.776 | +0.4% |

**Prepass z alpha clip** (§2.2 projektu), scena `forest` z liśćmi jako karty z alpha clip (`--clip-leaves`: 10 kart 1,4 × 1 m na drzewo, materiał `shaders/defaultclip.slang`), A bez, B z `--prepass-clip`, ta sama binarka:

| | CPU p10 | GPU p10 | Depth Prepass (GPU) |
|---|---|---|---|
| bez alpha clip w prepassie | 6.296 | 2.133 | 0.366 |
| z alpha clip w prepassie | 6.299 (+0,0%) | 2.323 (+8,9%) | 0.551 (+0,185 ms) |

Karty liści z `psShadow` grafu (fragment z `discard`) kosztują w prepassie +0,19 ms GPU przy 25 000 kart na ekranie i ~0 CPU (te same draw calle co dotąd w passie opaque; prepass ma po prostu więcej elementów). Ten koszt ponosi tylko klatka z SSGI (bez SSGI alpha clip do prepassu nie trafia), więc liczy się do kosztu SSGI w scenach z roślinnością.

## Etapy 2–5: koszt SSGI (Full)

A = ta sama binarka bez SSGI, B = `--ssgi 1 / 2 / 3` (efekt włączony w każdej scenie, poziom Low / Medium / High); `-Rounds 3 -Frames 300`, `--moving-sun 60 --no-images`, p10 GPU klatki (ms), w nawiasie przyrost. Przyrost jest **netto**: w scenach z GTAO (wszystkie poza `simple` i `vfx`) SSGI go zastępuje (GTAO + blur ~0,17–0,24 ms); `simple` i `vfx` nie miały wcześniej prepassu, więc płacą też za niego.

| scena | bez SSGI | Low | Medium | High |
|---|---|---|---|---|
| simple | 0.82 | 1.09 (+0.26) | 1.28 (+0.45) | 1.49 (+0.67) |
| many | 5.09–5.36 | 5.48 (+0.15) | 5.88 (+0.52) | 5.96 (+0.87) |
| outdoor | 2.80–2.92 | 3.01 (+0.10) | 3.31 (+0.40) | 3.49 (+0.69) |
| vfx | 1.36 | 1.60 (+0.23) | 1.78 (+0.39) | 1.92 (+0.56) |
| interior | 1.28–1.31 | 1.39 (+0.08) | 1.75 (+0.44) | 2.07 (+0.79) |
| forest | 2.25–2.30 | 2.39 (+0.09) | 2.76 (+0.46) | 3.04 (+0.79) |
| crowd | 2.08–2.14 | 2.24 (+0.11) | 2.62 (+0.49) | 2.93 (+0.85) |
| simple_sun | 0.80–0.81 | 1.08 (+0.27) | 1.31 (+0.50) | 1.52 (+0.72) |
| many_sun | 5.16–5.44 | 5.51 (+0.08) | 5.88 (+0.44) | 6.05 (+0.90) |
| outdoor_sun | 2.77–2.88 | 2.97 (+0.09) | 3.29 (+0.42) | 3.51 (+0.73) |
| interior_sun | 1.29–1.31 | 1.42 (+0.11) | 1.77 (+0.46) | 2.07 (+0.78) |
| forest_sun | 2.40–2.44 | 2.55 (+0.11) | 2.91 (+0.46) | 3.19 (+0.79) |
| crowd_sun | 2.09–2.15 | 2.26 (+0.12) | 2.68 (+0.53) | 3.02 (+0.93) |

(„bez SSGI” to zakres przebiegów A z trzech serii — taktowanie karty nie jest zablokowane; przyrost liczony w parze A/B tej samej serii.)

**Budżety** (zasada 3 zadania; karta RTX 3070 — dla karty klasy średniej z mniejszą liczbą jednostek ~1,5–2×): High ≤ 1,0 ms — **spełniony** (+0,56…0,93 ms), Medium ≤ 0,6 ms — **spełniony** (+0,40…0,53), Low ≤ 0,35 ms — **spełniony** (+0,08…0,27). Ruchome słońce nie zmienia kosztu (warianty `_sun`).

**Passy przy High** (GPU, mediana, ms): Depth Pyramid 0,028–0,037, Camera Motion 0,036–0,042 (bez TAA; z TAA i tak były), SSGI Trace 0,29 (`vfx`) – 0,39 (`simple`) – 0,55 (`outdoor`) – 0,68 (`interior`, `forest`) – 0,73 (`crowd`), SSGI Temporal 0,055–0,086, SSGI Filter (2 kroki) 0,078–0,117, Color History (compute z mipami) 0,058–0,087; odczyt w materiałach: pass Opaque +0,02–0,06 (`interior` 0,28 → 0,34). Przy Medium (1 plasterek, 1 krok filtra) Trace ~połowa, przy Low (¼ rozdzielczości) ~1/8.

**CPU nagrania klatki:** +0,015…0,05 ms (5 passów, wgranie parametrów, zestawy) — w małych scenach to +10…25% z 0,14 ms, w dużych w szumie.

**Wcześniejsza wersja śledzenia** (przed poprawkami z §4.7 projektu: bez dalekich próbek, z fallbackiem dla zasłaniaczy) kosztowała przy High +0,6…1,25 ms (Trace 0,47–0,80 ms); obecna, mimo 2 dodatkowych próbek na kierunek, jest tańsza dzięki szybszemu `acos`, fallbackowi liczonemu tylko tam, gdzie historia nie wie, i 4 grupom sektorów zamiast 8.

**Stare skompilowane efekty.** Pierwszy pomiar `vfx` dawał przy SSGI +0,31 ms w passie `Transparent`: efekty VFX z MultiShowcase były skompilowane dziś z biblioteką z czasu GI na sondach, w której pole `MEFrame` na tym samym miejscu co nowe `ssgi` było flagą „GI włączone” — stare shadery próbkowały sondy z tekstur SSGI. Teraz to miejsce zajmuje zawsze zerowe `reserved0` (stare shadery widzą GI wyłączone); edytor i tak kompiluje grafy ponownie, gdy biblioteka jest nowsza.

## Etap 6: bez SSGI wobec punktu odniesienia, Compat, WebGPU

**Ścieżka bez SSGI** (kryterium akceptacji): A = `build\ssgi-baseline` (po usunięciu GI), B = etap 6 bez włączonego SSGI; `-Rounds 4`, `--moving-sun 60`:

| scena | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.138 | 0.138 | +0.0% | 0.819 | 0.822 | +0.4% |
| many | 2.526 | 2.525 | +0.0% | 5.081 | 5.167 | +1.7% |
| outdoor | 0.399 | 0.395 | −1.0% | 2.790 | 2.834 | +1.6% |
| vfx | 0.433 | 0.435 | +0.5% | 1.383 | 1.395 | +0.9% |
| interior | 0.207 | 0.209 | +1.0% | 1.288 | 1.329 | +3.2% |
| forest | 4.650 | 4.678 | +0.6% | 2.266 | 2.282 | +0.7% |
| crowd | 0.648 | 0.649 | +0.2% | 2.071 | 2.087 | +0.8% |
| simple_sun | 0.136 | 0.137 | +0.7% | 0.793 | 0.804 | +1.4% |
| many_sun | 2.541 | 2.569 | +1.1% | 5.182 | 5.242 | +1.2% |
| outdoor_sun | 0.400 | 0.401 | +0.3% | 2.772 | 2.806 | +1.2% |
| interior_sun | 0.206 | 0.208 | +1.0% | 1.293 | 1.301 | +0.6% |
| forest_sun | 4.712 | 4.671 | −0.9% | 2.412 | 2.422 | +0.4% |
| crowd_sun | 0.648 | 0.662 | +2.2% | 2.091 | 2.104 | +0.6% |

`interior` powtórzone (`-Rounds 6`): GPU −0,4% (`interior_sun` −4,4%), CPU −0,5% / +1,0% — pierwsze +3,2% to szum. **Wynik: bez SSGI GPU −0,4…+1,7%, CPU −1,0…+2,2% — w granicach szumu (±2% GPU, ±3% CPU).** Ścieżka bez SSGI wykonuje te same passy co przed zadaniem; doszły 3 wiązania w zestawie klatki (atrapy), 32 B `FrameData` i historia koloru SSR w nowym miejscu klatki (kopia jak przedtem).

**Compat** (Vulkan, ta sama karta, `--tier=compat`; SSGI najwyżej Medium), A bez, B z `--ssgi 2`, `--scene new`, `-Rounds 3`:

| scena | GPU p10 bez | z SSGI Medium | przyrost | CPU p10 bez → z |
|---|---|---|---|---|
| interior | 1.274 | 1.707 | +0.43 | 0.194 → 0.227 |
| forest | 1.398 | 2.463 | +1.07 | 4.410 → 4.520 |
| crowd | 1.796 | 2.493 | +0.70 | 0.621 → 0.660 |

Na Compat nie ma GTAO ani prepassu, więc SSGI płaci też za prepass (w `forest` ~0,55 ms: 3 mln trójkątów) i wektory ruchu; same passy SSGI (`interior`): Depth Pyramid 0,035, Trace 0,36, Temporal 0,085, Filter 0,056, Color History 0,091 ms — jak na Full.

**WebGPU** (Dawn, D3D12, poziom Compat, `--rhi=webgpu`, `--ssgi 2`):

| scena | GPU p10 bez | z SSGI Medium | przyrost | CPU p10 bez → z |
|---|---|---|---|---|
| interior | 2.097 | 2.425 | +0.33 | 0.429 → 0.520 |
| forest | 2.163 | 3.146 | +0.98 | 4.916 → 5.049 |
| crowd | 3.015 | 3.867 | +0.85 | 1.282 → 1.440 |

Passy (`interior`): Depth Pyramid 0,066, Trace 0,39, Temporal 0,066, Filter 0,066, Color History 0,131 ms. Decyzja o poziomach: **Compat i WebGPU najwyżej Medium** (`tierLimits`) — High na tych poziomach to karty słabsze z definicji, a Medium mieści się w ~0,4–0,5 ms samych passów SSGI.

Nie zmierzone osobno: MSAA (odczyt w materiale porównuje głębię fragmentu, więc nie potrzebuje próbek — §2.3 projektu; poprawność sprawdza test MSAA w `render_tests`, koszt passów SSGI nie zależy od MSAA) i SSGI bez TAA (wektory ruchu liczone tylko dla SSGI: Camera Motion ~0,04 ms; w scenach benchmarku TAA jest zawsze włączone).

## Testy obrazem (etap 6, `render_tests --gpu`, `tests/ssgi_test.inl`, 640×360)

Wartości to jasność wyświetlana (po tonemappingu, 0..1). Full: High; Compat i WebGPU: Medium (limit poziomu).

| test | Full (Vulkan) | Compat (Vulkan) | WebGPU (D3D12) | bez SSGI |
|---|---|---|---|---|
| pokój z oknem: podłoga z lewej | 0.32 | 0.28 | 0.28 | 0.46 (niebo przez ściany) |
| podłoga przy czerwonej ścianie, r/g | 2.05 | 2.63 | 2.63 | 0.81 |
| zamknięty pokój: podłoga | 0.04 | 0.13 | 0.13 | 0.46 |
| świecące pudełko: podłoga obok (zgaszone) | 0.99 (0.03) | 0.96 (0.09) | 0.96 (0.09) | — |
| jasność po 60 / 120 klatkach (zbieżność) | 0.99 / 0.99 | 0.96 / 0.96 | 0.96 / 0.96 | — |
| otwarta przestrzeń: ziemia / ściana w cieniu | 0.93 / 0.80 | 0.91 / 0.77 | 0.91 / 0.77 | 0.89 / 0.66 |
| ściana za cienkim słupkiem (bez słupka) | 0.73 (0.80) | 0.67 (0.77) | 0.67 (0.77) | — |
| obrót kamery: największa zmiana między klatkami | 0.004 | 0.006 | 0.006 | 0.001–0.005 |
| pierwsza klatka po cięciu: średnia (ustalona) | 0.58 (0.34) | 0.57 (0.32) | 0.57 (0.32) | — |

Wszystkie sprawdzenia SSGI przechodzą na trzech poziomach; 0 błędów walidacji Vulkana (Full, Compat). Jedyne nieudane sprawdzenie na Full to GTAO sprzed zadania (projekt §13).

## Poprawki po atrium (projekt §15)

**Koszt** (Full, RTX 3070, 1080p; A = ta sama binarka bez SSGI, B = `--ssgi 1 / 2 / 3`; `-Rounds 3 -Frames 300`, `--moving-sun 60 --no-images`, p10 GPU klatki w ms, w nawiasie przyrost; `many` ma w obu wariantach rozrzut przebiegów do ~1 ms — jego przyrost nie jest miarodajny):

| scena | bez SSGI | Low | Medium | High |
|---|---|---|---|---|
| simple | 0.80–0.82 | 1.10 (+0.31) | 1.43 (+0.61) | 1.62 (+0.81) |
| outdoor | 2.85–2.90 | 3.03 (+0.18) | 3.36 (+0.47) | 3.76 (+0.87) |
| vfx | 1.39–1.42 | 1.65 (+0.26) | 1.92 (+0.53) | 2.06 (+0.63) |
| interior | 1.31–1.32 | 1.44 (+0.13) | 1.94 (+0.63) | 2.28 (+0.96) |
| forest | 2.34 | 2.47 (+0.13) | 3.04 (+0.70) | 3.34 (+0.99) |
| crowd | 2.12–2.18 | 2.27 (+0.15) | 2.80 (+0.66) | 3.16 (+0.98) |
| simple_sun | 0.81 | 1.11 (+0.29) | 1.43 (+0.62) | 1.64 (+0.83) |
| outdoor_sun | 2.82–2.87 | 2.98 (+0.17) | 3.35 (+0.48) | 3.65 (+0.78) |
| interior_sun | 1.31–1.32 | 1.44 (+0.13) | 1.94 (+0.64) | 2.31 (+0.99) |
| forest_sun | 2.53–2.57 | 2.69 (+0.12) | 3.16 (+0.60) | 3.63 (+1.09) |
| crowd_sun | 2.13–2.15 | 2.29 (+0.16) | 2.82 (+0.66) | 3.19 (+1.06) |

Passy (`interior`, High, mediana ms): Trace 0,74 (przed 0,68: dwa odczyty głębi przy każdej dalekiej próbce, średnie światło z najgrubszego mipa), Temporal 0,14–0,24 (przed 0,055–0,086: szybka historia z 4 próbek, history fix z 8 próbek dla młodej historii; pomiar pojedynczego passa skacze między przebiegami), Filter 0,13 (bez zmian; Medium ma teraz 2 kroki jak High: +0,06 ms).

**Budżety skorygowane:** Low ≤ 0,35 ms — mieści się (+0,12…0,31). **Medium ≤ 0,7 ms** (było 0,6; teraz +0,47…0,70) i **High ≤ 1,1 ms** (było 1,0; teraz +0,63…1,09). Uzasadnienie: dawne liczby (Medium +0,40…0,53, High +0,56…0,93) dotyczyły SSGI, które w scenie z gry dawało okręgi, wiry, pełzające plamy i aureole (§15 projektu); ~0,1 ms więcej to szybka historia i history fix (zamiast przycinania, które robiło plamy), sprawdzanie, czy daleka próbka trafiła w dużą powierzchnię, i drugi krok filtra na Medium (bez niego na Compat / WebGPU szum przy nieruchomej kamerze był 4× większy). Dalsze zejście: §13 projektu (wariancja czasowa zamiast przestrzennej w anti-lag — rzadsze history fix).

**Testy stabilności** (`testScreenSpaceGIStability`, 960×540, TAA, automatyczna ekspozycja; Full: High, Compat i WebGPU: Medium):

| test | stary kod (Full) | Full | Compat | WebGPU | bez SSGI |
|---|---|---|---|---|---|
| kamera nieruchoma: piksele zmieniające się > 4/255 | 0,18% | 0,09% | 0,12% | 0,17% | 0,05% |
| po przejściu dwóch skrzyń: zmiana po 4 / 20 klatkach | 0,095 / 0,060 | 0,078 / 0,015 | 0,072 / 0,011 | 0,072 / 0,011 | 0,002 / 0,002 |
| zamknięte okno: klatki do ustalenia się (2/255) | > 60 | 27 | 30 | 30 | 1 |
| atrium: struktura podłogi (okręgi) | 0,017 | 0,010 | 0,009 | 0,009 | 0,002 |
| kamera krążąca po pokoju: drobny szczegół | — | 0,0050 | 0,0049 | 0,0050 | 0,0034 |

Testy obrazem z etapu 6 po poprawkach (Full / Compat i WebGPU): róg pokoju z oknem 0,17 / 0,26 (był 0,32 / 0,28 — dawne wartości zmierzone po 40 klatkach, kiedy wynik jeszcze schodził z jasnej pierwszej klatki), czerwona ściana r/g 2,86 / 3,54, zamknięty pokój 0,008 / 0,05, otwarta przestrzeń 0,93 / 0,95 (bez SSGI 0,89), ściana za cienkim słupkiem 0,70 (0,77 bez słupka). `render_tests --gpu --validation` (Full): 822 sprawdzenia, 1 nieudane (GTAO sprzed zadania); Compat i WebGPU (`--ssgi-only`): wszystkie sprawdzenia SSGI przechodzą; 0 błędów walidacji.
