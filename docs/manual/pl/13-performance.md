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

Okno → Analiza → **Profiler** (Ctrl+7) → **Nagrywaj**, graj, **Stop**. Pasek: nagrywanie (Nagrywaj / Stop, Wyczyść, ile klatek trzymać), menu **Plik** (Otwórz, Zapisz, Eksport dla Perfetto, Zdalnie…) i **Opcje** (próbkowanie C++, głębokie profilowanie C#, polecenie edytora C++).

- **Wykres klatek**: klik wybiera klatkę, **przeciągnięcie zaznacza zakres klatek** dla tabel (*Wyczyść zakres* wraca do jednej klatki). Dymek rozbija klatkę na CPU wątku głównego, GPU i czekanie; trójkąt u góry to odśmiecanie C#, kropka — skok (ponad dwa razy średnia). ← / → przechodzą do poprzedniej i następnej klatki.
- **Oś czasu**: strefy per wątek w wybranej klatce. **Klik zaznacza strefę** i pokazuje pod osią jej szczegóły (czas, % klatki, wątek, tekst albo liczba, pamięć C#, plik i linia, wywołujący i wywoływani w tej klatce); ta sama strefa zaznacza się w zakładce Funkcje. Podwójny klik przybliża do strefy (na pustym miejscu: cała klatka), Ctrl+klik otwiera źródło (skrypty C# w edytorze kodu, C++ w edytorze z menu Opcje). Klik w nazwę wątku zwija jego tor do stref najwyższego poziomu. Czekanie (na GPU, swapchain, present) jest szare. Pod wątkami tory **GPU** każdego render graphu: grupy passów (*Shadows*, *Post-processing* › *Bloom*…), passy i grupy etykiet wewnątrz passów na zegarze CPU. Klik w strefę GPU pokazuje jej szczegóły; przechwycenie klatki we Frame Debuggerze uruchamia dopiero przycisk w szczegółach albo menu kontekstowe.
- **Funkcje**: **Drzewo** wywołań zakresu klatek (strefa wołana z dwóch miejsc to dwa węzły; czas całkowity, własny, wywołania, GC Alloc, maks., % klatki z paskiem; sortowanie w obrębie rodzica; *Rozwiń najdroższą ścieżkę*), **Lista** (każda strefa raz, z wywołującymi i wywoływanymi) i **Odwrócony** (od czasu własnego w górę). Źródło: *Strefy* albo *Próbki C++*. **Szukaj**, próg *> X ms* i **Następna najwolniejsza** znajdują to, co ważne.
- **Porównanie**: dwa zakresy klatek albo to nagranie i zapisane, strefa po strefie.
- **Moduły**: liczniki pogrupowane według pakietów, które je rejestrują (Renderowanie, Pamięć, Sieć, Fizyka, Nawigacja, Audio, Animacja, Assety, UI, Skrypty i każdy twój pakiet), jako wykresy po klatkach; czasy modułu się kumulują. Zwijana sekcja *Liczniki zaznaczonej klatki* pokazuje wartości wybranej klatki.
- **Pamięć**: **Zrób migawkę**: sterty GPU z budżetami, każda tekstura i każdy bufor z nazwą, rozmiarem i kodem, który go utworzył, sumy według rodzaju i twórcy, pula render graphu, sterta C#, proces. Dwie migawki pokazują, co się pojawiło, zniknęło albo urosło.
- **Próbkowanie C++** (Windows, menu Opcje): podczas nagrywania stosy wywołań wątków silnika tysiąc razy na sekundę; w Funkcjach źródło *Próbki C++* pokazuje każdą funkcję C++ według czasu własnego i całkowitego i strefę, w której była, także tam, gdzie nikt nie napisał strefy. Symbole pochodzą z plików PDB obok silnika.
- **Głębokie profilowanie C#** (menu Opcje, z potwierdzeniem): skrypty gry są budowane od nowa ze strefą w każdej metodzie, więc oś czasu pokazuje cały twój kod C#. Mocno spowalnia skrypty podczas nagrywania i nigdy nie trafia do buildu gry; do zwykłej pracy wyłącz.

Buildy gry: klient nagrywa po **F9** do `Profiles/client-*.meprof`, serwer dedykowany z `--profile [sekundy]`; pliki otwierasz przez *Otwórz...*. Z `--remote-profiler` (albo Ustawienia projektu → Player → *Zdalny profiler w buildach*) przycisk **Zdalnie...** w edytorze nagrywa działającego klienta albo serwer na tym komputerze i czyta jego statystyki (token gra wypisuje przy starcie).

Własne strefy: `using (Profiler.Zone("AI: paths")) { ... }` w C# (`.Arg(tekst)` / `.Arg(liczba)` dodaje wartość), `ME_PROFILE_SCOPE("Nazwa")` w C++. Własna metryka trafia wszędzie naraz: `Performance.Metric("AI", Unit.Milliseconds)` to strefa w nagraniach, licznik w widoku Moduły, wartość w statystykach i seria, którą `Chart` wiąże po nazwie.

## 3. Frame Debugger: klatka krok po kroku

Okno → Analiza → **Frame Debugger** → **Przechwyć**: następna klatka widoku Scene albo Game. Skróty: F11 w oknie, **Ctrl+F11** w całym edytorze, przycisk z aparatem na pasku widoku Scene.

- **Drzewo**: każdy graf (Scene view, Game view, podglądy) to korzeń, pod nim grupy passów zadeklarowane przez renderer (*Prepare*, *Shadows*, *Opaque*, *Post-processing* › *Bloom*…, każda funkcja renderera pod nazwą swojego wpisu), passy (wycięte przez graf ukryte albo szare: pole *Wycięte*), grupy etykiet, przejścia renderowania i każde polecenie: draw z obiektem, siatką i materiałem, dispatch, kopia, czyszczenie. Kolejne passy o tej samej nazwie są zwinięte („Bloom Down ×5”). Wiersz ma czas GPU z paskiem udziału w klatce, liczbę draw i dispatch, kolor rodzaju passa i znak ostrzeżenia (pominięta migawka, polecenia natywne). Wyszukiwanie dopasowuje też grupy; menu kontekstowe: rozwiń / zwiń wszystko, rozwiń do zaznaczenia, kopiuj ścieżkę. Pasek ścieżki nad szczegółami („Scene view › Post-processing › Bloom › Bloom Down #3”) przenosi do każdego przodka. Rozwinięcia i zaznaczenie przetrwają nowe przechwycenie tej samej sceny. Zaznaczenie grupy pokazuje jej podsumowanie (passy, czas, najdroższe w środku).
- **Nawigacja**: każda tekstura i bufor w szczegółach, stanie potoku i zasobach ma link **Pokaż** (podwójny klik też działa): przełącza na zakładkę Tekstury albo Bufory z tym zasobem. Zasób można **przypiąć** (*Przypnij*), żeby został w podglądzie przy przechodzeniu po poleceniach; pasek pod podglądem przechodzi po passach, które zapisały teksturę (Ctrl+← / Ctrl+→, Home / End). Klawisze podglądu: R / G / B / A kanały, F dopasuj, 1 skala 1:1; kursor nad miniaturą pokazuje powiększenie.
- **Tekstury**: dowolna tekstura klatki przed albo po dowolnym kroku: kanały, zakres wartości (automatyczny z histogramem albo własny), ekspozycja, mip, warstwa, ściana kostki, plaster 3D, głębia z zakresem, tryby zadeklarowane przez teksturę (normalne, wektory ruchu, atlas cieni jako kafelki, oświetlenie SH), szachownica pod przezroczystością, dokładna wartość pod kursorem, zoom z siatką pikseli, różnica dwóch momentów albo dwóch tekstur, eksport PNG albo EXR.
- **Odtwarzanie**: wybór dowolnego polecenia pokazuje render targety dokładnie po nim (Vulkan). Odtworzenie działa w tle (po krótkiej chwili od ostatniego kliknięcia), więc szybkie przechodzenie strzałkami nie blokuje okna. *Pokaż, co narysował draw* podświetla jego piksele. **Historia piksela**: kliknięcie piksela uruchamia w tle zadanie z postępem i przyciskiem *Anuluj*; wynik to każde polecenie, które zapisało piksel, z wartością po nim i informacją, czy się zmieniła.
- **Stan potoku**: shader (z linkiem do assetu Shader Graph albo VFX Graph), wejście wierzchołków, wiązania per set z nazwami z shaderów i podglądem każdego zasobu, push constants i bufory uniform rozpisane na pola, blend (kolor i alfa, operacje) / depth / stencil / raster, viewport, scissor, render targety z nazwami formatów; sekcje zwijane, *Kopiuj jako tekst*. **Bufory** jako tabela z układem albo surowo.

Przechwycenie trzyma kopie tego, co zapisał każdy krok, więc może trwać sekundę i zająć dużo pamięci GPU. Limit pamięci i liczbę trzymanych przechwyceń ustawisz w Preferencjach (sekcja Profiler) albo w menu „...” okna; większe tekstury są pomijane z informacją. Ostrzeżenia przechwycenia mieszczą się w jednej linii pod paskiem, rozwijane po kliknięciu. Na WebGPU nie ma odtwarzania (migawki każdego kroku są). Gdy edytor działa pod RenderDoc, *Przechwyć w RenderDoc* zapisuje tę samą klatkę tam, z etykietami passów i grup oraz nazwami obiektów silnika.

**Bezpieczeństwo odtwarzania.** Odtworzenie działa na kopiach, nigdy na zasobach gry. Bufory i tekstury, których zawartości przechwycenie nie ma (limit pamięci), są zerowane; pass, w którym taki bufor służy jako indeksy, wierzchołki albo argumenty draw / dispatch pośredniego, nie jest odtwarzany bez pytania — okno mówi dlaczego i pozwala odtworzyć z zerami (*Odtwórz mimo to*). Argumenty pośrednie są sprawdzane na CPU przed odtworzeniem. Jeśli mimo to sterownik zgubi urządzenie (*device lost*), dziennik podaje ostatnią akcję narzędzia (i informacje `VK_EXT_device_fault`, gdy sterownik je ma), a przy następnym otwarciu okno pokazuje notatkę z przyciskiem *Wyłącz automatyczne odtwarzanie*.

## 4. Asystenci AI

Narzędzia MCP edytora: `profiler_record` (kilka sekund i podsumowanie), `profiler_start` / `profiler_stop`, `performance_stats`, `frame_capture` i `frame_debugger_inspect`. Asystent znajdzie najdroższe strefy, passy GPU i funkcje i opisze dowolny pass przechwyconej klatki.

## Dla autorów funkcji renderera: jak sprawić, żeby twój pass był czytelny we Frame Debuggerze

Frame Debugger i tor GPU nic nie wiedzą o żadnej funkcji renderera: czytają render graph, listę poleceń RHI i nazwy obiektów RHI. Nowy pass pojawia się sam; to, co ułatwia czytanie:

- **Nazwij wszystko, co tworzysz**: `graph.createTexture("SSGI Trace", desc)`, `rhi::TextureDesc::name`, `rhi::BufferDesc::name`, potoki (`name` w opisie potoku, i `asset`, gdy pochodzi z assetu Shader Graph albo VFX Graph: okno do niego linkuje), layouty. Test pokrycia (`frame_capture_tests`, część `build.bat test`) psuje build, gdy pass, zasób albo potok nie ma nazwy.
- **Grupuj passy**: każda funkcja renderera (wpis w Ustawieniach projektu) ma już grupę z nazwą wpisu; gdy dodajesz kilka passów, które robią jedną rzecz, otocz je własną grupą. Grupa to węzeł drzewa Frame Debuggera, przedział na torze GPU profilera (czas od pierwszego do ostatniego passa w środku) i etykieta w RenderDoc. Grupy się zagnieżdżają i nic nie kosztują w klatce (tylko nazwa i indeks). Kolejne passy o tej samej nazwie (`Blur` w pętli) drzewo samo zwinie do „Blur ×4” z numerami `#1`…`#4` w środku — nie dopisuj numeru do nazwy.

  ```cpp
  void record(RenderContext& ctx) override {
      RGGroup outline(ctx.graph(), "Outline");           // do końca bloku
      ctx.drawRenderers("Outline Mask", ...);
      for (int i = 0; i < 4; ++i) ctx.fullScreen("Outline Blur", ...);   // "Outline Blur ×4"
      ctx.fullScreen("Outline Composite", ...);
  }
  ```

  ```csharp
  public override void Record(RenderContext ctx)
  {
      using (ctx.Group("Outline"))
      {
          ctx.DrawRenderers("Outline Mask", mask);
          ctx.FullScreen("Outline Blur", blur, maskTexture, ctx.CameraColor);
      }
  }
  ```

  Grupa otwarta i niezamknięta to błąd: w buildzie debug dziennik go zgłasza, a `compile()` zamyka ją sam. Test pokrycia ostrzega, gdy pass leży poza wszystkimi grupami.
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
| przechwycenie pomija duże tekstury | limit pamięci przechwycenia (Preferencje → Profiler albo menu „...” okna; domyślnie 1,5 GB) |
| pass „nie odtwarza się”, okno proponuje *Odtwórz mimo to* | bufor indeksów, wierzchołków albo argumentów pośrednich nie zmieścił się w limicie pamięci: podnieś limit albo odtwórz z zerami (obraz może być pusty) |
| notatka o utracie urządzenia przy otwarciu okna | poprzednia sesja zgubiła urządzenie GPU w czasie pracy narzędzia; notatka podaje ostatnią akcję. Wyłącz automatyczne odtwarzanie, jeśli się powtarza, i zgłoś ten opis |
| pass nie ma grupy, leży bezpośrednio pod grafem | funkcja renderera dodaje passy poza `RGGroup` / `ctx.Group`; zob. *Grupuj passy* wyżej |
| w buildzie gry nie ma nakładki | Ustawienia projektu → Player → *Nakładka debug w buildach* albo start gry z `--debug-hud` |
