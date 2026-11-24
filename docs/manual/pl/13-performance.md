# Szukanie problemów z wydajnością i renderowaniem

Co spowalnia klatkę, co GPU rysuje i w jakiej kolejności, dlaczego piksel ma zły kolor. Narzędzia od najszybszego spojrzenia do najgłębszego: statystyki wydajności i nakładki w grze, Profiler (CPU, GPU, moduły, pamięć, próbkowanie), Frame Debugger (klatka krok po kroku). Szczegóły techniczne i pomiary: `docs/design/profiler-frame-debugger.md` i `docs/design/profiler-benchmark.md` w repozytorium silnika.

## 1. Szybkie spojrzenie: CPU, GPU czy czekanie?

Każdy proces (edytor, klient gry, serwer dedykowany) przez cały czas trzyma ostatnie 1024 klatki swoich [statystyk wydajności](api:Performance), kosztem ok. 0,1 µs na klatkę: czas klatki, FPS, CPU głównego wątku, GPU klatki, czekanie na GPU / swapchain / present, draw calle, trójkąty, pamięć (C#, GPU, proces), odśmiecania, ping, jitter, utrata pakietów, czas i tempo ticku serwera.

W grze pokażesz je kilkoma linijkami ([nakładka debug](package:me.ui) nie potrzebuje dokumentu UI):

```csharp
DebugHud.Value("FPS", Performance.Stats(Stat.Fps, 60).Average);
DebugHud.Graph("Frame", Stat.FrameTime, ChartKind.Bars, max: 33.3f, warn: 16.7f, bad: 33.3f);
DebugHud.Metric(Stat.CpuMain);
DebugHud.Metric(Stat.GpuFrame);
DebugHud.Metric(Stat.WaitGpu);
```

| Co widać | Co to znaczy |
|---|---|
| *CPU main thread* bliskie czasowi klatki, *Wait: GPU* koło 0 | ogranicza CPU: oś czasu profilera powie, która część |
| duże *Wait: GPU* albo *Wait: swapchain* | CPU czeka: ogranicza GPU albo vsync trzyma klatkę (czas klatki = odświeżanie ekranu) |
| *GPU frame* bliskie czasowi klatki | ogranicza GPU: tor GPU i Frame Debugger powiedzą, który pass |
| skoki przy dobrej średniej | `Performance.Watch("...")` na podejrzanych strefach i `Performance.SpikeDetected`: każdy skok podaje strefy i metryki czasu, które w tej klatce trwały długo |

Gotowa nakładka (Menedżer pakietów → UI → Przykłady → **Performance Overlay**, poradnik *Własna nakładka wydajności w grze*) pokazuje to wszystko pod skrótem, także graczom buildu, jeśli projekt na to pozwala (Ustawienia projektu → Player → *Nakładka debug w buildach* albo `--debug-hud`).

Porównanie wersji: `--benchmark 30 wyniki.csv` w kliencie albo serwerze dedykowanym zbiera każdą klatkę przez 30 sekund, zapisuje je i kończy; `wyniki.summary.csv` ma średnią, percentyle i 1% low każdej statystyki i metryki.

## 2. Profiler: gdzie idzie czas

Okno → Analiza → **Profiler** (Ctrl+7) → **Nagrywaj**, graj, **Stop**.

- **Oś czasu**: strefy per wątek w wybranej klatce. Strefa ma plik i linię (Ctrl+klik otwiera źródło: skrypty C# w edytorze kodu, C++ w edytorze ustawionym w preferencjach), tekst albo liczbę (ładowany asset, ile encji dopasowało zapytanie) i pamięć C# zaalokowaną w środku. Czekanie (na GPU, swapchain, present) jest szare. Pod wątkami tory **GPU** każdego render graphu: każdy pass i grupy etykiet wewnątrz passów (kaskady cieni, kafelki atlasu, systemy VFX) na zegarze CPU; kliknięcie otwiera ten pass we Frame Debuggerze.
- **Hierarchia** i **Odwrócony**: strefy zakresu klatek według czasu całkowitego albo własnego, z GC Alloc; zaznaczona strefa pokazuje wywołujących i wywoływanych. **Szukaj**, próg *> X ms* i **Następna najwolniejsza** znajdują to, co ważne. **Porównanie**: dwa zakresy klatek albo to nagranie i zapisane, strefa po strefie.
- **Moduły**: liczniki pogrupowane według pakietów, które je rejestrują (Renderowanie, Pamięć, Sieć, Fizyka, Nawigacja, Audio, Animacja, Assety, UI, Skrypty i każdy twój pakiet), jako wykresy po klatkach; czasy modułu się kumulują.
- **Pamięć**: **Zrób migawkę**: sterty GPU z budżetami, każda tekstura i każdy bufor z nazwą, rozmiarem i kodem, który go utworzył, sumy według rodzaju i twórcy, pula render graphu, sterta C#, proces. Dwie migawki pokazują, co się pojawiło, zniknęło albo urosło.
- **Próbkowanie C++** (Windows): podczas nagrywania stosy wywołań wątków silnika tysiąc razy na sekundę; **Funkcje (próbki)** pokazuje każdą funkcję C++ według czasu własnego i całkowitego i strefę, w której była, także tam, gdzie nikt nie napisał strefy. Symbole pochodzą z plików PDB obok silnika.
- **Głębokie profilowanie C#**: skrypty gry są budowane od nowa ze strefą w każdej metodzie, więc oś czasu pokazuje cały twój kod C#. Mocno spowalnia skrypty podczas nagrywania i nigdy nie trafia do buildu gry; do zwykłej pracy wyłącz.

Buildy gry: klient nagrywa po **F9** do `Profiles/client-*.meprof`, serwer dedykowany z `--profile [sekundy]`; pliki otwierasz przez *Otwórz...*. Z `--remote-profiler` (albo Ustawienia projektu → Player → *Zdalny profiler w buildach*) przycisk **Zdalnie...** w edytorze nagrywa działającego klienta albo serwer na tym komputerze i czyta jego statystyki (token gra wypisuje przy starcie).

Własne strefy: `using (Profiler.Zone("AI: paths")) { ... }` w C# (`.Arg(tekst)` / `.Arg(liczba)` dodaje wartość), `ME_PROFILE_SCOPE("Nazwa")` w C++. Własna metryka trafia wszędzie naraz: `Performance.Metric("AI", Unit.Milliseconds)` to strefa w nagraniach, licznik w widoku Moduły, wartość w statystykach i seria, którą `Chart` wiąże po nazwie.

## 3. Frame Debugger: klatka krok po kroku

Okno → Analiza → **Frame Debugger** → **Przechwyć** (F11 w oknie): następna klatka widoku Scene albo Game.

- **Drzewo**: grafy (Scene view, Game view, podglądy), ich passy po kolei (odrzucone szare) z czasami GPU, grupy etykiet (kaskady, kafelki atlasu, systemy VFX, upload terenu), przejścia renderowania i każde polecenie: draw z obiektem, siatką i materiałem, dispatch, kopia, czyszczenie. Filtry: tylko draw, tylko dispatch, zasób, materiał albo encja zaznaczona w Hierarchii; strzałki przesuwają zaznaczenie. Zaznaczenie draw calla zaznacza jego encję.
- **Tekstury**: dowolna tekstura klatki przed albo po dowolnym kroku: kanały, zakres wartości (automatyczny z histogramem albo własny), ekspozycja, mip, warstwa, ściana kostki, plaster 3D, głębia z zakresem, tryby zadeklarowane przez teksturę (normalne, wektory ruchu, atlas cieni jako kafelki, oświetlenie SH), dokładna wartość pod kursorem, zoom z siatką pikseli, różnica dwóch momentów albo dwóch tekstur, eksport PNG albo EXR.
- **Odtwarzanie**: wybór dowolnego polecenia pokazuje render targety dokładnie po nim (Vulkan); *pokaż, co narysował draw* podświetla jego piksele. **Historia piksela**: kliknięcie piksela pokazuje każde polecenie, które go zapisało, z wartością po nim i informacją, czy się zmieniła.
- **Stan potoku**: shader (z linkiem do assetu Shader Graph albo VFX Graph), wejście wierzchołków, wiązania per set z nazwami z shaderów i podglądem każdego zasobu, push constants i bufory uniform rozpisane na pola, blend / depth / stencil / raster, viewport, scissor, render targety; **Bufory** jako tabela z układem albo surowo.

Przechwycenie trzyma kopie tego, co zapisał każdy krok, więc może trwać sekundę i zająć dużo pamięci GPU; *Limit MB* to ogranicza (większe tekstury są pomijane z informacją). Na WebGPU nie ma odtwarzania (migawki każdego kroku są). Gdy edytor działa pod RenderDoc, *Przechwyć w RenderDoc* zapisuje tę samą klatkę tam, z etykietami passów i nazwami obiektów silnika.

## 4. Asystenci AI

Narzędzia MCP edytora: `profiler_record` (kilka sekund i podsumowanie), `profiler_start` / `profiler_stop`, `performance_stats`, `frame_capture` i `frame_debugger_inspect`. Asystent znajdzie najdroższe strefy, passy GPU i funkcje i opisze dowolny pass przechwyconej klatki.

## Dla autorów funkcji renderera: jak sprawić, żeby twój pass był czytelny we Frame Debuggerze

Frame Debugger i tor GPU nic nie wiedzą o żadnej funkcji renderera: czytają render graph, listę poleceń RHI i nazwy obiektów RHI. Nowy pass pojawia się sam; to, co ułatwia czytanie:

- **Nazwij wszystko, co tworzysz**: `graph.createTexture("SSGI Trace", desc)`, `rhi::TextureDesc::name`, `rhi::BufferDesc::name`, potoki (`name` w opisie potoku, i `asset`, gdy pochodzi z assetu Shader Graph albo VFX Graph: okno do niego linkuje), layouty. Test pokrycia (`frame_capture_tests`, część `build.bat test`) psuje build, gdy pass, zasób albo potok nie ma nazwy.
- **Grupuj polecenia etykietami** w passach, które robią kilka rzeczy: `cmd.beginLabel("Cascade", i, color)` / `cmd.endLabel()` albo `rhi::ScopedLabel`. Każda grupa to węzeł drzewa, strefa na torze GPU (mierzona osobno, gdy profiler nagrywa) i grupa zdarzeń w RenderDoc. Etykiety nic nie kosztują, gdy nikt ich nie słucha.
- **Powiedz, jak pokazać teksturę**: `TextureDesc::visualize` / `RGTextureDesc::visualize` (`HdrColor`, `Depth`, `DepthReversed`, `NormalsView`, `NormalsWorld`, `MotionVectors`, `ShYCoCg`, `TileAtlas`, `Mask`, `Integer`). Podgląd pokaże ją tak bez kodu w debuggerze.
- **Oznaczaj draw calle tym, co rysują**: `if (cmd.capturing()) cmd.objectTag(mesh, material, entities, text)` przed draw: drzewo pokazuje nazwy, a zaznaczenie draw calla zaznacza encję. Poza przechwyceniem wywołanie od razu wraca.
- **Deklaruj w grafie, czego używasz** (`RGBuilder::read` / `write`, zasoby importowane), także bufory trzymane między klatkami: przechwycenie skopiuje je przed twoim passem, więc odtworzenie zacznie od właściwej zawartości.
- **Unikaj `Op::Native`** (surowy callback Vulkana): jego wnętrza nie widać w debuggerze i nie działa na WebGPU. Mogą go używać tylko miejsca z listy w teście pokrycia.

Metryka twojej funkcji (`perf::metric("MyFeature: probes", ...)`, grupa = twój pakiet) pojawi się w widoku Moduły, w statystykach i w bindingach `Chart` bez niczego więcej.

## Częste problemy

| Problem | Przyczyna i co zrobić |
|---|---|
| brak toru GPU | urządzenie nie ma zapytań o znaczniki czasu (część adapterów WebGPU, D3D11); mówi o tym podpowiedź pustej osi |
| strefy GPU trochę za wcześnie | bez skalibrowanych znaczników czasu (WebGPU, sterowniki bez `VK_EXT_calibrated_timestamps`) czasy GPU są ustawiane od chwili submit; podpowiedź podaje metodę |
| *Funkcje (próbki)* pokazują `[unknown]` | kod bez symboli: C# skompilowany przez JIT, sterowniki. Kod C# pokazuje głębokie profilowanie |
| przechwycenie pomija duże tekstury | *Limit MB* Frame Debuggera (domyślnie 1,5 GB) |
| w buildzie gry nie ma nakładki | Ustawienia projektu → Player → *Nakładka debug w buildach* albo start gry z `--debug-hud` |
