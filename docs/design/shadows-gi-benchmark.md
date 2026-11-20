# Pomiary: cienie słońca (i wycofane GI na sondach)

Punkt odniesienia i pomiary po każdym etapie prac z [shadows-gi.md](shadows-gi.md).

## Metoda

- Program: `build\Release\bin\render_bench.exe` (źródło `packages/me.render.universal/tests/RenderBench.cpp`), Release, 1920×1080, vsync wyłączony, 2 ramki w locie, stały zegar 1/60 s na klatkę. Metoda (p10, najlepszy przebieg, naprzemienne A/B) jak w [rhi-benchmark.md](rhi-benchmark.md).
- Sprzęt: **NVIDIA GeForce RTX 3070** (8 GB, karta klasy średniej-wyższej z 2020 r.), sterownik NVIDIA 616.92, Vulkan 1.3; Windows 11 Pro 10.0.26200. Taktowanie karty nie jest zablokowane (zob. otwarte sprawy w `rhi.md`), więc porównania idą naprzemiennie A/B w jednej sesji.
- Sceny:
  - `simple`, `many`, `outdoor`, `vfx` — jak w `rhi-benchmark.md` (scena prosta; 6000 obiektów + 400 świateł; teren + woda + chmury + mgła; efekty VFX z MultiShowcase),
  - **`interior`** (nowa): pokój 10 × 8 × 3,5 m z oknem, czerwoną ścianą, meblami i lampą z cieniem; słońce wpada przez okno, przez okno widać teren do ~150 m; kamera w środku,
  - **`forest`** (nowa): 2500 drzew (pień, 3 kule korony, 6 cienkich „kart” liści po 2 cm), 4000 krzaków; kamera na wysokości oczu; ~29 000 instancji, 3,2 mln trójkątów,
  - **`crowd`** (nowa): ~200 postaci ze skinningiem (kapsuła z 3 kośćmi, chodzą po okręgach, kołyszą się) na placu między 40 budynkami, 12 lamp z cieniami (4 reflektory, 8 punktowych),
  - wariant **`<scena>_sun`** każdej (poza `vfx`): **ruchome słońce**, pełny obrót w 60 s (azymut 360°, wysokość 15–65°, `--moving-sun 60`).
- MultiShowcase: mapy projektu wymagają pełnego świata ECS i assetów edytora, a `render_bench` rysuje listy elementów bez ECS; z MultiShowcase biorę efekty VFX (jak dotąd), a sceny „wnętrze / las / tłum” są syntetyczne, żeby były powtarzalne i niezależne od projektu.
- Kopia punktu odniesienia: `build\sgi-baseline\bin` + `shaders` (commit 56ce550 + nowe sceny benchmarku).
- Polecenia:

```bat
render_bench.exe --runs 5 --frames 400 --vfx D:\important\MultiShowcase\Library\Imported --moving-sun 60 --out <folder>
render_bench.exe --runs 3 --frames 300 --cascades N --no-images          :: koszt kaskad
render_bench.exe --runs 3 --frames 300 --tier=compat --moving-sun 60     :: Compat na tej samej karcie
render_bench.exe --runs 3 --frames 300 --rhi=webgpu --scene new          :: WebGPU (Dawn, D3D12)
powershell -File scripts\render-bench-ab.ps1 -Baseline build\sgi-baseline -Rounds 6 -BenchArgs "--moving-sun 60"
```

Nowe przełączniki `render_bench`: `--scene base|new|all|<nazwa>`, `--moving-sun [s]`, `--cascades N`, `--no-fit`, `--staggered`, `--contact`, `--sun-step <°>`, `--crowd-static`, `--no-shadow-cache`. Druga tabela wyniku (`(shadows)`) to średnio na klatkę: kaskady narysowane / zachowane z wcześniejszych klatek, kafelki atlasu narysowane / z cache, draw calle i trójkąty cieni.

## Punkt odniesienia (etap 0)

### Full (Vulkan 1.3)

`--runs 5 --frames 400 --moving-sun 60`, najlepszy przebieg (mediana) i p10 (ms):

| scena | CPU | GPU | CPU p10 | GPU p10 | passy | draw calls | instancje | trójkąty |
|---|---|---|---|---|---|---|---|---|
| simple | 0.161 | 0.786 | 0.142 | 0.762 | 28 | 1 | 5 | 60 |
| many | 3.245 | 6.917 | 2.889 | 5.918 | 31 | 49 | 6001 | 8 687 584 |
| outdoor | 0.441 | 2.848 | 0.400 | 2.829 | 45 | 5 | 300 | 62 992 |
| vfx | 0.470 | 1.388 | 0.435 | 1.372 | 32 | 16 | 12 | 144 |
| interior | 0.230 | 1.349 | 0.205 | 1.329 | 31 | 1 | 78 | 936 |
| forest | 6.377 | 3.670 | 5.960 | 3.473 | 31 | 2 | 28 981 | 3 152 308 |
| crowd | 0.748 | 2.218 | 0.702 | 2.197 | 33 | 201 | 241 | 480 492 |
| simple_sun | 0.160 | 0.796 | 0.140 | 0.777 | 28 | 1 | 5 | 60 |
| many_sun | 3.159 | 7.014 | 2.885 | 5.971 | 31 | 49 | 6001 | 8 687 584 |
| outdoor_sun | 0.430 | 2.822 | 0.400 | 2.800 | 45 | 5 | 300 | 62 992 |
| interior_sun | 0.253 | 1.438 | 0.223 | 1.326 | 31 | 1 | 78 | 936 |
| forest_sun | 6.508 | 3.809 | 6.238 | 3.678 | 31 | 2 | 28 981 | 3 152 308 |
| crowd_sun | 0.826 | 2.472 | 0.744 | 2.238 | 33 | 201 | 241 | 480 492 |

Cienie (średnio na klatkę):

| scena | kaskady | kafelki atlasu rysowane | kafelki z cache | draw calle cieni | trójkąty cieni |
|---|---|---|---|---|---|
| simple | 4 | 0 | 0 | 4 | 216 |
| many | 4 | 0 | 58 | 148 | 13 022 766 |
| outdoor | 4 | 0 | 0 | 12 | 179 064 |
| interior | 4 | 0 | 6 | 4 | 3 084 |
| forest | 4 | 0 | 0 | 8 | 4 024 912 |
| crowd | 4 | **44** | 8 | 1224 | 2 825 136 |

Warianty z ruchomym słońcem mają te same liczby (± kilka % trójkątów: inne castery w kaskadach). **Ruchome słońce nie zmienia kosztu** (cienie i tak są rysowane co klatkę), ale `crowd` pokazuje, że postać w zasięgu lampy unieważnia jej kafelki: 44 z 52 kafelków co klatkę.

GPU passów związanych z cieniami i efektami ekranowymi (mediana, najlepszy przebieg, ms):

| scena | Shadows | Depth Prepass | GTAO + blur | Opaque | Skinning |
|---|---|---|---|---|---|
| simple | 0.044 | — | — | 0.138 | — |
| many | 2.915 | 1.113 | 0.184 | 1.897 | — |
| outdoor | 0.147 | 0.042 | 0.170 | 0.807 | — |
| interior | 0.133 | 0.068 | 0.251 | 0.280 | — |
| forest | 1.475 | 0.549 | 0.217 | 0.616 | — |
| crowd | 0.607 | 0.118 | 0.207 | 0.554 | 0.044 |

### Koszt kaskad (Full)

`--cascades N --runs 3 --frames 300`; GPU passa „Shadows” (z atlasem, który w tych scenach jest w cache albo pusty, poza `crowd`) i p10 CPU klatki (ms):

| scena | GPU 1 kask. | 2 | 3 | 4 | CPU p10 1 kask. | 2 | 3 | 4 |
|---|---|---|---|---|---|---|---|---|
| many | 1.839 | 2.008 | 2.673 | 3.052 | 2.633 | 2.741 | 2.905 | 2.762 |
| outdoor | 0.061 | 0.100 | 0.135 | 0.156 | 0.396 | 0.405 | 0.431 | 0.426 |
| interior | 0.016 | 0.067 | 0.071 | 0.140 | 0.214 | 0.217 | 0.217 | 0.214 |
| forest | 0.927 | 1.082 | 1.214 | 1.511 | 4.799 | 5.980 | 5.465 | 5.595 |
| crowd | 0.349 | 0.459 | 0.569 | 0.637 | 0.656 | 0.688 | 0.703 | 0.732 |

- Najdroższa jest kaskada 0 (blisko kamery, najwięcej casterów na texel): `many` 1,84 ms z 3,05; kolejne kaskady +0,1…0,7 ms GPU.
- CPU na kaskadę (culling sfer + nagranie): w `forest` (29 000 instancji) ~0,2–0,3 ms na kaskadę (szum przebiegów ±0,5 ms), w pozostałych scenach w szumie.
- Wniosek dla harmonogramu kaskad: przy 4 kaskadach co klatkę idą kaskada 0 + jedna z trzech dalszych, czyli średnio ~1/3 kosztu kaskad 1–3 (w `many` ~0,8 ms GPU mniej, w `forest` ~0,4 ms).

### Atlas świateł lokalnych przy ruchomych postaciach (`crowd`)

Bez dopasowania do głębi, `--runs 3 --frames 300`:

| wariant | Shadows GPU | CPU p10 | kafelki rysowane / z cache | draw calle cieni |
|---|---|---|---|---|
| postacie rzucają cień (domyślnie) | 0.605 | 0.679 | 44 / 8 | 1225 |
| postacie bez cienia (`--crowd-static`) | 0.133 | 0.439 | 0 / 52 | 4 |
| postacie bez cienia, bez cache (`--crowd-static --no-shadow-cache`) | 0.237 | 0.474 | 52 / 0 | 56 |

Statyczne castery we wszystkich 52 kafelkach (podłoże, budynki) kosztują 0,104 ms GPU i 0,035 ms CPU na klatkę; postacie — 0,47 ms GPU i 0,24 ms CPU. Rozdzielenie kafelka na część statyczną i dynamiczną (§3.4 projektu) zaoszczędziłoby najwyżej ~0,09 ms GPU / 0,03 ms CPU, a dołożyłoby kopię głębi na kafelek (pełnoekranowy trójkąt — koszt rzędu tego, co oszczędza) i drugi atlas (+64 MB). **Decyzja: bez rozdzielania** (zapis w otwartych sprawach `shadows-gi.md` z tym, co dałoby zysk).

### Compat (Vulkan, ta sama karta, `--tier=compat`)

`--runs 3 --frames 300 --moving-sun 60` (maks. 2 kaskady, bez GTAO / SSR / prepassu):

| scena | CPU | GPU | CPU p10 | GPU p10 | trójkąty cieni |
|---|---|---|---|---|---|
| simple | 0.141 | 0.773 | 0.132 | 0.748 | 120 |
| many | 2.785 | 4.820 | 2.519 | 4.669 | 9 352 782 |
| outdoor | 0.391 | 2.152 | 0.368 | 2.122 | 131 900 |
| interior | 0.215 | 1.258 | 0.189 | 1.237 | 1 776 |
| forest | 5.278 | 2.359 | 4.997 | 2.342 | 3 180 660 |
| crowd | 0.710 | 1.836 | 0.656 | 1.818 | 2 267 892 |
| simple_sun | 0.143 | 0.775 | 0.131 | 0.748 | 120 |
| many_sun | 2.607 | 4.772 | 2.468 | 4.513 | 9 376 149 |
| outdoor_sun | 0.398 | 2.085 | 0.370 | 2.069 | 142 687 |
| interior_sun | 0.204 | 1.246 | 0.190 | 1.224 | 1 689 |
| forest_sun | 5.209 | 2.500 | 4.935 | 2.440 | 3 454 542 |
| crowd_sun | 0.692 | 1.852 | 0.648 | 1.832 | 2 260 998 |

### WebGPU (Dawn, D3D12, ta sama karta)

`--runs 3 --frames 300 --rhi=webgpu --scene new`:

| scena | CPU | GPU | CPU p10 | GPU p10 |
|---|---|---|---|---|
| interior | 0.449 | 1.901 | 0.408 | 1.835 |
| forest | 5.941 | 2.753 | 5.634 | 2.359 |
| crowd | 1.402 | 3.080 | 1.336 | 2.818 |

Uwaga do pomiaru z walidacją: z `--validation` scena `crowd` kosztuje ~10 ms CPU (warstwa walidacji przy ~1500 draw callach) — do pomiarów tylko bez walidacji.

## Etap 1: ostrzejsze cienie słońca

A = punkt odniesienia (`build\sgi-baseline`), B = etap 1; `scripts\render-bench-ab.ps1 -Rounds 4 -Frames 300 -BenchArgs "--moving-sun 60 --no-images" -BArgs "<przełączniki B>"`, p10, najlepszy z 4 przebiegów, A i B na przemian w jednej sesji.

### Bez nowych funkcji (`--no-fit`; harmonogram co klatkę, bez contact shadows)

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.136 | 0.141 | +3.7% | 0.772 | 0.792 | +2.6% |
| many | 2.867 | 2.978 | +3.9% | 5.926 | 5.998 | +1.2% |
| outdoor | 0.408 | 0.416 | +2.0% | 2.799 | 2.850 | +1.8% |
| vfx | 0.443 | 0.445 | +0.5% | 1.367 | 1.387 | +1.5% |
| interior | 0.210 | 0.211 | +0.5% | 1.319 | 1.336 | +1.3% |
| forest | 5.562 | 5.571 | +0.2% | 3.470 | 3.503 | +1.0% |
| crowd | 0.694 | 0.709 | +2.2% | 2.185 | 2.213 | +1.3% |
| simple_sun | 0.138 | 0.141 | +2.2% | 0.766 | 0.777 | +1.4% |
| many_sun | 2.828 | 2.827 | +0.0% | 5.960 | 5.940 | -0.3% |
| outdoor_sun | 0.405 | 0.409 | +1.0% | 2.772 | 2.848 | +2.7% |
| interior_sun | 0.214 | 0.213 | -0.5% | 1.307 | 1.314 | +0.5% |
| forest_sun | 5.577 | 5.628 | +0.9% | 3.696 | 3.660 | -1.0% |
| crowd_sun | 0.701 | 0.697 | -0.6% | 2.184 | 2.203 | +0.9% |

### Domyślne ustawienia etapu 1: dopasowanie do głębi + naprzemienne kaskady (`--staggered`)

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.138 | 0.148 | +7.2% | 0.775 | 0.794 | +2.5% |
| many | 2.816 | 2.789 | -1.0% | 6.191 | 5.386 | -13.0% |
| outdoor | 0.410 | 0.406 | -1.0% | 2.913 | 2.913 | +0.0% |
| vfx | 0.438 | 0.453 | +3.4% | 1.399 | 1.414 | +1.1% |
| interior | 0.204 | 0.219 | +7.4% | 1.358 | 1.313 | -3.3% |
| forest | 5.591 | 4.984 | -10.9% | 3.514 | 2.292 | -34.8% |
| crowd | 0.687 | 0.690 | +0.4% | 2.260 | 2.144 | -5.1% |
| simple_sun | 0.136 | 0.145 | +6.6% | 0.773 | 0.803 | +3.9% |
| many_sun | 2.860 | 2.689 | -6.0% | 6.112 | 5.434 | -11.1% |
| outdoor_sun | 0.409 | 0.404 | -1.2% | 2.865 | 2.868 | +0.1% |
| interior_sun | 0.214 | 0.211 | -1.4% | 1.341 | 1.321 | -1.5% |
| forest_sun | 5.690 | 4.944 | -13.1% | 3.710 | 2.450 | -34.0% |
| crowd_sun | 0.702 | 0.659 | -6.1% | 2.239 | 2.134 | -4.7% |

### Contact shadows (`--no-fit --contact`, 12 kroków, pełna rozdzielczość)

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.136 | 0.146 | +7.4% | 0.807 | 0.981 | +21.6% |
| many | 2.853 | 2.772 | -2.8% | 6.242 | 6.342 | +1.6% |
| outdoor | 0.412 | 0.413 | +0.2% | 2.911 | 2.995 | +2.9% |
| vfx | 0.438 | 0.444 | +1.4% | 1.416 | 1.564 | +10.5% |
| interior | 0.209 | 0.211 | +1.0% | 1.373 | 1.515 | +10.3% |
| forest | 5.661 | 5.661 | +0.0% | 3.541 | 3.693 | +4.3% |
| crowd | 0.698 | 0.696 | -0.3% | 2.250 | 2.399 | +6.6% |
| simple_sun | 0.137 | 0.143 | +4.4% | 0.774 | 0.974 | +25.8% |
| many_sun | 2.720 | 2.755 | +1.3% | 6.207 | 6.315 | +1.7% |
| outdoor_sun | 0.407 | 0.409 | +0.5% | 2.878 | 2.929 | +1.8% |
| interior_sun | 0.209 | 0.214 | +2.4% | 1.351 | 1.476 | +9.3% |
| forest_sun | 5.646 | 5.529 | -2.1% | 3.717 | 3.844 | +3.4% |
| crowd_sun | 0.702 | 0.702 | +0.0% | 2.243 | 2.402 | +7.1% |

Uwaga: przebiegi „bez nowych funkcji” zostały zmierzone przed zmianą domyślnej wartości `cascadeUpdate` na *Staggered* (wtedy *Every frame*) — to dokładnie ścieżka bez nowych funkcji.

Wnioski:

- **Bez nowych funkcji**: GPU −1,0…+2,7%, CPU −0,6…+3,9%. Dwa wyniki tuż ponad progiem (simple GPU +2,6%, outdoor_sun +2,7%; simple / many CPU +3,7 / +3,9%) przy wariantach `_sun` tych samych scen w granicach (−0,3…+1,4% GPU, 0,0…+2,2% CPU) — w zakresie rozrzutu przebiegów A (np. many: CPU A 2,79–3,17 ms). Ścieżka bez nowych funkcji wykonuje te same passy; w shaderze doszło sprawdzenie, czy punkt mieści się w mapie kaskady (kilka instrukcji), i wiązanie 20.
- **Samo dopasowanie do głębi** (bez harmonogramu, pomiar pośredni): ostrzej, ale **drożej**: `many` +41% GPU (25 mln zamiast 13 mln trójkątów cieni), bo kaskady, które wcześniej obejmowały pustą przestrzeń przed kamerą, zaczynają obejmować gęstą geometrię tam, gdzie są piksele. Dlatego domyślnie dopasowanie idzie **razem** z naprzemiennymi kaskadami.
- **Dopasowanie + naprzemienne kaskady (domyślne)**: GPU `forest` −35%, `many` −11…−13%, `crowd` −5%, `interior` −1,5…−3%, `outdoor` ±0; w najprostszej scenie +2,5…+3,9% (pass zakresu głębi: ~0,026 ms). CPU: `forest` −11…−13% (mniej cullingu na klatkę), małe sceny +7% (+10 µs: trzy dodatkowe passy grafu i podział programowaniem dynamicznym).
- **Contact shadows**: +0,10…0,20 ms GPU (`simple` +0,17 ms razem z prepassem, którego ta scena wcześniej nie miała), w budżecie 0,3 ms. Pełna rozdzielczość zostaje (połowa rozdzielczości nie jest potrzebna przy tym koszcie).
- Ruchome słońce: koszty takie same jak przy statycznym (warianty `_sun`).

## Etap 2: GI na sondach — historia (kod usunięty)

> **Wycofane.** GI na sondach zostało usunięte (zob. `shadows-gi.md` §4 i §9); poniższe wyniki zostają jako zapis tego, ile kosztowało. Przełącznik `--gi` już nie istnieje. Oświetlenie pośrednie i jego pomiary: [ssgi.md](ssgi.md), [ssgi-benchmark.md](ssgi-benchmark.md).

### GI wyłączone (ścieżka bez nowych funkcji: `--no-fit --every-frame`), A/B z punktem odniesienia

| scene | CPU p10 A | CPU p10 B | CPU | GPU p10 A | GPU p10 B | GPU |
|---|---|---|---|---|---|---|
| simple | 0.127 | 0.133 | +4.7% | 0.774 | 0.785 | +1.4% |
| many | 2.681 | 2.772 | +3.4% | 5.931 | 5.994 | +1.1% |
| outdoor | 0.393 | 0.413 | +5.1% | 2.819 | 2.879 | +2.1% |
| vfx | 0.429 | 0.458 | +6.8% | 1.383 | 1.383 | +0.0% |
| interior | 0.201 | 0.211 | +5.0% | 1.326 | 1.347 | +1.6% |
| forest | 5.308 | 5.352 | +0.8% | 3.479 | 3.149 | -9.5% |
| crowd | 0.673 | 0.708 | +5.2% | 2.191 | 2.226 | +1.6% |
| simple_sun | 0.134 | 0.132 | -1.5% | 0.772 | 0.787 | +1.9% |
| many_sun | 2.614 | 2.715 | +3.9% | 5.883 | 6.050 | +2.8% |
| outdoor_sun | 0.393 | 0.400 | +1.8% | 2.790 | 2.810 | +0.7% |
| interior_sun | 0.204 | 0.203 | -0.5% | 1.315 | 1.323 | +0.6% |
| forest_sun | 5.409 | 5.367 | -0.8% | 3.663 | 3.336 | -8.9% |
| crowd_sun | 0.701 | 0.682 | -2.7% | 2.194 | 2.213 | +0.9% |

GPU −9,5…+2,8% (w `forest` szybciej, bo kaskady w tym przebiegu A miały wyższe taktowanie — p10 A z przebiegów 3,48–3,66), CPU do +5–7% w małych scenach (+10–30 µs: wiązania 20–23 w zestawie klatki, większe `FrameData`); po etapie 2 wyłączone GI nie dodaje passów (wywołanie `record` z pustymi wejściami).

### GI włączone, wysoka jakość (po poprawkach z testu użytkownika), `--gi`, p10, najlepszy z 2 przebiegów (ms)
| scena | CPU p10 bez GI | GPU p10 bez GI | CPU p10 z GI | GPU p10 z GI | koszt GPU |
|---|---|---|---|---|---|
| simple | 0.151 | 0.801 | 0.202 | 1.597 | +0.80 |
| many | 2.860 | 5.332 | 3.085 | 6.475 | +1.14 |
| outdoor | 0.432 | 2.964 | 0.476 | 3.470 | +0.51 |
| interior | 0.243 | 1.304 | 0.274 | 2.283 | +0.98 |
| forest | 4.968 | 2.110 | 5.324 | 3.281 | +1.17 |
| crowd | 0.713 | 2.138 | 0.754 | 3.284 | +1.15 |

Passy GI (mediana, ms): wokselizacja 0,13 (`many`) – 0,35 (`forest`) – 0,31 (`interior`; podłogi i ściany to duże trójkąty), odległości 3 × 0,01, stan sond 0,01, śledzenie 0,12–0,24, historia 0,04, mieszanie 0,11; reszta to próbkowanie sond w materiałach (pass opaque +0,3…0,8 ms). Wszystkie sceny w budżecie 1,5 ms. CPU: +0,03…0,36 ms (lista instancji poziomu i ich wgranie; `forest`: 29 tys. elementów).

Przed poprawkami z testu użytkownika (siatka 16 × 8 × 16, odstęp ×2, wokselizacja wszystkich trójkątów) wokselizacja kosztowała do 2,6 ms (`many`: gęste kule na grubych poziomach), a pierwsza wersja shadera (jeden wątek na trójkąt) ~3 ms w scenach z dużymi trójkątami — stąd grupy dzielące pracę trójkątów i pudełka z granic.

Test obrazem i ruchu (`render_tests --gpu`): Full / Compat / WebGPU — kąt pokoju z oknem 0,26 / 0,25 / 0,25 (bez GI 0,99), podłoga przy czerwonej ścianie r/g 1,20 / 0,98 / 0,98 (bez GI 0,82), zamknięty pokój 0,008 / 0,02 / 0,02, największy skok jasności przy przejściu 3 m 0,014 / 0,021 / 0,021 (bez GI 0,0015). Compat i WebGPU: niska jakość (odstęp 1,5 / 4,5 m) daje słabsze odbicie koloru.
