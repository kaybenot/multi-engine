# Frame Debugger, profiler i API wydajności w grze

Status: **etapy 0–9** (rozpoznanie i projekt; nazwy, etykiety i metadane w RHI i grafie; przechwytywanie klatki; okno Frame Debuggera; odtwarzanie do zdarzenia i historia piksela; profiler CPU ze źródłem stref, argumentami i alokacjami; oś GPU, moduły i pamięć w profilerze; próbkowanie C++ i głębokie profilowanie C#; zdalny profiler gry, narzędzia MCP, przechwycenie w RenderDoc; API wydajności w grze, element `Chart`, nakładka debug i próbka nakładki wydajności). Dotyczy: `me.graphics` (RHI, render graph, backendy Vulkan i WebGPU), `me.render.universal`, `me.terrain`, `me.water`, `me.vfx`, `me.profiler`, `me.ui`, `me.netcode`, `me.net.enet`, rdzenia (`core/`), `Engine.Managed`, edytora. Pomiary: [profiler-benchmark.md](profiler-benchmark.md).

## 1. Cel

1. **Frame Debugger**: cała klatka krok po kroku (passy grafu, render passy wewnątrz passów `Custom`, każdy draw / dispatch / kopia / czyszczenie), tekstury przed i po każdym kroku, stan potoku, bufory, czasy GPU, odtwarzanie do dowolnego zdarzenia, historia piksela.
2. **Automatyczność**: nowy pass, funkcja renderera (C++ albo C#), pakiet albo zmiana kolejności passów pojawiają się w debuggerze bez zmian w jego kodzie.
3. **Profiler**: źródło stref, argumenty, alokacje C#, widok odwrócony, porównania, oś GPU zgrana z CPU, moduły z licznikami rejestrowanymi przez pakiety, głębokie profilowanie C#, próbkowanie C++.
4. **API wydajności w grze**: zawsze włączone, lekkie statystyki w rdzeniu (C++ i C#), własne metryki, historia, percentyle, element `Chart` w `me.ui`, nakładka debug w trybie natychmiastowym, gotowa nakładka wydajności.

## 2. Zasada nadrzędna

Debugger i profiler GPU czytają tylko z trzech źródeł, z których każdy kod renderujący i tak korzysta:

| Źródło | Co daje |
|---|---|
| render graph (`RenderGraph`) | passy, typy, zasoby, odczyty / zapisy, bariery, culling, czasy GPU |
| lista poleceń RHI (`rhi::CommandList`, `cmd::Op`) | każdy draw, dispatch, kopia, czyszczenie, `BeginRendering` z załącznikami, wiązania, push constants, etykiety |
| metadane obiektów RHI | nazwy tekstur, buforów, potoków, shaderów; refleksja SPIR-V (nazwy wiązań i pól struktur) |

Funkcje renderera mogą dodać nazwy i etykiety (`cmd.beginLabel`, `ScopedLabel`), ale debugger działa bez nich. Jedyne zdarzenie nieprzezroczyste to `Op::Native`. Specjalne widoki zasobów (atlas, kaskady, wektory ruchu, SH) są sterowane **wskazówką wizualizacji** zadeklarowaną przy tworzeniu tekstury (`rhi::VisualizeHint`, `RGTextureDesc::visualize`), nie kodem w debuggerze. To samo dla statystyk w grze: pakiety rejestrują swoje metryki, API i wykresy nie znają ich z nazwy.

## 3. Stan obecny (rozpoznanie, sprawdzone w kodzie)

### 3.1. Passy grafu

Wszystkie passy dodaje `RenderGraph::addPass` (73 wywołania w `packages/`; poza testami żaden kod nie nagrywa pracy GPU klatki poza grafem). Konfiguracja „wszystko włączone” (cienie, SSGI, SSR, GTAO, contact shadows, TAA, MSAA, mgła wolumetryczna, chmury, woda, teren, VFX, skinning, post-processing, siatka edytora):

| Grupa | Passy (typ) | Plik |
|---|---|---|
| Przygotowanie | Skinning (Custom), Terrain Upload (Custom), VFX Simulation (Custom), VFX Lights & Sort (Custom) | `SceneRenderer.cpp`, `TerrainRenderer.cpp`, `me.vfx/render/Vfx.cpp` |
| Cienie | Shadows (Custom: kaskady słońca jako warstwy tablicy, kafelki atlasu świateł lokalnych, każdy jako osobny `beginRendering`) | `SceneRenderer.cpp` |
| Niebo i atmosfera | Sky Transmittance, Sky Multiple Scattering, Sky View, Sky Cubemap, Sky Harmonics, Aerial Perspective (Compute); Sky, Aerial Perspective (apply) (Raster) | `Sky.cpp` |
| Chmury, mgła | Cloud Shadows, Cloud Ambient, Clouds (Compute), Clouds (apply) (Raster); Fog Inject, Fog Integrate (Compute), Fog (Raster) | `Clouds.cpp`, `Fog.cpp` |
| Woda | Water Spectrum, Water Waves, Water Slopes (Compute), Water Background (Transfer), Water, Underwater (Raster) | `WaterRenderer.cpp` |
| Głębia i ekran | Object Motion, Depth Prepass (Raster), MSAA Resolve (prepass), MSAA Far Depth (Raster), Depth Pyramid, Depth Range (Compute), Depth Range Clear / Readback (Transfer), Contact Shadows, GTAO, GTAO Blur, SSR, SSGI Trace / Temporal / Filter, Color History (Compute) | `SceneRenderer.cpp`, `ScreenEffects.cpp`, `ScreenSpaceGI.cpp` |
| Scena | Opaque / Opaque (MSAA), Grid, Transparent, Clear (Raster), VFX Depth / VFX Scene Color (Transfer), MSAA Resolve (Raster) | `SceneRenderer.cpp`, `me.vfx/render/Vfx.cpp`, `ScreenEffects.cpp` |
| Post-processing | Camera Motion, TAA History Clear, TAA Resolve, Exposure Reset / Histogram Clear / Histogram / Exposure / Readback, Bloom Prefilter / Down / Up, Color Grading LUT, Uber Post, Encode sRGB, Depth Of Field, Motion Blur | `PostProcess.cpp`, `ScreenEffects.cpp` |
| Renderer features | dowolne nazwy (`drawRenderers`, `fullScreen`, `blit`, passy C++ i C# przez `RenderContext`) | `RendererFeatures.cpp`, `ManagedFeatures.cpp` |

Passy `Custom` bez widocznego wnętrza: **Skinning**, **Shadows**, **VFX Simulation**, **VFX Lights & Sort**, **Terrain Upload**. Innych nie ma (renderer features z C# idą przez `RenderContext` jako passy Raster).

**Grafy na klatkę.** Jeden `SceneRenderer` ma jeden `RenderGraph`, ale `render()` wołane kilka razy na klatkę buduje go od nowa za każdym razem. Edytor: widok sceny i widok gry tym samym rendererem (`EditorViewport.cpp`: `scene_->render` dwa razy, gra z `setTarget(gameTarget_)`), plus osobne renderery podglądów (Shader Graph `Preview`, `VfxPreview`, `Thumbnails`: po kilka miniatur na klatkę). Klient gry: jeden renderer, jeden graf. Dziś czasy GPU mierzy tylko pierwszy graf klatki (`timedFrame_`), do 64 passów (`kMaxTimedPasses`).

**Co omija graf.** Wgrania przy tworzeniu zasobów (`Device::immediate`: siatki, tekstury, mapy cieni przy zmianie rozmiaru) — poza klatką, nie należą do niej. `Op::Native`: tylko UI ImGui w `AppWindow` (po wszystkich grafach, na swapchainie). Ręczne bariery w passach `Custom` (Skinning: `MemoryBarrier` między compute a wejściem wierzchołków) są w liście poleceń passa, więc debugger je widzi.

### 3.2. Obiekty RHI i nazwy

- `BufferDesc::name`, `TextureDesc::name`, `GraphicsPipelineDesc::name`, `ComputePipelineDesc::name`, `createShader(code, name)` istnieją, ale backend Vulkana ich nie przekazuje do sterownika (`VK_EXT_debug_utils` tylko dla messengera walidacji, `VulkanDevice.cpp` zeruje `desc.name`, bo wskaźnik nie żyje dłużej niż wywołanie). Rendery wołają `createTexture` 44 razy, `createBuffer` 45 razy, `create*Pipeline` 19 razy (poza backendami); nazwę ma około 35 z nich. Tekstury tymczasowe grafu dostają `TextureDesc` bez nazwy (nazwa jest tylko w grafie). Układy (`ResourceSetLayout`, `PipelineLayout`) nie mają pola nazwy.
- **Refleksja**: Slang nie zapisuje dziś refleksji (`me_add_shaders` w `cmake/Packages.cmake`). SPIR-V z `slangc` ma `OpName` / `OpMemberName` (nazwy zmiennych i pól struktur) oraz dekoracje `DescriptorSet` / `Binding` / `Offset`, więc backend może je przeczytać przy `createShader` (jeden przebieg po słowach SPIR-V, tylko przy tworzeniu). Tak samo dla shaderów Shader Graph i VFX Graph (skompilowane assety to SPIR-V). WGSL (WebGPU): `WgslFixup` już parsuje deklaracje `@group/@binding`.

### 3.3. Pierścień danych klatki i pule deskryptorów

- `SceneRenderer::FrameRing` (per ramka w locie): bufor `Upload` z danymi klatki, bloki materiałów, światła, instancje; pule zestawów (`pools`, `inputPools`, `skinPools`) i bufor wyjścia skinningu. `beginRingFrame` resetuje wszystko, gdy slot wraca (co 2 klatki).
- Osobne pule per klatka mają też `Clouds`, `Fog`, `PostProcess`, `ScreenEffects`, `TerrainRenderer`, `WaterRenderer` (reset w ich `beginFrame`), a `Vfx` i materiały mają pule trwałe (`freeable`).
- Wniosek dla odtwarzania: zestawy z pul per klatka są nieważne po resecie (2 klatki później), a pamięć `Upload` jest nadpisywana. „Zatrzymanie” klatki w ośmiu właścicielach pul byłoby rozproszone po rendererze. Zamiast tego (§5.5) backend w klatce capture zapisuje opis każdego zestawu (układ + zapisy) i zawartość pamięci `Upload`, a odtwarzanie odtwarza zestawy we własnej puli. Renderer się nie zmienia.

### 3.4. Formaty i kopiowanie

| Przypadek | Migawka | Podgląd |
|---|---|---|
| kolor 8 / 16 / 32-bit, R11G11B10 | `copyTexture` do tekstury tego samego formatu | shader podglądu (§5.7) |
| głębia (D32F, D24S8, D16), stencil | `copyTexture` (Vulkan: dozwolone dla tego samego formatu) | głębia z mapowaniem zakresu; stencil osobno (aspekt) |
| MSAA | kopia wielopróbkowa (ta sama liczba próbek) | średnia próbek albo wybrana próbka w shaderze podglądu |
| tablice, kostki, mipmapy, 3D | cała tekstura | warstwa / ściana / mip / plaster |
| formaty skompresowane | nie są celami renderowania; tekstury assetów pokazuje się bez migawek (nie zmieniają się w klatce) | |
| WebGPU, głębia | `copyTextureToTexture` głębi jest dozwolone tylko dla całej tekstury i niektórych formatów (`depth24plus` nie da się kopiować) | migawka głębi `depth24plus` pomijana z informacją |

Warunek konieczny: tekstura ma użycie `TransferSrc`. Tymczasowe w trybie capture dostają je w grafie. Dla trwałych (importowanych) urządzenie z włączonym `ContextSettings::frameCapture` dodaje `TransferSrc` do każdej tekstury przy tworzeniu (edytor zawsze; klient gry na żądanie, etap 9). Koszt: na kartach desktopowych `TransferSrc` nie wyłącza kompresji (mierzone w etapie 1).

### 3.5. Profiler

- 71 stref w C++ (`ME_PROFILE_SCOPE`); najwięcej w sieci (`MapInstance`, `ServerHost`, `ClientHost`) i rendererze. Bez stref: fizyka (Jolt), audio, nawigacja poza `NavigationSystem`, ładowanie assetów, UI (2 strefy), skrypty C# poza automatycznymi (systemy, handlery, zdarzenia), tłumaczenie listy poleceń (mierzone osobno jako `lastTranslateMs`), submit / present / czekanie na płot. **Czekanie na GPU nie jest widoczne**: `beginFrame` czeka na płot klatki sprzed dwóch bez strefy.
- Wątki: nazwy tylko w nagraniu, jako „Thread N” (kolejność utworzenia bufora); żaden wątek nie ma nazwy systemowej (`SetThreadDescription` nie jest używane).
- Jeden globalny `Sink` (`profiling::sink()`), tylko podczas nagrywania.

### 3.6. Pod etap 8

- **Sieć**: klient ma `ClientHost::Stats` (snapshoty, bajty odebrane), `PredictionStats::roundTripMs` (RTT z potwierdzeń komend, wygładzony), `renderTick` vs `latestServerTick` (bufor interpolacji); serwer: `MapInstance::Stats` (bajty niezawodne / zawodne, snapshoty, `tickMs`, `tickMsAverage`). ENet ma natywnie RTT, wariancję RTT (jitter) i utratę pakietów per peer, ale `ITransport` ich nie wystawia. Brak: utraty pakietów, jittera i przepustowości per klient w API.
- **Znaczniki czasu GPU**: już dziś stale włączone dla pierwszego grafu (2 zapytania na pass). Koszt mierzony w etapie 1; na WebGPU tylko z `timestamp-query`, D3D11 bez zapytań.
- **UI gry** rysuje przez `ImDrawList` (prostokąty z zaokrągleniem, obrazy, tekst, przycinanie): ImGui łączy wszystko w kilka draw calli na listę. Wykres to `AddPolyline` (wygładzane linie), `AddRectFilled` (słupki), `AddConvexPolyFilled` (obszary) w tym samym buforze: zero dodatkowych passów.

## 4. Pomiar odniesienia

Commit 37db309, Release, `render_bench` (sceny simple, many, outdoor, vfx z MultiShowcase), 1920×1080. Wyniki i metoda: [profiler-benchmark.md](profiler-benchmark.md). Kopia binariów odniesienia: `build\prof-baseline` (do pomiarów A/B na przemian w jednej sesji, jak w [rhi-benchmark.md](rhi-benchmark.md)).

## 5. Projekt: Frame Debugger

### 5.1. Wybrane podejście

Przechwycenie jednej klatki w trybie capture, z migawkami po każdym kroku i odtwarzaniem do zdarzenia:

1. „Capture” uzbraja `FrameCaptureHub` (`me/render/FrameCapture.h`, jeden na proces). Następna klatka urządzenia (`Device::frameNumber`) zapisuje każdy graf, którego etykieta pasuje do filtra (widok sceny, widok gry, wszystkie).
2. Graf w trybie capture kompiluje się **bez aliasowania**: każda tekstura i bufor tymczasowy ma własny obraz z dodanym `TransferSrc`, przekazany na własność przechwyceniu (zwalniany razem z nim, nie wraca do puli). Nic się nie nadpisuje.
3. Każdy pass nagrywa się do osobnej listy (bariery grafu, etykieta passa, `beginRendering`, polecenia passa, `endRendering`). Graf kopiuje ją do listy klatki i dokłada polecenia migawek:
   - przed passem: migawka każdej importowanej tekstury, którą pass czyta, a której jeszcze nie ma (stan „na początku klatki”),
   - po każdym `EndRendering` wewnątrz passa: migawka załączników tego render passa (kaskada, kafelek atlasu),
   - po passie: migawka każdej tekstury i bufora, które pass zapisał.
   Migawka = bariera do `TransferSrc`, `copyTexture` / `copyBuffer` do zasobu przechwycenia, bariera z powrotem. Stan „przed krokiem” zasobu to ostatnia migawka przed nim.
4. Przechwycenie zachowuje bajty poleceń każdego passa. Stan każdego zdarzenia (potok, zestawy, offsety, push constants, bufory wierzchołków / indeksów, viewport, scissor, render targety) liczy `CaptureState` przez przejście strumienia od początku passa: zero pracy GPU.
5. Odtwarzanie (§5.5) i historia piksela działają na kopiach należących do przechwycenia.

**Rozważone alternatywy**:

- *Ponowne renderowanie klatki z punktem zatrzymania* (prościej): klatki nie są powtarzalne (TAA, historie SSR / SSGI, cache cieni, czas gry, symulacja VFX), więc zatrzymanie w passie N pokazałoby inną klatkę niż ta, którą użytkownik ogląda. Odrzucone jako podstawa.
- *Tylko zewnętrzne narzędzie* (debugger grafiki przechwytujący proces): nie działa wewnątrz edytora jako okno, nie zna encji, materiałów ani grafu. Zostaje jako dodatek (etap 9: etykiety i nazwy z etapu 1 trafiają tam same).

### 5.2. Nowe polecenia RHI i koszt

| Polecenie | Po co | Koszt poza capture |
|---|---|---|
| `beginLabel(text, color)` / `endLabel()` / `marker(text)` (`Op::BeginLabel`, `EndLabel`, `Marker`; tekst kopiowany do listy) | grupy w drzewie debuggera, etykiety w zewnętrznych narzędziach | graf: 2 polecenia na pass (zapis ~32–64 B); backend: `vkCmdBeginDebugUtilsLabelEXT` tylko gdy `VK_EXT_debug_utils` jest włączone, inaczej `break` w `switch` |
| `ScopedLabel` (RAII) | grupy w kodzie renderera | jw. |
| `objectTag(ObjectTag)` (`Op::ObjectTag`: encja, asset siatki, materiał, warstwa) | „kto” rysuje (podświetlenie, filtr po encji) | **brak**: metoda wraca od razu, gdy lista nie jest w trybie capture (`CommandList::capturing()`); w capture jedno polecenie przed drawem |

Etykiety i znaczniki nie mają wpływu na GPU. Pomiar kosztu per draw: [profiler-benchmark.md](profiler-benchmark.md), etap 1.

### 5.3. Nazwy, metadane, refleksja

- `Device::setDebugName` nie jest potrzebne: nazwy idą w opisach (`TextureDesc::name`, ...), backend kopiuje je do własnego rekordu (żyją tyle co obiekt) i przekazuje do sterownika (`vkSetDebugUtilsObjectNameEXT`, `label` w WebGPU), gdy narzędzia debug są włączone.
- `PipelineLayoutDesc::name`, `createSetLayout(bindings, name)`: nazwy układów.
- Tekstury tymczasowe grafu dostają nazwę z grafu.
- `Device::describe(handle)` (wirtualne, nie na draw): nazwa, opis, dla widoku: tekstura i zakres; dla potoku: shadery i ich refleksja; dla zestawu (w capture): układ i zapisy.
- Refleksja SPIR-V przy `createShader` (Vulkan): wiązania (set, binding, typ, nazwa), bloki push constants i UBO jako lista pól (nazwa, offset, typ). WebGPU: wiązania z deklaracji WGSL.
- W buildach Debug: brak nazwy przy `createTexture` / `createBuffer` / `create*Pipeline` = ostrzeżenie w logu z miejscem wywołania (`std::source_location` w domyślnym argumencie `name`). Test pokrycia (§5.8) psuje `build.bat test`.

### 5.4. Model przechwycenia

```
FrameCapture
  frame (numer urządzenia), backend, poziom, czas, ostrzeżenia (limit pamięci, migawki pominięte)
  graphs[]           (etykieta: "Scene view", "Game view", "Preview: ...")
    passes[]         (nazwa, typ, culled, czas GPU, dostępy z uchwytami zasobów, bariery)
      commands       (bajty listy passa: polecenia RHI)
      events[]       (indeks polecenia, rodzaj, rodzic: etykieta / render pass, numer render passa)
      snapshots      (zasób -> migawka "po passie"; render pass -> migawki załączników)
  resources[]        (nazwa, opis, importowany?, pierwszy / ostatni pass, rozmiar, wskazówka wizualizacji,
                      migawki: początek klatki, po każdym zapisie)
  device data        (zestawy z opisem, zawartość pamięci Upload, nazwy obiektów, refleksja potoków)
```

Drzewo w oknie: klatka → graf → pass → etykiety (z listy) → render pass (`BeginRendering`…`EndRendering`) → zdarzenia. Pass bez etykiet i bez render passów pokazuje zdarzenia płasko. Zapis do pliku (etap 9): `.mecap` = JSON (struktura, stany, nazwy) + surowe dane migawek (mip 0, kolor przekonwertowany do RGBA16F / głębia R32F), bez odtwarzania.

### 5.5. Odtwarzanie do zdarzenia

Pass P, zdarzenie N. Jedna lista natychmiastowa (`Device::immediate`, poza klatką, po `waitIdle`):

1. zasoby importowane, których P dotyka: kopia bieżącej (żywej) zawartości do tekstur tymczasowych,
2. przywrócenie stanu „przed P” z migawek: do zasobów importowanych i do kopii tymczasowych należących do przechwycenia,
3. zestawy z pul per klatka: odtworzone z zapisanych opisów w puli przechwycenia; polecenia `BindSets` przemapowane,
4. pamięć `Upload`: zawartość z chwili przechwycenia podstawiona na czas odtwarzania (procesor nie pisze w tym czasie: odtwarzanie jest między klatkami),
5. polecenia P od początku do N (bariery grafu włącznie), domknięcie otwartego render passa i etykiet,
6. kopie celów renderowania (i zapisanych zasobów) do tekstur wyniku,
7. przywrócenie żywej zawartości zasobów importowanych (krok 1) i pamięci `Upload`.

**Jak to zrobiono (etap 4).** Zamiast przywracania i zapisywania żywych zasobów (pkt 1 i 7) odtwarzanie działa w całości na kopiach należących do przechwycenia (`FrameCaptureReplay.cpp`), co jest prostsze i bezpieczniejsze: tekstury i bufory grafu, których dotykają polecenia passa do zdarzenia N, dostają kopie wypełnione migawkami „przed P” i ustawione w układ, jakiego pass oczekuje na starcie (`CapturePass::layoutsBefore`, liczone z planu barier grafu; dla zasobów spoza grafu: stary układ pierwszej bariery passa); bufory pamięci `Upload` dostają kopie z bajtami, które zapisała przechwycona klatka; zestawy zasobów są tworzone od nowa z zapisanej zawartości i wskazują kopie; polecenia passa (w tym bariery, render passy, kopie, czyszczenia, draw / dispatch pośrednie) są przepisywane na kopie. Obiekty, których klatka nie zmienia (tekstury materiałów, siatki, potoki, samplery), są używane bez zmian, o ile nadal istnieją. Wynik: kopie tekstur zapisywanych przez pass w stanie po zdarzeniu N. Dwa sloty (zdarzenie i zdarzenie wcześniej) dają widok „przed / po poleceniu” i różnicę („co narysował ten draw”).

Test (`frame_capture_tests`, scena z każdym efektem): odtworzenie każdego passa do jego ostatniego polecenia daje bit w bit migawkę po passie (42 passy, 42 tekstury na Vulkanie Full; 41 na Compat, także `ME_VULKAN_MAX_API=1.1`), a odtworzenie do bariery otwierającej pass (tekstury, które zachowują zawartość) — migawkę przed passem (9 tekstur). Operacje niedeterministyczne (atomiki z kolejnością zależną od GPU, np. sortowanie cząstek VFX z równymi kluczami) mogą dać różnice; w scenie testu ich nie było.

Ograniczenia (opisane w oknie):

- zasób spoza grafu, który pass zapisuje (np. bufory cząstek VFX, jeśli nie są zadeklarowane w grafie), jest w stanie bieżącym, nie z chwili przechwycenia,
- obiekt zniszczony od przechwycenia (zmiana rozmiaru okna, przeładowany materiał) wyłącza odtwarzanie tego passa z informacją,
- WebGPU: tylko migawki (bez odtwarzania): zestawy są zmiennymi rekordami tworzonymi przy rysowaniu, a podstawienie pamięci `Upload` wymaga osobnej ścieżki zapisu. `Caps::frameCaptureReplay = false`.

Odtwarzanie zastąpiło `SceneRenderer::setDrawLimit` i listę `RenderStats::calls` (usunięte w etapie 4).

### 5.6. Historia piksela (uproszczona)

Dla piksela (x, y) celu renderowania T: lista zdarzeń passów, które piszą do T (draw / clear / dispatch / kopia) — z drzewa. Dla każdego: odtworzenie do zdarzenia i odczyt jednego piksela (kopia 1×1 do bufora `Readback`), wartość i czy się zmieniła. Test głębi: wartość głębi przed i po oraz porównanie z ustawieniem potoku; odrzucenie przez blend / maskę zapisu: z potoku. Pełne przyczyny odrzucenia fragmentu (test stencil per fragment, discard w shaderze) → „Otwarte sprawy”.

### 5.7. Podgląd zasobów

Wspólny shader podglądu (`frame_debug_view.slang`, compute) zamienia migawkę dowolnego formatu na RGBA8 do wyświetlenia: kanały R / G / B / A osobno, zakres (min / max), ekspozycja, gamma, mip / warstwa / ściana / plaster, MSAA (średnia albo próbka), głębia z mapowaniem zakresu (także odwróconej), tryby ze wskazówki wizualizacji:

| `VisualizeHint` | Widok |
|---|---|
| `None` | kolor / wartość |
| `DepthReversed` | głębia 1 = blisko |
| `NormalsView` | `n * 0.5 + 0.5` |
| `MotionVectors` | kierunek jako barwa, długość jako jasność |
| `ShYCoCg` | SH L1 w YCoCg: odcień i kierunek |
| `TileAtlas` | siatka kafelków nałożona na obraz |
| `HdrColor` | ekspozycja + ACES |

Wartość pod kursorem: odczyt jednego teksela z migawki (dokładna wartość, nie z obrazu podglądu). Histogram: compute na migawce (64 przedziały w zakresie). Eksport: PNG (z podglądu) i EXR (surowe float, bez kompresji).

### 5.8. Test pokrycia

`render_tests --gpu` (część „frame capture coverage”): sceny z każdą funkcją, przechwycone, sprawdzone:

- każde polecenie listy grafu leży w passie (graf nagrywa wszystko w passach; polecenia między passami to tylko jego bariery),
- każdy zasób grafu, każda tekstura / bufor / potok użyty w poleceniach ma nazwę,
- każdy pass ma czas GPU (gdy urządzenie ma znaczniki czasu),
- każdy `BeginRendering` ma załączniki rozpoznane jako widoki znanych tekstur,
- `Op::Native` występuje tylko w miejscach z listy dozwolonych (w grafie: żadne).

### 5.9. Poziomy i backendy

| | Vulkan Full | Vulkan Compat | WebGPU |
|---|---|---|---|
| etykiety w narzędziach | tak (`VK_EXT_debug_utils`) | tak | `pushDebugGroup` |
| przechwycenie, migawki | tak | tak | tak (bez migawek `depth24plus`) |
| stan zdarzeń, refleksja | SPIR-V | SPIR-V 1.3 | WGSL (wiązania) |
| odtwarzanie, historia piksela | tak | tak | nie (`Caps::frameCaptureReplay`) |
| czasy GPU | tak | tak | z `timestamp-query` (D3D11: brak) |

### 5.10. Zarządzanie pamięcią migawek

Limit (Preferencje → Profiler → „Pamięć przechwycenia”, domyślnie 1,5 GB). Przed migawką graf liczy jej rozmiar; po przekroczeniu limitu: migawki tekstur większych niż 1/16 limitu robione z mipa 1 (połowa rozdzielczości, przez `blit`... brak w RHI, więc pomijane), pozostałe pomijane; każda pominięta ma wpis w oknie („pominięto: limit pamięci”). Nigdy awaria.

## 6. Projekt: profiler

- **Deskryptor strefy** (`profiling::ZoneDesc`: nazwa, plik, linia, funkcja, kolor, flaga „czekanie”): statyczny obiekt w makrze, przekazywany jako wskaźnik (koszt jak dziś: jeden wskaźnik). `ME_PROFILE_SCOPE_TEXT(name, text)`, `ME_PROFILE_SCOPE_VALUE(name, value)`, `ME_PROFILE_WAIT(name)`.
- **Kilku odbiorców**: `Sink` zostaje jednym wskaźnikiem (rekorder albo multiplekser); `Performance.Watch` instaluje lekki odbiornik, który sumuje czas wybranych deskryptorów (porównanie wskaźników), więc strefy nieobserwowane bez nagrywania kosztują dalej jedno sprawdzenie wskaźnika.
- **C#**: `Profiler.Zone(name, [CallerFilePath], [CallerLineNumber])`, alokacje (`GC.GetAllocatedBytesForCurrentThread`) na wejściu i wyjściu strefy, odśmiecania jako strefy (`GC.RegisterForFullGCNotification` nie działa w trybie współbieżnym; zamiast tego licznik `GC.CollectionCount` i `GC.GetTotalPauseDuration` odczytywane co klatkę).
- **Format `.meprof`**: nowe pola opcjonalne (`zoneInfo`: plik, linia, funkcja; `args`; `alloc`; `gpu`: strefy toru GPU; `modules`; `samples`); stare pliki bez nich wczytują się bez zmian.
- **Oś GPU**: strefy passów i etykiet z grafu (znaczniki czasu), kalibracja z CPU przez `VK_EXT_calibrated_timestamps` (gdy jest), inaczej przez pomiar znacznika na początku klatki i czasu `submit` (przybliżenie opisane w oknie).
- **Moduły**: `profiling::registerCounter(module, name, unit)` — pakiety rejestrują swoje; profiler pokazuje grupy bez znajomości nazw.
- **Próbkowanie C++** (Windows): wątek próbkujący `SuspendThread` + `GetThreadContext` + `RtlVirtualUnwind` / `StackWalk64` na zarejestrowanych wątkach silnika, symbole z PDB (`SymFromAddr`, DbgHelp), 1 kHz.
- **Głębokie profilowanie C#**: generator źródeł albo przepisanie IL po kompilacji (decyzja po pomiarze w etapie 7).

### 6.1. Wykonanie (etap 6)

- **Oś GPU**: `profiling::GpuZone` (nazwa, tor = etykieta grafu, głębokość, początek i koniec na zegarze `steady_clock`) i `Sink::gpu`; rekorder włącza `profiling::gpuTimeline()` na czas nagrywania. `RenderGraph::readTimings` (wyniki sprzed `kFramesInFlight` klatek) wysyła wtedy każdy zmierzony pass każdego wykonania grafu. Grupy etykiet wewnątrz passów innych niż Raster (kaskady, kafelki atlasu, systemy VFX, sortowanie, upload terenu) dostają własne znaczniki czasu: pass jest nagrywany do osobnej listy i kopiowany do listy klatki z `WriteTimestamp` po `BeginLabel` i przed `EndLabel` (`spliceTimedLabels`), tylko na Vulkanie (WebGPU dopuszcza znaczniki tylko na granicach passów) i tylko podczas nagrywania profilera — bez nagrywania nic się nie zmienia.
- **Kalibracja**: `Device::calibrateTimestamps` — Vulkan z `VK_KHR_calibrated_timestamps` (albo EXT), domeny DEVICE i QPC / CLOCK_MONOTONIC (QPC przeliczany tak samo jak `steady_clock` w MSVC); bez nich (WebGPU, sterowniki bez rozszerzenia) przybliżenie: pierwszy pass klatki zaczyna się w chwili `submit` tej klatki (`Device::submitTime`), więc przy zajętym GPU strefy mogą wypaść trochę za wcześnie. Sposób jest zapisany w nagraniu (`gpuClock`) i pokazany w podpowiedzi strefy.
- **Okno**: tory „GPU: <graf>” pod wątkami w Timeline (strefy zachodzące na wybraną klatkę CPU: zwykle praca poprzednich klatek), podpowiedź z grafem, passem i sposobem zegara; kliknięcie otwiera Frame Debugger z nowym przechwyceniem tego grafu i zaznacza pass (`FrameDebuggerView::selectPass`). `profiler_record` (MCP) podaje najdroższe passy i grupy GPU.
- **Moduły**: liczniki nagrania to metryki `perf` (etap 8) z grupą i jednostką, zapisane w `.meprof` (`counterInfo`). Widok „Moduły” pokazuje grupy (Frame, Rendering, Memory, Network, Server, Physics, Navigation, Audio, Animation, Assets, UI, Scripts i każdą grupę pakietu) z wykresem na licznik; czasy jednego modułu są skumulowane. Pakiety rejestrują metryki same: fizyka (symulacja, ciała, aktywne ciała), nawigacja (agenci, ścieżki, węzły A*, kolejka, czas), audio (zdarzenia, dźwięki, głosy 3D), animacja (siatki i wierzchołki skinningu), assety (upload, streamowane komórki i bajty), sieć (bajty niezawodne / zawodne wysłane i odebrane, wiadomości, snapshoty), UI (dokumenty, czas aktualizacji i layoutu), skrypty (czas systemów C#, zdarzenia klienta i serwera). Okno nie zna żadnej z tych nazw.
- **Pamięć**: widok „Pamięć” — stan bieżący (statystyki) i migawki na żądanie: sterty GPU (`Device::memoryHeaps`: budżety VMA na stertę), każda tekstura i bufor z rejestru obiektów RHI (nazwa, rodzaj z użycia: tekstury, render targety, siatki, bufory, upload / odczyt; rozmiar; plik i linia utworzenia), sumy według rodzaju i według pliku, który je utworzył (kategoria „kto” bez list w kodzie profilera), pula render graphu, migawki Frame Debuggera, sterta C#, pamięć procesu; porównanie dwóch migawek (zmiany według kategorii i zasobów: nowe, zniknięte, zmienione).
- **`.meprof` wersja 3**: `gpu`, `gpuClock`, `counterInfo` — opcjonalne, pliki wersji 1 i 2 wczytują się bez zmian.

### 6.2. Wykonanie (etap 7)

- **Próbkowanie C++** (Windows x64, `Sampler.cpp`): wątek próbkujący co 1 ms (`timeBeginPeriod(1)`) wstrzymuje po kolei nazwane wątki silnika (`profiling::setThreadName` rejestruje uchwyt wątku), czyta kontekst, **kopiuje wierzch stosu** (48 KB, granica z TEB), wznawia wątek i dopiero potem rozwija kopię (`RtlLookupFunctionEntry` / `RtlVirtualUnwind`, rejestry wskazujące na stos przesunięte do kopii, SEH na wypadek odczytu poza nią). Podczas wstrzymania nic nie bierze blokady (sterta, loader, tablice funkcji dynamicznych JIT-a), więc nie ma zakleszczeń z wątkiem, który ją trzymał. Do 30 ramek na próbkę, pierścień 120 tys. próbek (~30 MB). Symbole przy zamianie nagrania na `Capture` (DbgHelp: `SymFromAddr`, `SymGetLineFromAddr64`, moduł), pamięć podręczna adresów; kod bez symboli (C# z JIT-a, sterowniki) jako `[moduł]`. Build Release ma teraz osobne PDB (`/Zi /FS`, `/DEBUG /OPT:REF /OPT:ICF`: kod bez zmian).
- **Widok „Funkcje (próbki)”**: czas własny i całkowity funkcji w wybranych klatkach (próbki × odstęp), strefa, w której funkcja spędziła najwięcej próbek (`zoneAt`: najgłębsza otwarta strefa wątku w chwili próbki), wywołujący i wywoływani wybranej funkcji ze stosów. Próbki trafiają do `.meprof` (`samples`, `sampleStacks`, `functions`). Na żywo widok czeka na koniec nagrania (rozwiązywanie symboli 4 razy na sekundę byłoby za drogie).
- **Głębokie profilowanie C#**: decyzja — przepisanie **źródeł** przed kompilacją (Roslyn, `Engine.Tools instrument`), nie IL po kompilacji: Roslyn jest już w narzędziach silnika (ta sama kopia, która buduje skrypty), nie trzeba dodatkowej biblioteki do przepisywania IL, a przepisane źródła przechodzą przez te same generatory i analizatory. Strefa (`Profiler.Deep(ref site, "Typ.Metoda", plik, linia)`, statyczne pole miejsca na metodę) trafia na początek każdej metody, konstruktora i akcesora z ciałem, w linii pierwszej instrukcji, a kopia zaczyna się od `#line 1 "<oryginał>"`: błędy, debugger i ślady stosu wskazują prawdziwy kod. Pominięte: metody `async` i iteratory (strefa kończyłaby się na innym wątku), lambdy i funkcje lokalne (w strefie swojej metody), `[UnmanagedCallersOnly]`. Włączenie: przełącznik w oknie profilera zapisuje `Library/DeepProfile.props` (importowany przez `Library/Engine.props`, który zna cel `managed/DeepProfile.targets`) i buduje skrypty; build gry nigdy go nie ma (plik jest tylko w `Library/` edytora), `Game.Editor` zostaje bez zmian. Koszt bez nagrywania: jedno sprawdzenie na wywołanie metody; z nagrywaniem: strefa na każde wywołanie (pomiar w [profiler-benchmark.md](profiler-benchmark.md)).
- **Testy**: `engine_tests` „C++ sampling” (gorąca funkcja w strefie: ≥ 100 próbek, nazwa i plik z PDB, przypisanie do strefy, zapis i odczyt), `TutorialSnippets` (próbki pakietów po `instrument` kompilują się jako projekt gry z ostrzeżeniami jako błędami); ręcznie: skrypty MultiShowcase (157 metod) budują się z celem MSBuild.

## 7. Projekt: API wydajności w grze

- **Rdzeń** (`core/include/me/core/Performance.h`, `me.core`): `perf::Ring` — 1024 klatki × N metryk (`float`), zapis bez alokacji; wbudowane statystyki (czas klatki, CPU głównego wątku, czekanie GPU / present, GPU klatki, draw calle, trójkąty, encje, pamięć, sieć) i metryki rejestrowane przez pakiety i grę (`perf::metric(name, unit, kind)`). Każdy proces (edytor: osobno klient i serwer trybu gry przez kontekst świata) ma własny zestaw. Niezależny od `me.profiler`.
- **C#** (`MultiEngine.Performance`): `Performance.Stat(Stat.FrameTime)`, `Performance.Metric("AI", Unit.Milliseconds)`, `metric.Measure()`, `Performance.Average/Percentile/Low1Percent(...)`, `Performance.History(stat, Span<float>)`, `Performance.Spike` (zdarzenie), `Performance.Summary()`, `Performance.WriteCsv(...)`, `--benchmark <s> <plik.csv>`.
- **`Chart` w `me.ui`**: nowy `ElementType::Chart` (linia, obszar, słupki, słupki skumulowane, histogram, sparkline), serie z bindingiem do statystyki / metryki po nazwie albo z danymi z C# (`chart.Series("Ping").Push(v)`, `SetData`), progi i kolor według progów, siatka, osie, legenda, rysowanie przez `ImDrawList` w tym samym buforze co reszta UI.
- **`DebugHud`**: tryb natychmiastowy na tym samym rysowaniu wykresu.
- **Nakładka**: `Samples~/PerformanceOverlay` w `me.ui`.

### 7.1. Wykonanie (etap 8)

- **Rdzeń** (`core/include/me/core/Performance.h`): metryki w stałej tablicy wskaźników (do 512, rejestracja pod blokadą, odczyt i zapis bez blokad), wartość bieżąca jako `std::atomic<double>` (`set` / `add` z dowolnego wątku), pierścień `float[1024]` na metrykę. `perf::frame()` (pętla edytora, klienta, serwera dedykowanego: co tick) zapisuje wartości wszystkich metryk do pierścienia, zeruje metryki `PerFrame` / `Time`, liczy czas klatki, FPS i CPU głównego wątku (klatka bez czekania), szuka skoku i — tylko gdy profiler nagrywa — wysyła metryki jako liczniki do nagrania (jedna rejestracja zasila pierścień i nagranie). Pamięć procesu co 16 klatek (`K32GetProcessMemoryInfo` / `/proc/self/statm`), sterta i GC z C# przez `perf::Sampler` (jedno wywołanie C# na klatkę).
- **Rodzaje metryk**: `Value` (ostatnia ustawiona), `PerFrame` (suma `add` w klatce), `Time` (ms w klatce; `perf::Measure` / `Metric.Measure()` dodaje czas i, gdy profiler nagrywa, otwiera strefę o nazwie metryki). Grupa metryki to moduł profilera (Frame, Rendering, World, Memory, Network, Server, Zones, Game albo dowolna nazwa pakietu).
- **Obserwowane strefy** (`perf::watch`): drugi odbiorca stref (`profiling::addReceiver`), dodawany przy pierwszej obserwacji i usuwany przy ostatniej, więc bez obserwacji strefy kosztują jak dotąd jedno sprawdzenie wskaźnika. Z obserwacjami: deskryptor strefy (albo wskaźnik nazwy) → numer obserwacji przez tablicę 4096 gniazd bez blokad (wpis ważny dla „pokolenia” listy obserwacji), stos na wątek; zegar czytany tylko dla stref obserwowanych, zagnieżdżone o tej samej nazwie liczone raz, wszystkie wątki sumowane.
- **Skoki**: próg stały albo automatyczny (2 × średnia krocząca i co najmniej +8 ms, pierwsze 30 klatek uczy średnią); skok zapamiętuje 8 najdłuższych metryk `Time` tej klatki (obserwowane strefy, czekanie, renderowanie, GC, metryki gry), 32 ostatnie skoki w pierścieniu; C# dostaje zdarzenie `Performance.SpikeDetected` w następnej klatce.
- **Statystyki** liczone na żądanie z kopii okna w buforze wątku (`nth_element`, percentyle z interpolacją liniową między dwoma najbliższymi wartościami, 1% low / high: średnia 1% najniższych / najwyższych wartości) — bez alokacji.
- **Źródła**: `AppWindow::endFrame` (czekanie na GPU / swapchain / present z `Device::frameTimes()`, nagrywanie i tłumaczenie poleceń, pamięć GPU co 30 klatek z `Device::memoryInfo()`: budżety VMA z `VK_EXT_memory_budget`, na WebGPU suma utworzonych obiektów), `SceneRenderer::reportPerformance` (draw calle, trójkąty, passy, czas GPU wszystkich wykonań grafu, bariery, tekstury tymczasowe, pula grafu, cienie), `ClientHost` (ping z potwierdzeń komend albo transportu, jitter, utrata pakietów i bajty z `ITransport::stats`: ENet i loopback, wiek stanu, bufor interpolacji, encje), `ServerHost` (czas ticku, tempo faktyczne i zadane, encje, gracze, bajty na klienta) i `ManagedModule` (sterta C#, liczba i czas odśmiecań).
- **Statystyki serwera u klienta**: `IInstanceHost::sendServerStats(client, interval)` (C#: `Performance.SendServerStats(player, s)`), niezawodna wiadomość `ServerStats` (24 B) najwyżej 10 razy na sekundę, tylko do graczy wybranych przez grę; klient wpisuje je w te same statystyki `Server*`.
- **Proces = jeden zestaw**: w edytorze klient i serwer trybu gry zapisują do tych samych metryk (statystyki serwera i klienta mają osobne identyfikatory); przy kilku klientach w edytorze statystyki klienta pochodzą z pierwszego.
- **`Chart`** (`me.ui`): `ElementType::Chart` z `ChartDesc` (rodzaj, serie z `source`, zakres, progi, kolor według progów, okno, przedziały, siatka, podpisy, legenda, wartość pod kursorem, jednostka). Dane w `ChartData` węzła (pierścień na serię; serie ze źródłem kopiują historię metryki w `UiInstance::update`, metryka zarejestrowana później jest odszukiwana). Rysowanie (`UiChartDraw.cpp`) do tej samej listy ImGui co reszta UI: `AddPolyline` (wygładzone), czworokąty, prostokąty, tekst; zero tekstur i passów. Kreator UI: paleta, inspektor, podgląd z danymi przykładowymi.
- **`DebugHud`**: lista elementów na `UiWorld` klienta (tekst, wartość, metryka ze średnią i p99, wykres powiązany z metryką albo z danymi), zastępowana pierwszym wpisem nowej klatki (bez migotania przy innym tempie gry i rysowania), wykresy trzymane po etykiecie (pamięć używana ponownie). Dostępność: edytor zawsze; build gry z ustawieniem projektu `Player.debugHudInBuilds` albo z `--debug-hud`.

## 7a. Etap 9: buildy gry, połączenie zdalne, MCP, narzędzia zewnętrzne

- **Zdalny profiler** (`me/runtime/RemoteProfiler.h`, me.netcode): klient gry i serwer dedykowany słuchają HTTP (`/profiler`) tylko wtedy, gdy projekt na to pozwala (*Player → Remote profiler in builds*, port domyślnie 7790) albo z `--remote-profiler [port]`; domyślnie tylko `127.0.0.1` (`--remote-profiler-bind` dla sieci), każde żądanie z tokenem (losowym przy starcie, wypisanym do logu i zapisanym w `Saved/remote-profiler.token`). Polecenia: `status`, `stats` (statystyki z etapu 8), `start`, `stop` (nagranie `.meprof` w odpowiedzi). W edytorze *Profiler → Remote...*: adres, port, token, statystyki i nagranie N sekund otwierane w oknie.
- **Narzędzia MCP**: `profiler_start` / `profiler_stop` (podsumowanie: klatki, najdroższe strefy, passy i grupy GPU, liczniki z modułami, funkcje z próbkowania), `profiler_record` (N sekund), `performance_stats` (statystyki zawsze włączone, filtr modułu), `frame_capture` i `frame_debugger_inspect` (etap 3).
- **RenderDoc**: gdy edytor albo gra działa pod RenderDoc (jego API in-app jest w procesie), Frame Debugger ma *Capture in RenderDoc* i *Open RenderDoc*; etykiety passów i nazwy obiektów z etapu 1 są tam widoczne.
- **Przechwycenie klatki w buildzie klienta do pliku**: nie zrobione, zob. Otwarte sprawy.

## 7b. Stabilność Frame Debuggera

### Etap 0: reprodukcja i pomiar

**Test obciążeniowy**: `frame_capture_tests --stress` (próbka zdarzeń: do 24 na pass, 20 przechwyceń z rzędu), `--stress-full` (każde zdarzenie, 100 przechwyceń), `--stress-only` (bez reszty testów pokrycia); z `--validation`, a walidacja synchronizacji i GPU-assisted przez zmienną `VK_LAYER_ENABLES` (np. `VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT`). Robi to, co okno, na każdym passie sceny ze wszystkimi efektami (`FrameCaptureStress.inl`):

- odtworzenie każdego (próbkowanego) zdarzenia i zdarzenia przed nim (dwa sloty, jak widok „przed / po”), podgląd każdej zapisanej tekstury i kopii odtworzenia w kolejnych trybach podglądu (`TexturePreview`, wszystkie 11 trybów w ciągu testu, ostatni mip i ostatnia warstwa), odczyt piksela (`readTexel`) i sonda podglądu,
- historia piksela dla koloru, głębi, tablicy kaskad i małej tekstury łańcucha bloom,
- zmiana rozmiaru widoku w trakcie oglądania odtworzenia, porzucenie przechwycenia w trakcie odtwarzania,
- przechwycenia seriami (co drugie „Every graph” z dwoma widokami w klatce), anulowanie oczekującego przechwycenia i przechwycenia w połowie jego klatki,
- przekroczenie limitu pamięci migawek (8 MB) i odtwarzanie mimo pominiętych migawek,
- liczniki obiektów RHI (tekstury, bufory, widoki) przed i po oraz liczba widoków podglądu wskazujących zniszczone tekstury (`TexturePreview::staleViews`).

**Wynik na kodzie wyjściowym** (`262d639`, Vulkan, llvmpipe z warstwą walidacji, 640×360): test **wywraca proces** (SIGSEGV w sterowniku) już w pierwszym przejściu po passach. Przed awarią 67 sprawdzeń `staleViews() == 0` nie przechodzi, a potem walidacja zgłasza:

```
UNASSIGNED-VkDescriptorImageInfo-BoundResourceFreedMemoryAccess: vkUpdateDescriptorSets():
pDescriptorWrites[0].pImageInfo[0].image (VkImage [Replay: Shadow Cascades]) used with no memory
bound and previously bound memory was freed.
```

To dokładnie mechanizm z punktu A.1: `TexturePreview` trzyma widoki w mapie kluczowanej wartością uchwytu tekstury, `FrameCapture::replay` przy każdym odtworzeniu niszczy kopie poprzedniego (`releaseReplay`), nikt nie woła `forget`, a uchwyt tekstury na Vulkanie to adres rekordu backendu (`new` w `VulkanDevice.cpp`), który alokator oddaje następnej kopii. Podgląd dostaje z pamięci podręcznej widok zniszczonego obrazu i próbkuje zwolnioną pamięć — na prawdziwym GPU to odczyt spod nieprzydzielonego adresu, czyli utrata urządzenia albo awaria w sterowniku. Ten sam problem dotyczy porównania „przed / po” i różnicy (slot 1, przy każdym kliknięciu w drzewie) i historii piksela (do 256 odtworzeń w slocie 1).

Potwierdzone w kodzie bez osobnej reprodukcji (dalsze punkty z A):

- `reg.alive(type, value)` w `FrameCaptureReplay.cpp` (potoki, tekstury i bufory spoza grafu, widoki, zestawy, układy zestawów) — nowy obiekt z tym samym uchwytem wygląda na żywy; układy potoków (`BindSets` / `PushConstants`) i samplery w zestawach nie są sprawdzane wcale,
- `main_.live` (tekstura spoza grafu pokazana przyciskiem „Show” w stanie potoku) czytane co klatkę przez `device.debug().texture(...)` — po zniszczeniu i ponownym użyciu uchwytu podgląd pokazuje inny obiekt, a widok z pamięci podręcznej wskazuje zniszczony,
- bufor bez migawki przed passem dostaje w odtworzeniu kopię bez zawartości (tylko notatka); tekstura bez migawki — kopię w układzie docelowym bez czyszczenia (śmieci); argumenty draw / dispatch pośrednich nie są sprawdzane,
- praca synchroniczna w wątku UI: odtworzenie przy każdej zmianie zaznaczenia (także przytrzymanej strzałce), `snapshotBytes` i `readTexels` (automatyczny zakres, histogram, eksport EXR) z `waitIdle` w trakcie rysowania okna, historia piksela do 256 odtworzeń z oczekiwaniem na GPU po każdym,
- odczyt teksel / automatyczny zakres dla tekstur spoza grafu (`main_.live`) zakłada układ `ShaderReadOnly`, którego taki obiekt nie musi mieć (np. tekstura storage w `General`),
- brak informacji, co narzędzie robiło, gdy urządzenie padło.

**Pomiar odniesienia** (to samo środowisko, `frame_capture_tests --validation`, scena simple ze wszystkimi efektami, 42 passy): odtworzenie passa do ostatniego polecenia średnio **32,5 ms**, najdłużej **145 ms** (z oczekiwaniem na GPU w wątku UI); historia piksela `Camera Color` (8 kroków) **309 ms**. Czas klatki bez przechwytywania i czas reakcji okna: [profiler-benchmark.md](profiler-benchmark.md), sekcja „Stabilność i okna”.

### Etap 1: wykonanie

- **Tożsamość obiektów RHI.** `rhi::DebugRegistry` nadaje każdemu rekordowi (bufor, tekstura, widok, shader, układy, potok, zestaw) numer seryjny: 64 bity, rosnący, nigdy nie używany ponownie (jedna inkrementacja pod istniejącą blokadą przy tworzeniu obiektu; zestawy z pul per klatka są rejestrowane tylko w klatce przechwycenia, więc klatka bez narzędzi nie płaci nic). `alive(type, handle, serial)` jest fałszywe dla nowszego obiektu, który dostał uchwyt zniszczonego; `serial(type, handle)` daje numer obecnego obiektu. Przechwycenie zapisuje numery razem z opisami (`TextureInfo::serial`, ..., `CaptureResource::serial`), odtwarzanie i okno porównują pary (uchwyt, numer): potoki, układy potoków (nowe sprawdzenie), tekstury i bufory spoza grafu, widoki, zestawy trwałe, układy zestawów, a także bufory i widoki, na które wskazuje odtwarzany zestaw.
- **Pamięć podręczna podglądu.** `TexturePreview` kluczuje widoki parą (uchwyt, numer) i rodzajem; tekstura bez numeru (zniszczona) nie jest pokazywana wcale, a widoki tekstur, które zniknęły bez `forget`, są niszczone przy pierwszym nagraniu w klatce. Okno dodatkowo woła `forget` dla każdej kopii odtworzenia przed jej zniszczeniem (`FrameCapture::onRelease`) i `forgetAll` przy zmianie / zamknięciu przechwycenia. Tekstura spoza grafu pokazana przyciskiem „Show” (`main_.live`) ma zapamiętany numer; inny obiekt pod tym uchwytem daje „(zniszczony od przechwycenia)”.
- **Bezpieczne odtwarzanie** (`FrameCaptureReplay.cpp`): każda kopia ma określoną zawartość — migawkę sprzed passa, bajty pamięci `Upload` z klatki, bieżącą zawartość bufora spoza grafu (z notatką) albo zero (`clearColor` / `clearDepth` / `fillBuffer 0`), nigdy niezainicjalizowaną pamięć. Bufor bez znanej zawartości użyty jako indeksy, wierzchołki albo argumenty pośrednie blokuje odtworzenie passa z opisem („... a replay could hang the GPU. Raise the capture memory limit, or declare the buffer in the render graph.”); inny (storage / uniform) blokuje z przyciskiem „Odtwórz mimo to” (zera, `ReplayOptions::allowUnknownContent`). Bufor przejściowy grafu używany pierwszy raz w tym passie jest zerowany bez blokady (w klatce też nie miał zawartości). Argumenty draw / dispatch pośrednich czytelne dla CPU (pamięć `Upload`, migawka, bufor spoza grafu: tylko potrzebny zakres) są sprawdzane przed podaniem: zakres w buforze, ≤ 2^28 wierzchołków × instancji, ≤ 65535 grup w wymiarze i ≤ 2^24 grup na dispatch; zakres indeksów `DrawIndexed` w buforze indeksów i liczba wierzchołków `Draw` — tak samo. Argumenty liczone wcześniej w tym samym passie (np. culling na GPU) dostają notatkę „not checked on the CPU”.
- **Praca w tle.** `rhi::Device::submitAsync` / `finished` / `wait` (Vulkan: osobny bufor poleceń i płot na podanie, płoty używane ponownie; inne backendy: od razu, synchronicznie). `FrameCapture::replayAsync` + `poll`; `replay` czeka (testy, MCP). Okno startuje odtworzenie dopiero, gdy zaznaczenie stoi 150 ms, nie czeka na GPU, a do końca pokazuje migawkę po passie z dopiskiem „Odtwarzanie...”; slot „przed” rusza po zakończeniu slotu „po”. Kopie są robione raz na pass i slot (dla wszystkich poleceń passa), a kolejne odtworzenia tego passa tylko je odświeżają z migawek — zmiana zaznaczenia wewnątrz passa nie tworzy obiektów GPU. Historia piksela to `PixelHistoryJob`: kandydaci z drzewa bez odtwarzania, po jednym odtworzeniu na podanie (mała porcja pracy, daleko od limitu TDR), odczyt teksela w tym samym podaniu, wyniki dopisywane na bieżąco, pasek postępu i „Anuluj”, pamięć = kopie jednego passa. Odczyty zakresu i histogramu, eksport PNG / EXR i bajty buforów idą przez `submitAsync` (wynik po 1–2 klatkach), bez `waitIdle` w rysowaniu okna.
- **Utrata urządzenia.** Backend Vulkana sprawdza `VK_ERROR_DEVICE_LOST` przy podaniach i oczekiwaniu na płoty i zgłasza go raz przez `rhi::diagnostics::deviceLost` (log z bieżącą akcją narzędzia, np. „Frame Debugger: replay of 'Bloom Down' up to command 12”), z informacjami `VK_EXT_device_fault` (opis, adresy, kody producenta), gdy sterownik ma rozszerzenie (włączane przy tworzeniu urządzenia, odpytywane tylko po awarii). Jeśli akcja należała do Frame Debuggera, `Library/FrameDebugger/device-lost.txt` zostaje zapisany, a okno po następnym starcie pokazuje raz „Poprzednia sesja zakończyła się utratą urządzenia GPU podczas: ...” z przyciskami „Wyłącz automatyczne odtwarzanie” (zapamiętane w ustawieniach) i „Zamknij”.
- **Osłony w oknie.** Indeksy zdarzeń, passów, zasobów i migawek z przechwycenia są sprawdzane przed dostępem (drzewo, szczegóły, historia piksela, narzędzia MCP); obiekt spoza przechwycenia jest używany tylko po sprawdzeniu tożsamości.
- **Synchronizacja.** Wypełnianie kopii (kopie, czyszczenia, `fillBuffer`) ma bariery na etapie `AllTransfer` (czyszczenia nie są etapem `Copy` w synchronization2), a bufor sondy podglądu i odtworzenia — barierę przed ponownym zapisem.

**Wynik testu obciążeniowego po etapie 1** (to samo środowisko): `--stress` przechodzi: 160 odtworzeń (0 nieudanych), 452 podglądy, 165 odczytów teksela, 0 błędów walidacji, liczniki obiektów RHI bez wycieków (tekstury 75 → 74, bufory 142 → 139, widoki 104 → 103), przy limicie pamięci 8 MB i przy limicie buforów 1 B (18 passów zablokowanych z możliwością „Odtwórz mimo to”, wszystkie 18 odtworzone z zerami bez błędów). Odtworzenie w obrębie passa (kopie już są): średnio 15,7 ms; pierwsze odtworzenie passa (kopie dla wszystkich jego poleceń): średnio 35,9 ms (było 32,5 ms dla kopii do zdarzenia), ale w oknie już bez czekania w wątku UI.

## 7c. Grupy passów i drzewo klatki

**Dane, nie wiedza okna.** `RenderGraph::beginGroup(name)` / `endGroup()` i RAII `RGGroup scope(graph, "Bloom")` (zagnieżdżanie dowolne) przypisują każdemu passowi dodanemu w środku najbliższą grupę. Grupa to tylko nazwa i indeks rodzica w tablicy grafu (`RGGroupInfo`; nazwy trzymane między klatkami, więc po rozgrzaniu zero alokacji); pass dostaje indeks grupy i numer wystąpienia (`occurrence`: wcześniejsze passy o tej samej nazwie w tej samej grupie). Dane trafiają do `RGPassInfo` / `RGExecutionInfo::groups`, `CapturePass::group` / `CaptureGraph::groups`, do toru GPU profilera (`profiling::GpuZoneKind::Group`: rozpiętość passów grupy, bez własnych znaczników czasu) i do etykiet debug w liście klatki (`beginLabel` grupy przed pierwszym passem, który ją ma, `endLabel` po ostatnim; RenderDoc i inne narzędzia widzą tę samą strukturę). Grupa otwarta przy `compile()` to błąd grafu (log w buildach debug), `endGroup` bez grupy — tak samo.

**Deklaracje w rendererze** (jedyne zmiany w funkcjach renderera, tylko grupy): fazy klatki w `SceneRenderer::renderView` — *Prepare* (skinning, symulacja VFX, upload terenu), *Shadows*, *Environment* (niebo, chmury, mgła wolumetryczna, obliczenia wody), *Depth and Screen Effects* (prepass, wektory ruchu, piramida głębi, SSGI, GTAO, SSR, contact shadows, światła VFX), *Opaque* (nieprzezroczyste, MSAA, tło nieba, chmury, historia koloru), *Atmosphere* (perspektywa powietrzna, mgła, pod wodą, zakres głębi), *Debug Views*, *Editor* (siatka), *Transparent* (kopie VFX, przezroczyste), *Post-processing* (TAA, głębia ostrości, rozmycie ruchu, ekspozycja, bloom, LUT, uber), *Output*; grupy efektów wewnątrz funkcji: *Sky*, *Clouds*, *Volumetric Fog*, *SSGI*, *GTAO*, *Depth Range*, *Motion Vectors*, *TAA*, *Exposure*, *Bloom*, *VFX*, *Water*, *Terrain*. Każda funkcja renderera (C++ i C#) dostaje automatycznie grupę o nazwie swojego wpisu w ustawieniach projektu (`SceneRenderer::runFeatures`); w środku może deklarować własne (`RGGroup` w C++, `using (ctx.Group("Outline"))` w C#). Nazwy grup, jak nazwy passów, są w kodzie po angielsku i nie są tłumaczone w oknie.

**Model drzewa** (`me/render/CaptureTree.h`, bez UI, testowany w `frame_capture_tests`): grafy przechwycenia jako korzenie → grupy → passy → etykiety → render passy → polecenia. Kolejne passy o tej samej nazwie pod tym samym rodzicem są zwijane w jeden węzeł „Bloom Down ×5” z dziećmi „Bloom Down #1 … #5” (porównanie nazw z danych: działa tak samo dla każdej funkcji, także bez zadeklarowanych grup). Etykieta, którą graf stawia wokół każdego passa, nie jest osobnym poziomem. Węzły grup i powtórzeń sumują czas GPU, liczbę passów, draw i dispatch oraz ostrzeżenia (pominięte migawki, `Native`). Każdy węzeł ma stabilny klucz ścieżki (`Scene view/Post-processing/Bloom/Bloom Down#2`), po którym okno pamięta rozwinięcie i zaznaczenie między przechwyceniami (wcześniej zaznaczenie przechodziło tylko po nazwie passa, co przy powtórzeniach trafiało w pierwsze wystąpienie).

**Okno** (`FrameDebuggerTree.cpp`): kilka grafów to korzenie drzewa (zamiast listy rozwijanej nad nim); przy węźle czas GPU, pasek udziału w czasie GPU klatki, liczba draw / dispatch, litera typu passa w kolorze z motywu i „!” przy ostrzeżeniach; passy wycięte ukryte (przełącznik „Culled”), polecenia stanu za przełącznikiem „State”; „Expand all” / „Collapse all” / „Expand to selection”; menu kontekstowe wiersza (pokaż cel renderowania, filtruj po zasobie, zaznacz encje, otwórz w profilerze, kopiuj nazwę / ścieżkę, rozwiń wszystko w środku); pasek ścieżki nad szczegółami („Scene view > Post-processing > Bloom > Bloom Down #3 > Dispatch 60x34”, każdy element klikalny); wyszukiwanie dopasowuje też grupy i obramowuje dopasowania; zaznaczona grupa pokazuje podsumowanie (czas, udział, najdroższe elementy w środku). Strzałki: góra / dół po wierszach, prawo / lewo rozwija / zwija albo idzie do rodzica.

**Profiler GPU**: tor GPU ma grupy jako poziomy nad passami (`depth` = poziom wiersza, `kind` = pass / etykieta / grupa; `.meprof` zapisuje rodzaje w opcjonalnym `gpuKinds`, starsze pliki wczytują się bez zmian), a `profiler_record` (MCP) oznacza wpisy jako `pass` / `label` / `group`.

## 7d. Nawigacja, zakładki i podgląd

- **„Show” zawsze prowadzi do celu.** Jedna nawigacja (`showTexture(zasób, moment)`, `showBuffer(zasób, bufor, offset)`, `showLiveTexture`) dla przycisków „Show” w Resources, Pass, Pipeline state (tekstury i bufory zestawów, cele renderowania), menu kontekstowego drzewa i podwójnego kliknięcia nazwy zasobu. Przełącza zakładkę (`ImGuiTabItemFlags_SetSelected`, także gdy „Show” kliknięto w innej zakładce w tej samej klatce), ustawia moment i zasób, krótko obramowuje podgląd. Bez zaznaczonego passa wybiera ostatni pass, który zapisał zasób (moment „po passie”), zaznacza go w drzewie i rozwija drogę do niego; zasób tylko z początku klatki — moment „początek klatki”. Tekstura czytana przez polecenie (przycisk przy wiązaniu) jest pokazywana „przed passem”, cel renderowania — „po poleceniu”.
- **Zakładki zawsze dostępne** (Textures, Pipeline state, Buffers, Pass, Resources, Pixel history); bez sensownego zaznaczenia pokazują krótką instrukcję zamiast pustki; Textures bez passa pokazuje stan na końcu klatki.
- **Przypinanie** („Pin” przy wyborze tekstury): przypięta tekstura nie zmienia się przy klikaniu w drzewie, nieprzypięta podąża za zaznaczeniem jak dotąd; jawne „Show” zastępuje także przypiętą.
- **Historia zasobu**: nad podglądem pasek momentów zapisu (początek klatki i każdy pass, który zapisał teksturę; bieżący wyróżniony; dymek z pełną ścieżką) i suwak „jak film” po tych passach; czytający i zapisujący w Resources to klikalne odnośniki do passów; najechanie na nazwę zasobu (Resources, Pass, lista tekstur, wiązania i cele renderowania w Pipeline state) pokazuje dymek z rozmiarem, formatem, rodzajem i miniaturą (osobny `TexturePreview` 160 px, nagrywany w następnej klatce).
- **Klawisze**: nad podglądem ← / → poprzednie / następne polecenie widoczne w drzewie, Ctrl+← / → poprzedni / następny pass, który zapisał teksturę, Home / End pierwszy / ostatni; R / G / B / A kanały, F dopasuj, 1 jeden teksel na piksel. W drzewie ↑ / ↓ po wierszach, ← / → zwija / rozwija albo idzie do rodzica. F11 w oknie i **Ctrl+F11 w całym edytorze** (otwiera okno i przechwytuje; bez kolizji: Ctrl+0…9, Ctrl+P / B / R, F2 / F5 / F6 / F7 i F9 klienta są zajęte), przycisk **Capture** w pasku widoku sceny (`EditorPackage::drawSceneToolbar`).
- **Podgląd**: opcje w dwóch rzędach (wybór tekstury, przypięcie, moment, odtwarzanie, porównanie; zwijany nagłówek „View”: kanały, tryb, sRGB, mip / warstwa / próbka, zakres, automatyczny zakres, ekspozycja, „Fit”, „1:1”, PNG, EXR, histogram); szachownica pod obrazem, gdy kanał alfa jest pokazany; oba podglądy porównania mają wspólny zoom i przesunięcie; dymki objaśniają „Moment”, „Replay”, porównanie i różnicę.
- **Pipeline state**: nazwy formatów (celów, głębi, atrybutów wierzchołków) zamiast liczb, mieszanie koloru i alfy z operacją, sekcje zwijane (potok, zasoby, push constants, rasteryzacja / głębia / mieszanie, wejście wierzchołków, cele renderowania), „Kopiuj jako tekst” (ścieżka w drzewie i cały stan polecenia do schowka), potok zniszczony od przechwycenia oznaczony.
- **Ostrzeżenia przechwycenia** w jednym wierszu z liczbą („ostrzeżenia: N, pominięte migawki: M”), rozwijanym do listy powodów z licznikami. Limit pamięci przechwycenia przeniesiony z paska do **Edycja > Preferencje > Profiler** (nowy punkt rozszerzeń `EditorPackage::drawPreferences`) z szybkim dostępem w menu „...” okna.
- **Pusty stan**: duży przycisk „Przechwyć klatkę”, trzy kroki „jak zacząć”, skróty; pod spodem jak dotąd graf ostatniej klatki.
- **Ustawienia okna** zapamiętywane w ustawieniach edytora (`packageSettings("me.profiler").frameDebugger`): moment, porównanie, widok do przechwycenia, polecenia stanu, wycięte passy, zaznaczanie obiektów, zwinięcie „View”, szerokość drzewa; odtwarzanie — `frameDebuggerReplay`.
- **Tłumaczenia**: wszystkie teksty okna przez `tr` / `trf`, także opisy poleceń w drzewie („Draw … vertices x …”, „Render pass …”, „Barrier …”), tryby podglądu i stan potoku (topologia, porównania, odrzucanie, load / store, rodzaje wiązań) — `packages/me.profiler/locales/pl.json`. Nazwy passów, grup, zasobów i potoków pochodzą z kodu i nie są tłumaczone.

## 7e. Wydajność okna

Model wyświetlania jest budowany raz na przechwycenie (i przy zmianie „State” / „Culled”): drzewo (`render::CaptureTree`), tekst każdego wiersza (opisy poleceń liczone jednym przejściem przez każdy pass ze stanem przekazywanym dalej, zamiast `stateAt` od początku passa dla każdego polecenia) i punkty kontrolne stanu co 64 polecenia w każdym passie (`FrameDebuggerView::stateAt` liczy od najbliższego punktu: zakładka Pipeline state, zaznaczanie, menu). Wyszukiwanie i filtry (draw, dispatch, encja, zasób) są przeliczane tylko przy zmianie (wyszukiwanie po 150 ms przerwy w pisaniu), lista widocznych wierszy — tylko przy zmianie rozwinięcia, wyszukiwania albo filtrów; drzewo rysuje `ImGuiListClipper` (tylko wiersze w polu widzenia). Koszt klatki edytora przestał zależeć od wielkości przechwycenia; pomiary: [profiler-benchmark.md](profiler-benchmark.md), „Etap 4”.

## 7f. Profiler: drzewo wywołań, zaznaczanie, pasek narzędzi

- **Funkcje** (zastępuje zakładki „Hierarchy”, „Inverted” i „Functions (samples)”): przełącznik źródła *Strefy* / *Próbki C++* i trybu *Drzewo* / *Lista* / *Odwrócone*. Drzewo (`profiler::callTree`: korzeń na wątek, strefy łączone po ścieżce nazw — ta sama strefa wołana z dwóch miejsc to dwa węzły; czasy sumowane po zakresie klatek, własny = całkowity − dzieci) ma kolumny jak dotąd (wywołania, całkowity, własny, GC Alloc, maks., % klatki z paskiem udziału, źródło), sortowanie w obrębie rodzica, „Rozwiń najdroższą ścieżkę”; liczone ponownie tylko przy zmianie zakresu (albo nowych klatkach nagrania). Lista i widok odwrócony — jak wcześniej.
- **Oś czasu**: klik w strefę = zaznaczenie (obwódka) i panel szczegółów pod osią (czas, % klatki, wątek, argument, GC Alloc, źródło, wywołujący i wywoływani w tej klatce) oraz zaznaczenie tej samej strefy w Funkcjach; podwójny klik = przybliżenie do strefy (na pustym miejscu: cała klatka); Ctrl+klik = źródło; klik w nazwę wątku zwija tor do stref najwyższego poziomu; puste wątki nie mają toru; ← / → poprzednia / następna klatka. Strefy GPU: klik zaznacza i pokazuje szczegóły (graf, pass, w którym leży etykieta, sposób zegara); przechwycenie we Frame Debuggerze tylko z przycisku „Otwórz we Frame Debuggerze (przechwytuje nową klatkę)” w szczegółach albo z menu kontekstowego, nie przy zwykłym kliknięciu. Grupy passów są na torze GPU poziomami nad passami (jaśniejsze).
- **Wykres klatek**: klik wybiera klatkę, przeciągnięcie zaznacza zakres klatek dla tabel (zamiast suwaka; liczba klatek „wstecz” została jako pole liczby, gdy zakresu nie ma; „Wyczyść zakres”); dymek z rozbiciem: CPU wątku głównego, GPU klatki, czekanie (GPU, swapchain, present); znaczniki odśmiecania C# (trójkąt u góry) i skoków (kropka: ponad 2 × średnia i +8 ms).
- **Pasek narzędzi**: nagrywanie (Nagrywaj / Stop, Wyczyść, liczba trzymanych klatek), menu *Plik* (Otwórz, Zapisz, Eksport dla Perfetto, Zdalny…), menu *Opcje* (próbkowanie C++, głębokie profilowanie C#, polecenie edytora C++). Włączenie głębokiego profilowania C# pyta o potwierdzenie (przebudowa skryptów, spowolnienie podczas nagrywania); wyłączenie przebudowuje bez pytania.
- **Zakładki**: Oś czasu, Funkcje, Porównanie, Moduły (z licznikami zaznaczonej klatki w zwijanej sekcji zamiast osobnej zakładki „Counters”), Pamięć; pusty stan z przyciskiem „Nagrywaj” i krótką instrukcją.
- **Kolory z motywu**: tła torów, wykresów i linii siatki, teksty, kolor czekania i zaznaczenia z kolorów ImGui motywu edytora; barwy stref nadal z nazwy, ale z jasnością i nasyceniem dobranymi do motywu (jasny / ciemny), kolory stanu (dobrze / uwaga / źle) — wersje dla obu motywów.

## 7g. Testy i dokumentacja (etap 6)

- `build.bat test` uruchamia `frame_capture_tests --stress`: pokrycie (nazwy, etykiety, brak poleceń natywnych, czasy GPU), grupy passów (`testCaptureGroups`: każdy pass ma grupę, „Bloom Down” zwinięte w powtórzenie, tor GPU ma strefy grup), model drzewa na syntetycznym przechwyceniu (`testCaptureTree`: klucze, powtórzenia, sumy, niezamknięta grupa jako błąd w debug) i test obciążeniowy w trybie próbkowanym (do 24 zdarzeń na pass; `--stress-full` — każde polecenie i 100 przechwyceń). Na llvmpipe w Debug sam test obciążeniowy trwa ok. 5 min 20 s, na GPU w Release kilka sekund. `engine_tests` sprawdza `profiler::callTree` (łączenie po ścieżce, czas własny, wątki jako korzenie) i zapis / odczyt `gpuKinds` w `.meprof`.
- Testów klikania w okna (nawigacja „Show”, zaznaczanie na osi czasu) nie ma: edytor nie ma dziś sterownika testów UI poza `--self-test undo`. Sprawdzone ręcznie w edytorze pod Xvfb (przechwycenie, drzewo z grupami, „Show” przełączające zakładkę, wyszukiwanie grup, nagranie profilera, zakładka Funkcje). Propozycja w otwartych sprawach.
- Podręcznik (rozdział 13, PL i EN): nowe części okien, bezpieczeństwo odtwarzania, częste problemy (odtworzenie z zerami, notatka o utracie urządzenia, pass bez grupy) i dla autorów funkcji renderera „Grupuj passy” z przykładem C++ (`RGGroup`) i C# (`ctx.Group`). Strona pakietu `me.profiler` (PL i EN): tabela widoków według nowych zakładek, grupy passów.

## 8. Otwarte sprawy

- **Istniejące porażki `render_tests --gpu`** (sprawdzone na czystym HEAD przed tymi pracami, te same wartości): test GTAO przy krawędzi bryły (kontakt 0.176 przy 0.175 bez AO, znany z [rhi.md](rhi.md)) i test SSGI „sealed room” (`ssgi_test.inl`: podłoga 0.481 przy 0.463 samego nieba, test oczekuje < 0.75 ×). `build.bat test` nie uruchamia `render_tests --gpu`.
- **Pamięć migawek przy mapach cieni.** Kaskady (4 × 2048²) i atlas (4096²) to po 64 MB na migawkę; w scenie z cieniami są kopiowane na początku klatki, po każdej kaskadzie (warstwa) i po passie. W 1080p ze wszystkimi efektami przechwycenie przekracza 1 GB. Limit działa (migawki ponad nim są pomijane z informacją), ale lepsze byłoby: kopie po kaskadach zamiast kopii całej tablicy po passie (złożenie w podglądzie) i migawki dużych tekstur w niższej rozdzielczości (shader zmniejszający, wspólny z podglądem). Propozycja: wspólny compute „downsample” w `TexturePreview` używany przez `FrameCapture::snapshotTexture` po przekroczeniu połowy limitu.
- **Różnica dwóch tekstur** działa dla tekstur 2D / tablic tego samego rozmiaru i formatu (`csDiffArray`); dla 3D, MSAA i formatów całkowitych porównanie jest tylko obok siebie.
- **Contact shadows na WebGPU**: potok `csContactShadows` nie przechodzi walidacji Dawna (tekstura `binding 2` deklarowana jako filtrowana, sampler bez filtrowania); błąd istnieje także w punkcie odniesienia (`render_bench --rhi=webgpu --contact`). `frame_capture_tests` na WebGPU nie włącza contact shadows. Do poprawy w efekcie (odczyt przez `ME_LOAD`, jak opisano dla GTAO w [rhi.md](rhi.md)).
- **Historia piksela**: test głębi, stencil i blend są opisane heurystycznie (wartość się nie zmieniła + stan potoku), bez informacji per fragment (który trójkąt pokrył piksel, czy odrzucił go test głębi). Dokładna odpowiedź wymaga odtworzenia z zapytaniem okluzji na prostokąt 1×1 (`vkCmdBeginQuery` z `scissor` na piksel) albo shadera, który zapisuje identyfikator prymitywu; propozycja: polecenie RHI dla zapytań okluzji i wariant odtworzenia z nożycami 1×1.
- **Siatka wireframe obiektu** przy podglądzie draw calla: wymaga potoku z `PolygonMode::Line` z tych samych shaderów, a moduły shaderów są niszczone zaraz po utworzeniu potoku. Propozycja: rejestr zachowuje kod shaderów (SPIR-V) na urządzeniach z `Caps::frameCapture`, odtwarzanie tworzy wariant potoku z `polygonMode = Line` i kolorem podświetlenia. Dziś zamiast tego jest różnica przed / po poleceniu (na czerwono: co narysował draw).
- **Zasoby spoza grafu bez migawki przed passem** (np. bufory cząstek VFX zapisywane w „VFX Simulation” w poprzednich klatkach): od etapu 1 stabilności ich kopia w odtworzeniu dostaje **bieżącą** zawartość bufora (notatka w oknie), a nie zawartość z chwili przechwycenia; bufory bez żadnej znanej zawartości są zerowane albo blokują odtworzenie (indeksy, wierzchołki, argumenty pośrednie). Zadeklarowanie ich w grafie (`RGBuilder::readWrite` na importowanym buforze) daje pełne odtworzenie.
- **Samplery i pule zapytań** nie mają rekordów w `rhi::DebugRegistry` (tworzone przez wirtualne `createSampler` / `createTimestampPool` bez opakowania), więc odtworzenie nie sprawdza, czy sampler zestawu nadal istnieje. Renderery tworzą samplery raz przy starcie, więc dziś to nie występuje. Propozycja: opakowanie `createSampler` w `rhi::Device` jak pozostałe obiekty (rekord z numerem seryjnym) i sprawdzenie w `prepareCopies`.
- **Tekstury spoza przechwycenia w podglądzie** (przycisk „Show” przy teksturze materiału w stanie potoku): ich układ (layout) nie jest znany RHI, więc podgląd zakłada `ShaderReadOnly`, a odczyty zakresu / eksport są dla nich wyłączone. Propozycja: śledzenie ostatniego układu tekstur trwałych w backendzie (koszt przy barierach) albo kopia przez graf w klatce przechwycenia dla tekstur używanych przez polecenia.
- **Zagrożenia synchronizacji poza Frame Debuggerem**: walidacja synchronizacji (`VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT`) zgłasza w zwykłych klatkach renderera (bez przechwycenia) m.in. `WRITE_AFTER_READ` przy przejściach układu `Normals`, `TAA History`, `Target Depth`, `Shadow Cascades`, `PRESENT_AFTER_WRITE` na obrazie swapchaina oraz `WRITE_AFTER_WRITE` przy ponownym zapisie buforów odczytu (`Exposure Readback`, `Depth Range Readback`: bariera tylko do `Host`). To nie są błędy narzędzi (te usunięto w etapie 1), ale planu barier grafu i backendu. Propozycja: osobne zadanie „walidacja synchronizacji w `render_tests --gpu`” z poprawką planu barier (etapy odczytu w `srcStages` przejść) i barierą `Copy → Copy` przed ponownym zapisem buforów odczytu.
- **Miniatury w pasku historii zasobu**: pasek pokazuje nazwy momentów, a miniatura pojawia się w dymku po najechaniu (jeden dodatkowy podgląd). Miniatury wszystkich momentów naraz wymagałyby `TexturePreview` z wieloma wyjściami (atlas wyjść albo pula małych tekstur) — propozycja: `TexturePreview::recordThumbnail(slot)` z atlasem 8 × 128 px.
- **Przycisk przechwycenia w pasku widoku gry**: widok gry nie ma punktu rozszerzeń dla pakietów (`drawSceneToolbar` jest tylko w widoku sceny); jest Ctrl+F11 i przycisk w pasku widoku sceny (z wyborem „Game view” w oknie). Propozycja: `EditorPackage::drawGameToolbar`.
- **Narzędzie MCP `frame_capture` po starcie z `--project`**: w próbie w kontenerze przechwycenie zrobione przez MCP było widoczne dla `frame_debugger_inspect`, ale nie w oknie (przycisk w oknie działał). Do sprawdzenia, czy narzędzia pakietu nie trzymają instancji sprzed otwarcia projektu (`ToolRegistry`, `ProfilerEditor::registerTools`).
- **Tabela GPU z drzewem grup** w profilerze: tor GPU pokazuje grupy na osi czasu, ale osobnej tabeli czasów GPU (passy / grupy zsumowane po zakresie klatek) w oknie nie ma (jest w odpowiedzi `profiler_record` MCP). Propozycja: tryb „GPU” w zakładce Funkcje, drzewo z `GpuZone::kind` i `depth`.
- **Koszt grup passów w Release na maszynie odniesienia**: pomiar w kontenerze (Debug, llvmpipe) nie rozstrzyga kryterium ±3% CPU (szum większy niż efekt; p10 ok. +0,04 ms, [profiler-benchmark.md](profiler-benchmark.md), „Etap 6”). Do powtórzenia: `render_bench` A/B na przemian w Release (z grupami i z `beginGroup` / `endGroup` wyłączonymi na czas pomiaru). Gdyby koszt był widoczny: kopia opisu grup do `RGExecutionInfo` tylko przy zmianie (licznik wersji grafu) zamiast co wykonanie.
- **Testy interakcji okien**: nawigacja „Show”, zaznaczenie na osi czasu i w Funkcjach, przeciąganie zakresu na wykresie są sprawdzone ręcznie. Propozycja: tryb `--self-test frame-debugger` / `profiler` na wzór `--self-test undo` — edytor otwiera projekt testowy, przechwytuje klatkę, wywołuje akcje okna przez jego metody (`showTexture`, `selectNode`, wybór strefy) i sprawdza stan (aktywna zakładka, zaznaczenie, ścieżka), bez symulowania myszy.
- **Test obciążeniowy jako narzędzie MCP** (ręczne uruchomienie w edytorze na bieżącej scenie): nie zrobione; test jest w `frame_capture_tests --stress`. Propozycja: narzędzie `frame_debugger_stress` w `FrameDebuggerTools.cpp`, które robi to samo na bieżącym przechwyceniu okna (odtworzenia w tle, kolejne zdarzenia co klatkę) i zwraca podsumowanie.
- **Buildy deweloperskie i wydaniowe**: silnik nie rozróżnia dziś rodzajów buildu gry. Zamiast „domyślnie w buildach deweloperskich” nakładka debug ma ustawienie projektu (*Debug HUD in builds*, domyślnie wyłączone) i opcję `--debug-hud`. Propozycja: rodzaj buildu w oknie Build (Development / Release) zapisany w `game.json`, od którego zależą domyślne wartości diagnostyki (nakładka, połączenie zdalne profilera z etapu 9, `--debug-markers`).
- **Statystyki kilku klientów w edytorze**: jeden zestaw metryk na proces; przy kilku klientach w trybie gry ping i encje pokazuje pierwszy z nich. Propozycja: przestrzeń metryk na świat (`perf::Scope` przekazywany przez `ClientHost`), z wyborem klienta w nakładce.
- **Próbkowanie na Linuksie** (serwer dedykowany): nie zrobione. Propozycja: `perf_event_open` z próbkowaniem stosu (`PERF_SAMPLE_CALLCHAIN`) albo sygnał `SIGPROF` do nazwanych wątków i `_Unwind_Backtrace` w obsłudze sygnału (bez alokacji), symbole z `.debug` przez `libdw` / `addr2line` przy zapisie nagrania.
- **Próbki kodu C#**: ramki z JIT-a są widoczne jako `[unknown]` (DbgHelp nie zna kodu JIT-a). Nazwy dałby odczyt map metod z `DiagnosticsClient` (EventPipe, zdarzenia `MethodLoad`) albo `ICorProfiler`; dziś kod C# pokazuje głębokie profilowanie i strefy.
- **Przechwycenie klatki w buildzie klienta (F10, plik)**: model przechwycenia trzyma uchwyty obiektów RHI procesu, który go zrobił (polecenia, potoki, zestawy, migawki jako tekstury GPU), a okno Frame Debuggera czyta je na żywo. Plik wymaga trybu „offline”: zapisu drzewa zdarzeń, stanu potoku już rozwiązanego na nazwy i wartości (refleksja, opisy obiektów z rejestru), migawek odczytanych na CPU (z limitem rozmiaru i zmniejszaniem dużych tekstur) i podglądu, który ładuje te dane do nowych tekstur w edytorze; bez odtwarzania. Propozycja: `FrameCapture::serialize()` → `.mecap` (JSON + bloki tekstur), F10 i `--capture-frame N` w kliencie (urządzenie z `frameCapture`), w edytorze `FrameDebuggerView` z `CaptureSource::File`.
- **Test „przyszłej funkcji” w C#**: test etapu 10 dodaje funkcję renderera w C++ (`frame_capture_tests`); funkcje C# (`MultiEngine.Rendering.RendererFeature`) opisują passy przez to samo `RenderContext` i ten sam graf, ale automatyczny test wymaga hosta .NET z GPU w jednym procesie (dziś mają go tylko edytor i klient). Propozycja: `frame_capture_tests --managed` ładujące `Engine.Managed` i małe assembly testowe z funkcją C# (ten sam kod co `ManagedModule` w kliencie).
- **Koszt GPU nakładki**: UI (ImGui) jest rysowane po grafie, na obrazie swapchaina, bez znaczników czasu; koszt CPU wykresów jest zmierzony (`chart_tests`), koszt GPU nie. Propozycja: znaczniki czasu wokół passa UI w backendach (`WindowBackend::endFrame`) jako statystyka „UI GPU”.
