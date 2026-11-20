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
