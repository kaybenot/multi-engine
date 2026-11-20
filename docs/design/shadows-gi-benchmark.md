# Pomiary: cienie słońca i oświetlenie globalne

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
