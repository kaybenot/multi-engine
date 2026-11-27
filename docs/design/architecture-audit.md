# Audyt architektury: etapy 3–7 (fundamenty)

Dokument projektowy i dziennik prac etapów 3–7 planu z audytu architektury (listopad 2026). Etapy 0–2 (zabezpieczenia, dźwięk) opisuje [audio-engine.md](audio-engine.md); magazyn encji i jego pomiary ma własny dokument: [ecs.md](ecs.md).

Każdy etap kończył się pełnym `build.bat test` (17 zestawów testów C++, testy edytora w trybie agenta i cofania, testy C#, przykłady z dokumentacji) i osobnym commitem. Sekcja 6 mówi wprost, czego z planu **nie** zrobiono.

Prace mają dwie tury: pierwsza (commity `e5df6bc`…`06687f6` na `main`) zrobiła fundamenty, druga (gałąź `audyt-dokonczenie`) dokańcza to, co pierwsza zostawiła w sekcji 6. Fragmenty dopisane w drugiej turze są oznaczone „(dokończenie)".

## 1. Etap 3: runtime poza `me.netcode`

**Problem.** Pakiety, które nie mają nic wspólnego z siecią (dźwięk, woda, efekty, teren), zależały od `me.netcode`, bo tam mieszkały `ClientHost`, `MapInstance`, `HostSystem` i punkty zaczepienia pakietów. Interfejs fizyki należał do pakietu, który ją implementuje.

**Rozwiązanie.**

- `core/include/me/runtime/WorldHost.h`: `WorldHost` to świat, który działa (jego `World`, czas, pauza, transformacje do rysowania, fizyka, systemy). `ClientHost` i `MapInstance` go implementują; pakiety spoza sieci widzą tylko ten interfejs. `WorldHooks` to odpowiednik `NetcodeHooks` dla takich pakietów (świat serwera / klienta powstał, znika).
- `core/include/me/runtime/HostSystem.h`: `HostSystem` ma fazę (`Input`, `PrePhysics`, `Gameplay`, `PostPhysics`, `Animation`, `Audio`, `PreRender`), nazwę i listę systemów, po których ma działać. `SystemSchedule` układa je: faza, potem kolejność dodania, z uwzględnieniem `after()`.
- Interfejs fizyki (`PhysicsWorld.h`, komponenty, formaty plików kolizji) jest w `core/include/me/physics`. Pakiet `me.physics` został implementacją na Jolt.
- `package.json` ma nowe pole `editorDependencies`: pakiety potrzebne tylko kodowi edytora danego pakietu. Czyta je CMake (`cmake/Packages.cmake`), `PackageManifest` i test zależności.
- Kolejność ładowania pakietów znosi wzajemne zależności opcjonalne (dwa pakiety, z których każdy używa drugiego, gdy jest włączony).

**Wynik.** `me.audio`, `me.water`, `me.vfx`, `me.terrain` nie zależą od `me.netcode`. Lista znanych naruszeń w `tests/dependency_exceptions.txt` skurczyła się z 20 pozycji do jednej (cykl renderer ↔ `me.vfx`), a po etapie 5 jest pusta.

## 2. Etap 4: usługi wspólne

### 2.1 `JobSystem` (`core/include/me/core/JobSystem.h`)

Jedna pula wątków procesu. Wątek roboczy ma własną kolejkę (bierze najnowsze zadanie, bezczynne wątki kradną najstarsze od innych), do tego kolejki zadań oddanych z innych wątków, według priorytetu.

- `run()` + `wait()`: zadanie wykonane później; czekający wątek pomaga przy innych zadaniach.
- `parallelFor(count, grain, fn, maxThreads)`: stałe zakresy po `grain` elementów, więc wynik nie zależy od liczby wątków. `worker` przekazywany do `fn` jest unikalny wśród wątków jednego wywołania (indeks pamięci roboczej).
- Priorytet `Background` (ładowanie, dekodowanie): tylko bezczynne wątki robocze, nigdy wątek, który na coś czeka. Klatka nie zaczyna długiego ładowania dlatego, że czekała na krótkie zadanie.

Klienci puli:

| Kto | Przedtem | Teraz |
|---|---|---|
| `WorkerPool` serwera (`me.netcode`) | własne wątki na serwer | limit wątków nad wspólną pulą; API bez zmian |
| pula grafu terenu (edytor) | własne wątki | `JobSystem::parallelFor` |
| `SoundCache` (`me.audio`) | wątek ładujący | zadania `Background`, kilka dźwięków naraz |
| ładowarka siatek i tekstur renderera | wątek „Asset loader" | jedno zadanie `Background` naraz, w kolejności zgłoszeń |
| budowanie siatki nawigacji | wątki tworzone na każde budowanie | zadania puli |
| `AssetManager` | – | zadania `Background` |

#### Pozostałe wątki na puli (dokończenie)

`core/include/me/core/SerialJobs.h`: kolejka prac wykonywanych jedna po drugiej jako jedno zadanie `Background` naraz. Zastępuje wzorzec „własny wątek, który czyta pliki": prace nie nakładają się na siebie (nie potrzebują blokad między sobą), a destruktor porzuca to, co nie ruszyło, i czeka na pracę w toku.

| Kto | Przedtem | Teraz |
|---|---|---|
| `PipelineLibrary` (`me.graphics`, kompilacja potoków w tle) | do 8 własnych wątków na urządzenie | do tylu samych zadań `Background` naraz („runnerów"), każde opróżnia kolejkę i kończy się; `stopPipelineThreads()` kompiluje resztę kolejki na miejscu i czeka na runnery |
| `NavMeshStreamer` (komórki siatki nawigacji mapy ze streamingiem) | wątek na streamer | `SerialJobs` |
| `CellStreamer` (komórki mapy klienta) | wątek na streamer | `SerialJobs`, każda praca bierze najbliższą komórkę z kolejki |
| `EditorTask` (kroki `Where::Worker`: otwieranie projektu, import, wypalanie) | `std::thread` na krok | zadanie `Background` na krok |
| kompilator Shader Graph i kompilator VFX w tle (edytor) | wątek na serię kompilacji | `SerialJobs` |
| podgląd grafu terenu (`PreviewWorker`) | wątek na okno | `SerialJobs`; `Evaluator` z pamięcią podręczną jest polem obiektu |
| wypalanie siatki nawigacji i sprawdzanie nieaktualnych kafli (edytor) | `std::thread` na zadanie | zadanie `Background` |
| kształty fal w edytorze dźwięku (`WaveformCache`) | wątek | `SerialJobs` |

Wszystkie długie prace idą priorytetem `Background`: biorą je tylko wątki robocze bez innego zajęcia, a wątek, który na coś czeka (`wait`, `parallelFor`), nigdy nie zaczyna cudzej kompilacji ani importu.

**Co zostało osobnym wątkiem i dlaczego.** Kryterium: wątek urządzenia, blokujące wejście / wyjście albo oczekiwanie na proces potomny. Taka praca trzymałaby wątek puli bezczynnie przez cały czas oczekiwania.

| Wątek | Powód |
|---|---|
| sterowanie dźwiękiem (`AudioEngine`) | wątek urządzenia: budzi się w rytmie bloków miksera i nie może czekać na wolny wątek puli |
| odbicia Steam Audio | własna pętla symulacji taktowana czasem, żyje tak długo jak spatializer |
| `HttpServer` (akceptowanie i obsługa połączeń) | blokujące gniazda |
| próbnik profilera (`Sampler`) | musi działać niezależnie od puli, którą próbkuje |
| konsola serwera (`runtime/server/main.cpp`) | blokujące czytanie stdin |
| LSP (`LspClient`), czytniki potoków procesów (`Platform.cpp`) | blokujące czytanie potoków |
| Git, build skryptów / gry / pakietów (`EditorApp`, `BuildAndRun`, `PackageBuild`), narzędzia uruchamiające polecenia (`BuiltinToolsProject`), `slangc` w kompilatorach (`std::async` na proces) | oczekiwanie na proces potomny |
| rejestr pakietów, okno instancji, zdalny profiler, edytor bazy danych | blokujące połączenia sieciowe |
| narzędzia MCP z `ToolThread::Worker` (`ToolRegistryImpl`) | wywołanie może blokować do limitu czasu narzędzia (sieć, procesy) |
| zapis stanu gry (`SaveGames`, `std::async`) i sprawdzenie układu projektu (`ContentBrowser`) | blokujący zapis / przegląd plików, na którego wynik ktoś czeka przez `future` |
| `AgentSelfTest` | klient HTTP testu samego edytora, z definicji poza nim |

Kryterium „`std::thread` tylko w `JobSystem` i tam, gdzie wątek blokuje się na urządzeniu, wejściu / wyjściu albo procesie" jest spełnione.

#### `parallelFor` w animacji i w cullingu cieni (dokończenie)

Oba miejsca zmierzono w Release na tej samej maszynie (16 wątków sprzętowych, RTX 3070) przed zmianą i po niej.

**Animacja.** `AnimationSystem::update` robi teraz dwa przebiegi: szeregowy (stan odtwarzania, automaty, zdarzenia, pola komponentów) i równoległy „pozowanie" (`poseInstance`: próbkowanie klipów i warstw, mieszanie, przestrzeń modelu, paleta skinningu, granice), w którym encja zależy tylko od siebie. Kawałki po 16 encji, więc wynik nie zależy od liczby wątków. `animation_bench --frames 300`, ms na klatkę:

| Przypadek | 100 encji przed | 100 po | 1000 encji przed | 1000 po |
|---|---:|---:|---:|---:|
| kości (jeden klip) | 0,194 | 0,065 | 2,140 | 0,329 |
| kości (przenikanie) | 0,330 | 0,103 | 3,469 | 0,715 |
| kości (drzewo mieszania, 2 klipy) | 0,326 | 0,089 | 3,519 | 0,607 |
| animator, warstwa bazowa | 0,261 | 0,091 | 2,772 | 0,626 |
| animator + warstwa nadpisująca | 0,396 | 0,129 | 4,348 | 0,982 |
| animator + warstwa addytywna | 0,466 | 0,144 | 5,119 | 1,052 |
| animator + obie warstwy | 0,594 | 0,182 | 6,378 | 1,414 |

**Culling.** Renderer nie odrzuca obiektów kamery na CPU (robi to GPU); na CPU liczy granice rzucających cień i testuje je z kaskadami (`SceneRenderer::planShadows`). Granice i testy kaskad rysowanych w tej klatce idą przez `parallelFor` w kawałkach po 2048 obiektów (maska kaskad na obiekt, listy rzucających składane potem po kolei, więc kolejność rysowania jest ta sama). `render_bench`, 200 klatek:

| Scena | obiektów | culling cieni przed | po | CPU klatki przed | po |
|---|---:|---:|---:|---:|---:|
| forest | 28 981 | 1,20 ms | 0,37 ms | 4,83 ms | 4,19 ms |
| crowd | 241 | 0,145 ms | 0,141 ms | 0,84 ms | 0,78 ms (szum) |

Sceny poniżej 2048 obiektów liczą się jak dotąd na wątku renderera (jeden kawałek). Testy kafli atlasu świateł lokalnych zostały szeregowe: skrót zawartości kafla zależy od kolejności obiektów.

### 2.2 `AssetManager` (`core/include/me/assets/AssetManager.h`)

- Pakiet rejestruje loader typu C++ (`registerLoader<T>`), kod prosi o zasób po identyfikatorze: `load<T>(id)` wraca od razu z `AssetRef<T>` (stan: ładowany / gotowy / błąd), `get<T>(id)` czyta przed powrotem, `preload<T>(ids)` zaczyna wiele naraz.
- Zasób proszony dwa razy czyta się raz; żyje, dopóki ktoś go trzyma, `trim()` zwalnia nieużywane.
- **Jedno miejsce decyzji o plikach.** Hot reload jest domyślnie włączony (edytor, narzędzia, testy): `pollChanges()` kilka razy na sekundę sprawdza pliki załadowanych zasobów. Zbudowana gra (`GameRuntime::load`) go wyłącza i od tej chwili żaden cache nie pyta dysku o czas pliku.
- W kodzie runtime nie ma ani jednego `last_write_time` poza `AssetManager.cpp`.

#### Cache pakietów na `AssetManager` (dokończenie)

Wszystkie cache zasobów pakietów trzymają teraz dane w `AssetManager`. Klasy, których używa reszta kodu (`ActionLibrary`, `AnimationAssets`, `UiAssets`, `VolumeProfileCache`, `TerrainStore`, `NavMeshLibrary`, `AudioEngine::event`), zostały jako cienkie fasady z tym samym API, więc systemy, edytor i C# nie wymagały zmian.

Co doszło w `AssetManager`, żeby to było możliwe:

| Funkcja | Po co |
|---|---|
| `AssetLoaderOptions` | skąd loader bierze plik (`importedExtension`: dane pochodne `Library/Imported/<id>.skel`, nie wymagają wpisu w bazie), jakiego rodzaju zasoby czyta (`kind`, `extension`), czy brak pliku jest normalny (`optional`), czy plik ma być obserwowany (`watch`), budżet, prefiks ostrzeżeń |
| `loadNow<T>` / `get<T>` | synchroniczne wczytanie tam, gdzie kod dziś czyta plik od razu (tick serwera, narzędzia, testy) |
| `loadFresh<T>` | jak `loadNow`, ale przy włączonym hot reloadzie najpierw sprawdza czas pliku (patrz decyzje niżej) |
| `loadFile<T>` / `getFile<T>` | zasób, który jest plikiem spoza bazy (indeks siatki nawigacji, prefab z bazy innej niż aktywna) |
| `find<T>` | zasób, jeśli jest w pamięci; nigdy nie czyta |
| `put<T>` | zasób podany z pamięci (edytor pokazuje to, co jest edytowane; test bez pliku); bez pliku zostaje „przypięty" |
| `generation<T>()` | licznik zmian typu (ponowne wczytanie, `put`, unieważnienie): systemy, które trzymają rzeczy zrobione z zasobów, porównują go raz na klatkę |
| `refresh()` | to samo sprawdzenie co `pollChanges()`, ale natychmiast i na wątku wywołującego (testy, narzędzia) |
| `setBudget<T>` / `typeStats<T>` | budżet pamięci typu: ponad budżetem wypadają zasoby, których nikt nie trzyma i których nie użyto w dwóch ostatnich klatkach, od najdawniej używanych |
| `preloadSet(ids)` → `AssetSet` | wczytanie w tle wszystkiego, co zarejestrowane loadery robią z listy zasobów (wg rodzaju zasobu), trzymane w pamięci, dopóki żyje zestaw |
| `AssetLoaderSet` | rejestracja loaderów pakietu: przy starcie obiektu `Package`, wyrejestrowanie w jego destruktorze; fasady wołają `ensure()`, żeby kod bez obiektu pakietu (testy, narzędzia) też działał |

Wersje (`AssetRef::version()`) są unikalne w procesie, więc porównanie wersji wykrywa też slot utworzony od nowa. Zmiana aktywnej bazy zasobów (`setActiveAssets`, `AssetDatabase::close`) unieważnia wszystko, co ma plik.

| Cache | Typ w `AssetManager` | Uwagi |
|---|---|---|
| foliage (`WorldView.cpp`) | `FoliageAsset` | `foliageAsset(id)` w `me.rendering` |
| `VolumeProfileCache` | `VolumeProfile` | cache trzyma już tylko profil z nadpisaniami z C# na wierzchu; `put()` edytora to `AssetManager::put` |
| `ActionLibrary` | `ActionDef` (`.action` z `Library/Imported`) | tagi rozwiązuje loader; definicje z `add()` są przypięte; zmiana tagów unieważnia typ |
| `AnimationAssets` | `Skeleton`, trzy warianty zestawu klipów (wszystko / właściwości / metadane), `BlendTree`, `AnimatorController` | `generation()` to suma generacji typów |
| `UiAssets` | dokument i arkusz stylów razem z ostrzeżeniami z czytania | plik, którego nie da się sparsować, też jest zasobem (ostrzeżenia dla edytora) |
| prefaby (`Scene.cpp`) | `PrefabAsset` (JSON) | po id, gdy baza jest aktywna; po ścieżce w przeciwnym razie |
| kształty kolizji (`JoltPhysicsWorld.cpp`) | siatka, otoczka wypukła, pole wysokości jako osobne typy | każdy powstaje dopiero, gdy ciało go potrzebuje; rozmiar z `Shape::GetStats()` |
| eventy dźwięku (`AudioEngine`) | `AudioEventDesc` | `reloadProject()` unieważnia typ |
| `NavMeshLibrary` | `NavMeshSet` (po pliku indeksu folderu) | budżet 1 bajt: w pamięci zostają tylko siatki używane (jak wcześniej `weak_ptr`) |
| `TerrainStore` | `TerrainData`, `TerrainMaterial` | `watch = false` (patrz decyzje) |
| renderer: siatki, tekstury | `MeshData` (budżet 32 MB), `TextureData` (budżet 64 MB) | patrz niżej |
| renderer: materiały, shadery, efekty | `MaterialFile`, `CompiledShader`, `vfx::CompiledEffect` | przez `defaultAssetLoader` |

**Renderer.** Publiczne API się nie zmieniło: `SceneRenderer` dalej dostaje `setMeshLoader` / `setAssetLoader` (testy i podglądy podają własne loadery). `defaultAssetLoader(assets)` zapisuje w `AssetLoader::project` bazę, z której czyta; dopóki jest ona aktywną bazą procesu, renderer bierze siatki i tekstury wprost z `AssetManager` (`load<MeshData>` w tle albo `loadNow` bez trybu asynchronicznego) i wgrywa je na GPU w `applyAsyncLoads()` w tym samym budżecie 4 ms na wywołanie. Dane w pamięci głównej są wspólne dla wszystkich rendererów procesu (widok sceny, widok gry, miniatury czytają plik raz, jeśli proszą w tym samym czasie) i znikają niedługo po wgraniu (budżety). Zasoby GPU zostają własnością renderera. Kolejka `AsyncLoads` została dla loaderów podanych z zewnątrz.

**Preload mapy.** `GameWarmup` (klient i tryb Play) przy zmianie mapy woła `AssetManager::trim(1)` i `preloadSet()` dla zasobów, do których odwołują się sceny mapy (`mapAssetReferences`): siatki, tekstury, szkielety i klipy modeli, prefaby, eventy dźwięku, dokumenty UI, tereny… ładują się w tle za ekranem ładowania zamiast pojedynczo w pierwszej klatce, która ich potrzebuje. Zestaw jest zwalniany, gdy gra przechodzi w fazę `Gameplay`. Mapy ze streamingiem są pomijane (ich pliki wymieniają o wiele więcej, niż klient ma naraz w pamięci).

**Decyzje.**

- *Ponowne wczytanie przychodzi przez `pollChanges()`*, które wołają pętle klienta i edytora oraz fasady (`ActionLibrary::poll()`, `AnimationAssets::poll()`, `UiAssets::poll()` wołane przez systemy co tick, więc serwer deweloperski i testy też sprawdzają pliki). Różnica wobec starych cache: zmieniony plik jest czytany w tle, a nie na wątku, który pierwszy o niego zapyta; do tego czasu wszyscy widzą poprzednią wersję. Plik, który zniknął, zostawia ostatnią wczytaną wersję (wcześniej `AnimationAssets` zwracało wtedy brak zasobu).
- *Trzy miejsca używają `loadFresh` zamiast czekać na `pollChanges()`*: prefaby (`instantiatePrefab`), kształty kolizji i siatki nawigacji. Stary kod sprawdzał tam czas pliku przy każdym użyciu i zależą od tego przepływy edytora (zapis prefabu i natychmiastowy spawn, reimport modelu i odtworzenie ciał) oraz test `NavigationTests` (nowy wypiek widoczny dla następnej instancji). W zbudowanej grze `loadFresh` nie dotyka dysku.
- *Zasoby GPU renderera* są unieważniane tak jak dotąd, przez edytor po imporcie (`invalidateAsset` / `invalidateMesh`), a renderer unieważnia wtedy także dane w `AssetManager`. Nie da się tego oprzeć na `pollChanges()`, bo kopie siatek i tekstur w pamięci głównej celowo nie są trzymane (budżety), więc nie ma czego obserwować. Materiały, shadery i efekty czytane są przez `loadFresh` w chwili tworzenia obiektu GPU.
- *`TerrainStore` ma `watch = false`*: teren jest edytowany w pamięci (pędzle), a edytor sam zapisuje plik, więc automatyczne wczytanie zmienionego pliku podmieniłoby obiekt, który ktoś właśnie rzeźbi. O ponownym czytaniu decyduje, jak dotąd, `TerrainStore::fileChanged()`. W trybie edycji magazyn trzyma `AssetRef` wszystkiego, co wydał, więc `trim()` ani budżet niczego mu nie zabiorą. `AssetManager` daje tu wczytywanie, statystyki pamięci i preload z mapą.
- *`VfxRuntime` nie jest cache zasobów* (to kolejka żądań: eventy, nadpisania, one-shoty), więc nie było czego przenosić; skompilowane efekty czyta renderer przez `defaultAssetLoader` (wiersz wyżej).
- *`SoundCache`* (zdekodowane próbki) zostaje własnym cache `me.audio`: ma własne przypinanie eventów, strumieniowanie długich plików i limit pamięci z etapu 2, a jego praca już idzie przez `JobSystem`.
- *Format paczek* nie powstał; projekt jest w sekcji 6.
- `kPackageAbiVersion` = 12 (zmienił się układ `detail::AssetSlot` i klas fasad).

### 2.3 Wspólna klatka widoku gry (`me/render/GameFrame.h`)

Kroki, które osobno składały `runtime/client/main.cpp`, `GameView.cpp` i `EditorViewport.cpp`: `buildGameView` (kamera, światła, środowisko, czas), `applyGameQuality` / `applyProjectQuality` (poziom jakości wybrany przez grę i opcje cieni gracza), `renderGameView` (rysowanie z klatką rozgrzewki shaderów). Build i tryb Play w edytorze używają tych samych funkcji.

#### `ClientFrame`: jedna pętla klatki (dokończenie)

`me/render/ClientFrame.h` (`render::ClientFrame`) składa te kroki w jedną klasę. Właściciel ją konfiguruje (renderer, pakiety, nazwa klatki w profilerze, czy to edytor) i woła kroki po kolei:

| Krok | Co robi | Kto woła |
|---|---|---|
| `begin()` | `perf::frame()`, znacznik klatki profilera, `AssetManager::pollChanges()`, zegar (`dt` ≤ 0,25 s) | `runtime/client/main.cpp`, `editor/src/main.cpp` |
| `endUpdate(dt)` | praca pakietów raz na klatkę po aktualizacji światów (`FrameHooks`) | oba, po `session.update` / `EditorApp::update` |
| `prepareGameView(in)` | kamera, światła, środowisko, cięcie obrazu po zmianie mapy, krok rozgrzewki shaderów | klient, `GameView.cpp` |
| `drawGameOverlays(o)` | UI gry i nakładki pakietów | klient, `GameView.cpp` |
| `renderGameView(cmd, i)` | obiekty do narysowania, jakość gry, faza potoków, klatka rozgrzewki, obraz (bez kamery: czarny) | klient, `EditorViewport.cpp` |
| `endRender()` | statystyki klatki (profiler, `GraphicsSettings.LastFrame`) | klient, `EditorViewport.cpp` |

Różnice między buildem a edytorem są w jednym miejscu (`Config::editor`): edytor ustawia jakość gry i fazę potoków tylko wokół rysowania widoku gry i rysuje go także w trakcie rozgrzewki, a zbudowany klient pokazuje wtedy ekran ładowania. Widok sceny edytora (kamera edytora, podświetlenia, znaczniki) zostaje w `EditorViewport.cpp`; z `ClientFrame` bierze kroki procesu (`begin`, `endUpdate`, `endRender`) i rysowanie widoku gry.

**Jedno `AudioEngine::update()`.** Nowy interfejs `me/runtime/FrameHooks.h` (core): pakiet, który ma coś do zrobienia raz na klatkę procesu, implementuje `onFrameUpdated(dt)`. `AudioPackage` woła w nim `AudioEngine::update()` i przełącza silnik w tryb `frameDriven`; `AudioSystem` każdego świata klienta i edytor dźwięku przestają wtedy wołać `update()` same. Przy dwóch klientach w trybie Play pozycje 3D idą do spatializera raz na klatkę, a nie trzy razy. Kod bez takiej klatki (testy, narzędzia) działa jak dotąd: `AudioSystem` woła `update()` po swoim świecie.

**Decyzje.**

- Klasa jest w `me.render.universal`, nie w `runtime/common`: edytor nie linkuje biblioteki `me_game_runtime`, a wszystkie kroki, które klasa składa (`GameFrame.h`, `WorldView.h`, `ViewOverlay.h`, `GameWarmup.h`), już tam są.
- Zdarzenia okna, wejście i sesja zostają u właściciela pętli (SDL w kliencie, ImGui i `PlaySession` w edytorze): ich wspólna część to kolejność, którą wymusza `begin` → aktualizacja → `endUpdate`.
- Edytor przed rysowaniem sprawdza, czy przygotowany widok jest nadal aktualny (`gameViewIs`): przycisk Stop jest częścią tej samej klatki UI, więc świat klienta może już nie istnieć.

Sprawdzone w działającym edytorze (tryb Play, widok gry) i w zbudowanej grze uruchomionej z edytora (`game_build`: menu, nowa gra, HUD, dźwięk): [widok gry w Play](architecture-audit/etap3-widok-gry-play.png), [klient z buildu](architecture-audit/etap3-klient-z-buildu.png).

## 3. Etap 5: renderer

- **Cykl renderer ↔ `me.vfx` usunięty.** Format skompilowanego efektu (`VfxEffect.h/.cpp`) i interfejs usług (`VfxRenderServices.h`) przeszły do `me.rendering` (`me/rendering/…`): to format zasobu renderowania, jak siatka czy materiał (interfejs usług zniknął w 3.2: odkąd cząstki są w pakiecie, renderer niczego od `me.vfx` nie woła). Renderer nie wymienia już `me.vfx` w manifeście, `me.vfx` opcjonalnie używa renderera. Lista wyjątków testu zależności jest pusta.
- **`SceneRenderer.cpp` (3941 linii) podzielony tematycznie**, bez zmiany zachowania (podział samej klasy: 3.1):

| Plik | Zawartość |
|---|---|
| `SceneRenderer.cpp` | klatka (`render`, `renderView`), `shutdown` |
| `SceneRendererInit.cpp` | `init`: układy, wbudowane potoki i zasoby |
| `SceneRendererPipelines.cpp` | potoki i ich warianty (materiały, cienie, prepass) |
| `SceneRendererAssets.cpp` | bufory, siatki, tekstury, shadery i materiały, ładowanie w tle |
| `SceneRendererTargets.cpp` | cele renderowania, mapy cieni, zestawy zasobów klatki, limity jakości |
| `SceneRendererDraw.cpp` | rysowanie zakresów, wektory ruchu, skinning GPU, rozszerzenia, siatka edytora |
| `SceneRendererShadows.cpp` | planowanie i nagrywanie przebiegu cieni |
| `SceneRendererInternal.h` | wspólne nagłówki, małe funkcje pomocnicze, ładowarka w tle |

  Największy plik renderera ma teraz 1486 linii (`Vfx.cpp`); `SceneRenderer.cpp` 1370.
- Nagłówki `PostProcess.h`, `Shadows.h`, `ScreenEffects.h` są publiczne (`me/render/…`), a `RendererExtension::collect` dostaje `WorldHost` (etap 3): rozszerzenia renderera nie sięgają do katalogu `src/` ani do `me.netcode`.

Testy obrazów (`render_tests`, `frame_capture_tests`, `pipeline_cache_tests`) przechodzą bez zmian obrazów referencyjnych.

### 3.1 Klasa `SceneRenderer` w warstwach (dokończenie)

Klasa została podzielona według odpowiedzialności na cztery warstwy i fasadę. Każda warstwa jest osobną klasą w osobnym nagłówku, ma własny stan i własne metody i widzi tylko warstwy pod sobą (dziedziczenie liniowe):

| Klasa (`me/render/…`) | Odpowiedzialność | Stan |
|---|---|---|
| `GpuResources` | obiekty urządzenia: bufory, obrazy, siatki, tekstury i ich ładowanie (przy pierwszym użyciu albo w tle) | `meshes_`, `textures_`, loadery, kolejki ładowania, zasoby skinningu siatek |
| `PipelineCache` | shadery i potoki z nich: główny, warianty, prepass, cienie; układy wspólne wszystkim shaderom; zapis „przepisów" potoków | `shaders_`, układy, polityka brakującego potoku |
| `MaterialSystem` | materiały: shader, wartości właściwości, tekstury; który potok shadera rysuje materiał | `materials_`, pula zestawów tekstur, materiały wbudowane |
| `VisibilitySystem` | co klatka rysuje i gdzie: posortowane obiekty, obiekty ze skinningiem i w ruchu, rzucający cień w każdej kaskadzie i kaflu atlasu | `sorted_`, listy rzucających, `ShadowPlanner` |
| `SceneRenderer` | klatka: cele, mapy cieni, przebiegi, cechy renderera, rozszerzenia (w tym cząstki `me.vfx`: 3.2) | reszta |

- **Publiczne API bez zmian.** Publiczne metody warstw są publicznymi metodami `SceneRenderer` (dziedziczenie publiczne), więc pakiety, edytor i testy nie wymagały żadnej zmiany. Typy zagnieżdżone (`SceneRenderer::PipelineRecipe`, `MeshLoader`, `kMeshLoading`…) nadal są dostępne pod starymi nazwami.
- **Zależności w górę są jawne.** Tam, gdzie niższa warstwa potrzebowała czegoś od klatki, powstał wąski punkt styku: `GpuResources::uploadLoaded()` mówi, co doszło (klatka sama unieważnia pamięć cieni i zestawy tekstur materiałów), `PipelineCache` pyta klatkę przez trzy funkcje wirtualne (układ potoków cząstek, format map cieni, antyaliasing), a `VisibilitySystem::selectShadowCasters()` dostaje widok, ustawienia cieni i statystyki jako argumenty.
- **Nagłówki.** `SceneRenderer.h` ma 438 linii (było 904); typy, które podaje wołający (`DrawItem`, `SceneView`, `SceneLight`, `AssetLoader`…), są w `SceneTypes.h`. Największy plik renderera to `SceneRenderer.cpp` (1413 linii); `Vfx.cpp` (1487) wyszedł z renderera do `me.vfx` (3.2).
- **Decyzja: warstwy zamiast osobnych obiektów.** Audyt mówił o czterech obiektach, które fasada składa. Kod renderera i zaprzyjaźnione klasy (`RenderContext`, `TerrainRenderer` w `me.terrain`, rozszerzenie wody, a do 3.2 także `Vfx`) sięgają do pól renderera w kilkuset miejscach; zamiana na pola-obiekty wymagałaby zmiany każdego z nich, także w pakietach, czego zadanie zabraniało („pakiety i edytor nie wymagają zmian"). Warstwy dają podział odpowiedzialności, jawny kierunek zależności i mniejsze nagłówki bez dotykania tych miejsc. Czego nie dają: warstwy nie da się utworzyć ani przetestować bez pozostałych.

Sprawdzenie: `render_tests`, `render_tests --gpu`, `frame_capture_tests --stress`, `pipeline_cache_tests` z tym samym wynikiem co przed zmianą (w `--gpu` te same dwa niepowodzenia, AO i SSGI, które są w logach od 2026-11-16: nie dotyczą tej pracy); edytor (widok sceny, tryb Play) obejrzany w trybie agenta.

### 3.2 Cząstki jako rozszerzenie renderera w `me.vfx` (dokończenie)

Symulacja i rysowanie cząstek (`Vfx.cpp`, `Vfx.h`) wyszły z renderera do `packages/me.vfx/render` i działają jako pełne rozszerzenie za `RendererExtension`. Renderer nie ma już żadnego kodu cząstek: zniknęły pole `vfx_`, `friend class Vfx` i wszystkie 27 wywołań z klatki; w ich miejscu klatka woła punkty zaczepienia na każdym rozszerzeniu. Logika `Vfx` nie zmieniła się: różnice w pliku to zamiana odwołań do pól renderera na jego publiczne funkcje.

**Nowe punkty zaczepienia** (`me/render/RendererExtension.h`). Interfejs rozróżnia teraz dwie role. *Geometria sceny* (teren, woda) to dotychczasowe `prepare` / `record` / `drawPrepass` / `drawOpaque` / `drawShadows`, wołane, gdy `prepare()` zwróci prawdę; widok z taką geometrią ma treść nieprzezroczystą (prepass, MSAA). *Efekty* (cząstki) nie są geometrią sceny, więc same nie włączają prepassu ani MSAA; ich punkty są wołane na każdym rozszerzeniu, niezależnie od `prepare()`:

| Punkt zaczepienia | Kiedy w klatce | Do czego służy cząstkom |
|---|---|---|
| `beginView(ExtensionFrame)` | po posortowaniu obiektów widoku, przed zapisem buforów klatki | instancje efektów, plan spawnu, materiały (`useMaterial`), culling po macierzy widoku bez jittera |
| `recordSimulation` | grupa „Prepare", po skinningu | przebieg obliczeniowy „VFX Simulation": raz na klatkę |
| `recordViewCompute` | przed prepassem głębi | „VFX Lights & Sort": światła cząstek do klastrów widoku, sortowanie |
| `drawOpaqueEffects` | w przebiegu nieprzezroczystym, po obiektach i po `drawOpaque` | wyjścia nieprzezroczyste i wycinane |
| `drawShadowEffects` | w każdej kaskadzie głównego światła | cienie cząstek-siatek |
| `recordBeforeTransparent(color, depth)` | przed przebiegiem przezroczystym | kopie głębi („VFX Depth") i koloru („VFX Scene Color") |
| `readTransparent(RGBuilder)` | deklaracja przebiegu przezroczystego | odczyt tych kopii |
| `transparentDraws` + `drawTransparent(index)` | w przebiegu przezroczystym | renderer scala rysowania rozszerzeń z posortowanymi obiektami sceny (kolejka, potem od najdalszych) i woła każde w swoim miejscu |
| `lights(ExtensionLights)` | przy zapisie zestawu klatki | bufory wiązań 18 i 19 (światła cząstek i ich kosze) oraz `FrameData::vfx` |
| `particlePipelineLayout()` | tworzenie potoku shadera z `vertexSource` cząstek | układ potoków: zestawy 0–2 renderera, zestaw 3 cząstek, 128 bajtów stałych |
| `invalidateAsset`, `dropTarget` | zmiana zasobu na dysku, usunięcie celu renderowania | skompilowany efekt i jego instancje, historia głębi celu |
| `effects()` → `EffectPlayer` | API efektów renderera | `SceneRenderer::effectStats`, `effectError`, `prewarmEffect` i siatka błędu w miejscu zepsutego efektu pytają rozszerzenie, które odtwarza `SceneLighting::effects` |

`ExtensionInit` niesie teraz układy zestawów 1 i 2, katalog skompilowanych shaderów, wyrównanie buforów i liczbę klastrów siatki świateł; `ExtensionFrame` numer celu renderowania; `ExtensionDraw` i `ExtensionShadowDraw` liczniki klatki (`RenderStats`), do których rozszerzenie dopisuje swoje rysowania.

**Dostęp zamiast przyjaźni.** To, co `Vfx` czytał z pól, ma publiczne funkcje w warstwach (każda z nich to wąskie pytanie, nie cały kontener):

| Było (pole) | Jest (funkcja publiczna) |
|---|---|
| `meshes_[h]` | `GpuResources::meshBuffers(uchwyt)`: bufory wierzchołków i indeksów, liczby |
| `materials_[m].textures`, `.shader` | `MaterialSystem::materialTextureSet(m)`, `shadowPipelineForMaterial(m)` |
| `shaders_[h].pipeline` | `PipelineCache::shaderReady(h)` |
| `materialOffsets_[m]` | `SceneRenderer::materialBlockOffset(m)` |
| `build_.frameSet`, `build_.frameOffset` | wskaźniki w `ExtensionFrame` (już były, używały ich teren i woda) |
| `sorted_`, `skinnedOffset_`, `rings_[i].skinned` | `SceneRenderer::frameItems()`, `skinnedVertices(obiekt, klatka, …)` |
| `samplers_[f][w]`, `createImage`, `destroyImageLater`, `assetLoader_`, `allocateInputSet` | te same funkcje jako publiczne (`samplerFor`, `assetLoader()`) |
| `stats_` | `ExtensionDraw::stats` |
| układy zestawów, `alignment_`, `ClusteredLights::kClusters` | pola `ExtensionInit` |

**Co się zmieniło w zachowaniu.**

- Renderer bez załadowanego `me.vfx` nie ma cząstek ani ich zasobów GPU (wcześniej każdy `SceneRenderer` tworzył je w `init()`). Rozszerzenie powstaje jak teren i woda: przy pierwszym `render()` albo `prewarmEngine()` / `prewarmEffect()`, i od nowa, gdy zmieni się rejestr rozszerzeń (pakiet doszedł albo odszedł); wtedy instancje efektów zaczynają od początku. Rejestracja jest liczona, więc dodatkowe zestawy pakietów (tryb Play) niczego nie przebudowują.
- `shutdown()` renderera zamyka rozszerzenia jako pierwsze (niszczą własne shadery i materiały) i zeruje ich wersję, więc renderer ustawiony ponownie tworzy je od nowa (wcześniej teren i woda nie wracały).
- `kPackageAbiVersion` 12 → 13 (nowe funkcje wirtualne i pola struktur `RendererExtension.h`).
- Interfejs usług `VfxRenderServices.h` usunięty: `Vfx` jest w pakiecie i woła `VfxRuntime::report` wprost.
- Próba webowa (`packages/me.graphics.webgpu/web/CMakeLists.txt`) nie kompiluje już cząstek (nie ma systemu pakietów ani efektów w scenie); z listy zniknął `Vfx.cpp` i ścieżka nagłówków `me.vfx`. Nie zbudowano jej (brak Emscriptena na tej maszynie).

**Co zostało w rendererze i dlaczego.** Kontrakt wiązań shaderów jest renderera: wiązania 18 i 19 w układzie zestawu klatki, `FrameData::vfx`, `ShaderVertexSource` w tworzeniu potoków (układ potoków cząstek daje rozszerzenie) i biblioteka `shaders/lib/me_vfx.slang`, którą dołącza każdy skompilowany efekt i `me_lighting.slang`. Jądra `vfx.slang` (`csReset`, `csLightBin`…) kompilują się razem z nią w shaderach renderera; rozszerzenie wczytuje je z katalogu shaderów podanego w `ExtensionInit`. Zostały też `SceneLighting::effects`, `AssetLoader::effect` i format efektu w `me.rendering`: to dane, które podaje wołający renderer, nie kod cząstek.

Sprawdzenie: na tej samej maszynie przed zmianą i po niej. `render_tests --gpu`: 832 sprawdzenia, te same dwa niepowodzenia (AO i SSGI z sekcji 6); z `--vfx` (efekty z szablonów VFX Graph): 880 sprawdzeń, te same dwa. Z 63 obrazów `--gpu` 56 jest identycznych bajt po bajcie; pozostałe 7 to sceny SSGI, które różnią się też między dwoma przebiegami kodu sprzed zmiany. Obrazy efektów zależą od zegara (krok symulacji i ziarno biorą czas rzeczywisty), więc porównane zostały liczbowo: średnia różnica stary–nowy to 0,01–1,1 poziomu na kanał, tyle samo co między dwoma przebiegami starego kodu (0,01–1,1), i obejrzane obok siebie. `frame_capture_tests --stress` (z efektami i bez) i `pipeline_cache_tests` (119 sprawdzeń; po rozgrzewce żaden potok nie powstaje w trakcie gry) bez zmian. Pełny `build.bat test`: 17 zestawów, cofanie i tryb agenta zielone; krok „przykłady z dokumentacji" zawiódł na `NETSDK1004` (znany wyścig NuGet z sekcji 6) i przeszedł uruchomiony ponownie sam. Test zależności pakietów przechodzi z pustą listą wyjątków. Edytor obejrzany w trybie agenta na kopii projektu z efektami: [widok sceny](architecture-audit/etap5-czastki-scena.png), [świat klienta w trybie Play](architecture-audit/etap5-czastki-play.png), okno VFX Graph z podglądem efektu (osobny renderer; licznik „64 particles, 1 lights").

## 4. Etap 6: edytor

Zrobione: **blokada regresji stylu**. `tests/editor_style_tests.cpp` liczy w kodzie edytora (`editor/`, `packages/*/editor/`) kolory wpisane jako `IM_COL32(...)` i surowe `ImGui::Button` / `SmallButton`. Stan na dziś jest w `tests/editor_style_baseline.txt`; plik, który ma więcej niż jego wiersz (albo nowy plik z jakimkolwiek), psuje build. Liczby mogą tylko maleć (`editor_style_tests <katalog> --update` po migracji pliku). Wspólne widgety (`Timeline`, `CurveEditor`, `ui::color(Role)`, `LevelMeter`, `Fader`) powstały w etapie 2 i używa ich edytor dźwięku.

### 4.1 Przyciski i pierwsze kolory z motywu (dokończenie)

**Przyciski.** Surowe `ImGui::Button` / `ImGui::SmallButton` w kodzie edytora i pakietów zostały zamienione na widżety edytora: 374 z 391 wywołań w 58 plikach.

| Było | Jest | Ile |
|---|---|---:|
| `ImGui::Button(etykieta)` | `ui::button(etykieta)` | 181 |
| `ImGui::Button(etykieta, ImVec2(szerokość, 0))` | `ui::button(etykieta, ui::Icon::None, nullptr, false, szerokość)` (pełna szerokość: `-1`) | 62 |
| `ImGui::SmallButton(etykieta)` | `ui::smallButton(etykieta)`: nowy widżet, przycisk wysokości wiersza tekstu wyrównany do linii bazowej | 131 |

Zostało 17 (blokada stylu: `tests/editor_style_baseline.txt`): 3 w samych widżetach (`EditorUi.cpp`), 1 w `Widgets.h`, 5 niewidocznych przycisków o własnym rozmiarze pod rysowanymi ręcznie kafelkami (`##box`, ikony Modelera), 2 wysokie przyciski („Capture a frame", „Record"), „+ Add block" na płótnie VFX i 6 kwadratowych „x" w UI Builderze, które powinny stać się `ui::iconButton` z ikoną (zmiana wyglądu, do obejrzenia osobno).

**Kolory.** Blokada stylu liczy teraz 569 kolorów `IM_COL32` (było 587) w 41 plikach (było 77). Zmigrowane pliki: `GameView.cpp`, `AssetPicker.cpp`, `ProjectMaps.cpp`, `VersionControlModule.cpp`, a w `BuildAndRun.cpp` kolory tekstu podawane jako `ImVec4` (blokada ich nie liczy, ale miały ten sam problem). Doszły trzy role na to, co rysuje się na obrazie gry, który jest ciemny niezależnie od motywu: `PictureBack` (pasy wokół obrazu), `PictureText`, `PictureTextDim`. Linie historii Git biorą kolory z `ui::seriesColor`.

Skutek widoczny na zrzutach: w jasnym motywie ostrzeżenia w oknie Version control i Build Settings były żółte na białym i nieczytelne; teraz biorą `Role::Warn`, które motyw przyciemnia. Zrzuty przed i po, oba motywy: [jasny przed](architecture-audit/etap6a-przed-jasny.png), [jasny po](architecture-audit/etap6a-po-jasny.png), [ciemny przed](architecture-audit/etap6a-przed-ciemny.png), [ciemny po](architecture-audit/etap6a-po-ciemny.png). Przyciski wyglądają tak samo jak przed zmianą (ten sam rozmiar i położenie); sprawdzone w działającym edytorze przez tryb agenta: drzewo UI widzi je jako przyciski z etykietami, kliknięcia działają („Project Settings…" otwiera okno, „all" / „none" i „Refresh" w Version control).

### 4.2 Kolory z motywu (dokończenie)

**Stan.** Blokada stylu liczy 5 kolorów `IM_COL32` w 5 plikach (było 569 w 41) i wszystkie pięć to dane, nie kolory motywu:

| Plik | Co to jest |
|---|---|
| `editor/src/EditorViewport.cpp` | barwa światła (ikona światła powierzchniowego w widoku sceny) |
| `packages/me.modeler/editor/ModelerScene.cpp` | kolor materiału ściany pod kursorem |
| `packages/me.modeler/editor/ModelerPanels.cpp` | próbka koloru materiału prototypowego |
| `packages/me.terrain/editor/TerrainInspector.cpp` | podgląd maski pędzla (odcień szarości z wartości maski) |
| `packages/me.vfx/editor/VfxGraphWidgets.cpp` | kolory kluczy gradientu efektu |

Poza tym, czego blokada nie liczy: ok. 140 kolorów tekstu wpisanych jako `ImVec4(...)` w `TextColored` / `PushStyleColor` (błędy, ostrzeżenia, stany „działa") bierze teraz `Role::Bad` / `Warn` / `Good` / `Info`. W kodzie edytora nie ma już `ImVec4` z wpisaną barwą poza samą paletą (`Colors.cpp`), definicjami motywów w `EditorUi.cpp` i przezroczystym `ImVec4(0, 0, 0, 0)`. Zmiana dotknęła 64 plików w trzech commitach (rdzeń edytora; grafy i animacja; pozostałe pakiety), każdy po pełnym `build.bat test`.

**Paleta (`me/editor/Colors.h`).** 387 różnych wartości nie dało się sprowadzić do samych ról, więc paleta ma cztery warstwy; komentarz na górze nagłówka mówi, której użyć:

| Czego dotyczy | Wywołanie | Jak reaguje na motyw |
|---|---|---|
| znaczenie wspólne wielu oknom | `ui::color(Role)`; nowe role: `Info`, `Highlight` (zaznaczony klucz, ramka węzła, ciągnięte połączenie), `Canvas`, `Paper` (tło kodu), `NodeBack`, `NodePart`, `NodePartHead`, `Outline`, `Shadow`, `Shade` (obszar poza zakresem), `OnFill`, `OnSignal` | liczone z tła, tekstu i akcentu motywu; sygnały ciemnieją w jasnych motywach |
| rodzina rozróżniana kolorem z nazwą (typ zasobu, rodzaj encji, kategoria węzła, stan agenta) | `ui::Hue` (18 odcieni) przez `ui::hueColor` (linie, ikony, tekst na tle motywu) albo `ui::hueFill` (wypełnienie pod tekst `Role::OnFill`: nagłówek węzła, stan w Animatorze, baner) | `hueColor` ciemnieje i nasyca się w jasnych motywach; `hueFill` jest stonowany w obu |
| to, co leży na obrazie gry (gizma w widoku sceny, szkielet w podglądzie, kolidery, pędzel terenu) | `ui::overlayColor(Hue)`, `ui::overlaySeriesColor(n)`, role `PictureMark`, `PictureShade`, `Stage` / `StageDeep` (tło-atrapa gry w UI Builderze), `Checker` / `CheckerAlt` (szachownica pod przezroczystym kolorem) | celowo nie reaguje: obraz gry nie zależy od motywu edytora |
| typ danych portu grafu, token kodu | `ui::portColor(Port)`, `ui::syntaxColor(Syntax)` | porty ciemnieją w jasnych motywach; składnia ma osobną tabelę dla jasnych |

`ui::assetColor(typ)` zostało i zwraca `hueColor` odcienia przypisanego typowi zasobu, więc ikony w oknie Project, w polach zasobów i chipy w Inspektorze zmieniają się razem.

**Co zmieniło wygląd w ciemnym motywie** (reszta jest w granicach kilku jednostek RGB; świadome ujednolicenia, nie pomyłki):

- Okno Animation i okno Action: głowica czasu jest czerwona (`Role::Playhead`), zakres pętli pomarańczowy (`Role::Loop`), ramka zaznaczania w kolorze akcentu, linijka ma tło nagłówka tabeli. Tak wygląda wspólna oś czasu edytora dźwięku (`Timeline.cpp`); wcześniej oba okna miały własne barwy (bursztynowa głowica, niebieska pętla).
- Tekst drugorzędny rysowany ręcznie (etykiety opcji węzłów, podpisy linijek, podpowiedzi na płótnach) bierze `Role::TextDim`, czyli kolor `TextDisabled` motywu: jest o ton ciemniejszy niż dawne szarości 150–180.
- Barwy ikon typów zasobów i rodzajów encji są przyciągnięte do 18 odcieni (np. foldery są nieco bardziej nasycone); typy dotąd rozróżniane tylko odcieniem tej samej barwy mogą mieć teraz tę samą.
- Edytor krzywych w VFX: krzywa w kolorze akcentu, klucze w `Role::Handle`, jak `CurveEditor` edytora dźwięku.
- Okno Action: zdarzenia serwera zostały czerwone, klienta niebieskie (tak mówi podpis w oknie).
- `ContentBrowser.cpp` miał tabelę 25 kolorów kafelków, których nic nie rysowało (kafelki biorą `ui::assetColor`): usunięta.

**Co zmienia jasny motyw.** Przed zmianą płótna grafów, edytor kodu, osie czasu, podglądy krzywych i karty podglądu były ciemne w każdym motywie, a część tekstu rysowanego kolorem motywu (ciemnym) lądowała na ciemnym tle („Main Preview" w Shader Graph). Teraz płótno, węzły, siatka, linijki i tło kodu idą za motywem; nagłówki węzłów zostają barwne z jasnym tytułem, a obraz gry i to, co na nim leży, zostaje bez zmian.

Zrzuty (edytor w tle na kopii projektu MultiShowcase, 1920 × 1080; „przed" to commit `d8373d5`):

| Okno | Ciemny przed | Ciemny po | Jasny przed | Jasny po |
|---|---|---|---|---|
| Edytor: Hierarchy, Scene, Project, Inspector | [przed](architecture-audit/etap6b-edytor-przed-ciemny.png) | [po](architecture-audit/etap6b-edytor-po-ciemny.png) | [przed](architecture-audit/etap6b-edytor-przed-jasny.png) | [po](architecture-audit/etap6b-edytor-po-jasny.png) |
| Shader Graph (`NodeCanvas`) | [przed](architecture-audit/etap6b-shadergraph-przed-ciemny.png) | [po](architecture-audit/etap6b-shadergraph-po-ciemny.png) | [przed](architecture-audit/etap6b-shadergraph-przed-jasny.png) | [po](architecture-audit/etap6b-shadergraph-po-jasny.png) |
| VFX Graph | [przed](architecture-audit/etap6b-vfx-przed-ciemny.png) | [po](architecture-audit/etap6b-vfx-po-ciemny.png) | [przed](architecture-audit/etap6b-vfx-przed-jasny.png) | [po](architecture-audit/etap6b-vfx-po-jasny.png) |
| Animation (na zrzutach „po" ścieżki są rozwinięte) | [przed](architecture-audit/etap6b-animacja-przed-ciemny.png) | [po](architecture-audit/etap6b-animacja-po-ciemny.png) | [przed](architecture-audit/etap6b-animacja-przed-jasny.png) | [po](architecture-audit/etap6b-animacja-po-jasny.png) |
| Edytor kodu | | [po](architecture-audit/etap6b-kod-po-ciemny.png) | | [po](architecture-audit/etap6b-kod-po-jasny.png) |
| UI Builder | | [po](architecture-audit/etap6b-uibuilder-po-ciemny.png) | | [po](architecture-audit/etap6b-uibuilder-po-jasny.png) |
| Action | | [po](architecture-audit/etap6b-akcje-po-ciemny.png) | | [po](architecture-audit/etap6b-akcje-po-jasny.png) |

Dla edytora kodu, UI Buildera w jasnym motywie i okna Action nie ma zrzutu „przed" (skrypt zrzutów nie trafił wtedy w te okna); przed zmianą miały ciemne tło w obu motywach, jak płótna na zrzutach obok.

**Obejrzane w działającym edytorze w motywach Dark i Light:** główne okna (Hierarchy z ikonami rodzajów encji, widok sceny z ikonami świateł i kamer oraz koliderami, Project, Inspector z chipami, Console), edytor kodu z plikiem C#, Shader Graph, Terrain Graph, VFX Graph z podglądem, Animator, drzewo mieszania 2D w Inspektorze, Animation (dopesheet z kluczami i widok krzywych), Animation Preview, Retarget, Pose Library, Action, UI Builder, Profiler z nagraniem, Frame Debugger, Events, Maps, Input Actions, AI Assistants, Version control; w jasnym motywie także siatka Modelera w trybie krawędzi na scenie. Nakładki pakietów na scenie obejrzane na obiektach dodanych do sceny Hub w kopii projektu: siatka nawigacji po wypaleniu (wielokąty, kafle do przebudowania, połączenie `NavLink`, objętość `NavModifier`), objętości terenu (wzgórze, droga; zaznaczona w kolorze akcentu), powierzchnia wody, lokalna mgła i lokalna objętość renderingu, kolidery. **Nie obejrzane z danymi** (zbudowane i przetestowane, zmiana to te same wywołania `overlayColor` co w obejrzanych nakładkach): pierścień pędzla terenu, znaczniki agentów nawigacji w ruchu, tory pocisków i grupy interakcji w trybie Play; Interaction Debugger obejrzany pusty (wypełnia się w trybie Play).

**Pozostałe motywy.** Edytor, Shader Graph, VFX Graph, edytor kodu, Animation i UI Builder obejrzane także w motywach High Contrast, Graphite, Midnight i Classic: role liczone z tła, tekstu i akcentu dają w nich czytelne płótna i osie bez osobnych tabel. Jedna poprawka z tych oględzin: w High Contrast tło jest prawie czarne, więc krawędź „ciemniejsza od tła" (`Role::Outline`: ramki węzłów, obwódki kluczy) znikała; na takim tle `Outline` jest teraz jaśniejsza od tła, jak w jasnych motywach.

### 4.3 Usługi `EditorApp` (6d)

`EditorApp` trzymał stan całego edytora w jednej klasie (ponad 1000 linii nagłówka), a pliki `editor/src` czytały i zmieniały jego pola wprost. Stan wychodzi z niej usługa po usłudze: klasa w `editor/src/<Nazwa>Service.h` jest właścicielem pól i jedynym miejscem, które je zmienia, a reszta edytora woła jej metody. Usługa nie rysuje i nie zna `EditorApp`; tego, czego sama nie ma (otwarty projekt, dialogi, zdarzenia pakietów), dostaje przez mały zestaw funkcji ustawiany w konstruktorze `EditorApp` (`setHost`). Interfejs pakietów (`EditorContext`) się nie zmienił, więc `kPackageAbiVersion` został.

| Usługa | Co przejęła z `EditorApp` | Jak się jej używa |
|---|---|---|
| `SelectionService` | `selected_`, `selection_`, `selectionAnchor_`, `selectedAsset_`, `inspectAsset_` (ok. 250 użyć w 16 plikach) | `hasEntity()`, `isPrimary(e)`, `entity()`, `entities()`, `select(e)`, `selectAll(lista)`, `click(e, ctrl, shift, kolejność)`, `selectFile(ścieżka)`, `hasFile()`, `dropDead(świat)`, `sync(świat, play)` |
| `SceneService` | `EditScene` (model sceny), licznik autozapisu, akcję czekającą na odpowiedź w dialogu „Unsaved changes", kandydata do odzyskania; funkcje `newScene`, `openScene`, `reloadScene`, `saveScene`, `runOrAskToSave`, `autosave`, `writeRecoveryCopy`, `checkRecovery` | `scenes_.newScene()`, `open(plik)`, `reload()`, `save()`, `runOrAskToSave(akcja)`, `continueAfterSave()`, `restoreRecovery()`; o dialog prosi przez `Host::ask(Prompt)`, o zdarzeniach mówi przez `Host::opened` / `saved` |
| `PlayService` | sesję Play (`session_`, ok. 240 użyć w 24 plikach), `playSettings_`, pauzę, krok i skalę czasu, numer oglądanego świata i instancji mapy serwera; funkcje `playWorld`, `playClient`, `playWorldName`, `playWorldCount`, `viewedInstance` | `play_.running()`, `session()`, `settings()`, `start(moduł, pakiety)`, `stop()`, `advance(dt)`, `paused()` / `togglePause()` / `stepOnce()` / `setTimeScale()`, `world(i)`, `client(i)`, `viewed()` / `view(i)` / `viewInstance(id)`, `viewedWorld()`, `viewedClient()` |
| `BuildService` | trzy pary „wątek + stan atomowy" (skrypty C#, gra, natywne pakiety) jako `BuildJob`; komunikaty i liczbę błędów buildu skryptów, to, co czeka na build (wywołania narzędzi, Play, build gry), opcje okna Build Settings, listę uruchomionych gier z plikami automatyzacji klientów | `build_.startScripts(projekt)`, `build_.scripts.job.running()`, `build_.game.job.start(praca)`, `job.takeResult()` raz na klatkę, `build_.scripts.messages()`, `scripts.notify(ok)` / `game.notify(ok)`, `addRunning(gra)`, `stopRunning()`, `reapExited(...)`, `clientEndpoints()` |
| `AgentService` | stan trybu agenta: częstości klatek tła i limit bez fokusu, oczekiwanie ogranicznika klatek z budzeniem przez wywołanie narzędzia, listę rzeczy, których nie otwarto (dialogi, przeglądarka), `UiRecorder`, kolejki `editor_screenshot` / `editor_wait` / `editor_ui_action`, wirtualną mysz | `agent_.configure(...)`, `framesWanted()`, `frameStarted()` / `waitForWork(ms)` / `wake()`, `blocked(co)` / `takeBlocked()`, `resolveShotWindows()`, `finishShots(okno, tło, encodePng)`, `actionRunning()`, pola `muted`, `activeFps`, `idleFps`, `recorder`, `shots`, `waits`, `actions` |

Dwie decyzje, które warto znać:

- **Zaznaczenie ma jedną definicję.** Warunki w rodzaju `selected_ != kInvalidEntity && !inspectAsset_` były powtórzone w kilkudziesięciu miejscach z drobnymi różnicami; teraz to `hasEntity()` / `isPrimary(e)` / `entity()`. Usługa nie zna sceny: o martwych encjach mówi jej właściciel (`dropDead` po cofnięciu, przebudowie skryptów i końcu Play; `sync` raz na klatkę).
- **`edit_` zostało jako odwołanie do modelu sceny** (`EditScene& edit_ = scenes_.scene()`). `EditScene` był już osobną klasą z własnym interfejsem (świat, encje, kroki cofania), używaną w 17 plikach ok. 350 razy; usługa przejęła to, co było rozsmarowane po `EditorApp`: operacje na pliku i kopię awaryjną.

- **`PlayService` trzyma sesję, nie cały tryb Play.** `EditorApp::startPlay` / `stopPlay` nadal składają to, co wokół sesji należy do innych części edytora: zapis prefabu i krok cofania przed startem, ustawienia serwera i klienta z projektu, rozgrzewkę shaderów widoku gry z zapisem potoków i prefabów utworzonych z kodu, wejście widoku gry, wykresy sieci, zdarzenia pakietów. Kod gry, który rzuci wyjątek, zatrzymuje tryb Play przez `Guard` podany usłudze (`EditorApp::guard`). Warunek „trwa Play" to wszędzie `play_.running()`.

- **`BuildJob` zastąpił ręczne `0 idle, 1 running, 2 ok, 3 failed`.** Każdy z trzech buildów miał własny `std::thread`, własny `std::atomic<int>` i własną kopię sekwencji „dołącz stary wątek, ustaw 1, uruchom, na końcu ustaw 2 albo 3, w `update()` sprawdź 2 / 3, wyzeruj, dołącz". Teraz to `job.start(praca)` (praca zwraca, czy się udało) i `job.takeResult()`; `wait()` przy zamykaniu edytora, `discard()` przy zamykaniu projektu. Co wchodzi w build gry i pakietów oraz co po nim następuje (wczytanie nowych skryptów, start gry), zostało w `EditorApp`: te funkcje czytają pół edytora.

- **`AgentService` ma stan i to, co nie potrzebuje reszty edytora.** Narzędzia agenta (`AgentTools.cpp`, `AgentInput.cpp`) i plan klatki (`AgentMode.cpp`) czytają cały edytor (scenę, Play, buildy, okna), więc zostały metodami `EditorApp`; usługa przejęła ich stan, synchronizację wątków (mutex i zmienna warunkowa były polami struktury w `EditorApp`) oraz odczyt klatki dla `editor_screenshot`.

**Panele jako klasy.** Panel to klasa pochodna `Panel` (`editor/src/PanelContext.h`) z własnym stanem i jedną metodą `draw()`, która rysuje całe okno. Zamiast `EditorApp` dostaje `PanelContext`: odwołania do pięciu usług oraz to, o co panel prosi edytor i czego żadna usługa nie ma (dziś trzy rzeczy: otwarty projekt, otwarcie pliku w edytorze kodu, flaga „okno otwarte"). Przeniesione są trzy panele, które mają własny stan i mało wspólnego z resztą:

| Panel | Co zabrał z `EditorApp` | Czego potrzebuje z `PanelContext` |
|---|---|---|
| `ConsolePanel` | filtr poziomu, auto-przewijanie | otwarty projekt, `openScript` (dwuklik w błąd kompilacji) |
| `NetworkPanel` | historię kB/s (120 próbek), liczniki, instancję, z której pochodzą; `sampleStats` to teraz `sample(dt)`, zerowanie przy starcie Play to `reset()` | `PlayService` |
| `PrefsPanel` (dawne `PrefsWindow.cpp`) | dziewięć pól `prefs…_`, własny `SnapshotUndo` (był tworzony w `EditorUndo.cpp`), przywracanie wartości przy cofaniu | otwarty projekt, flaga okna |

Sprawdzone w działającym edytorze: Console (filtr poziomu 14 → 2 wiersze, dwuklik w błąd `QaBroken.cs(3,13)` otwiera plik w edytorze kodu, Clear), Network (pusty poza Play, w Play wykresy i tabela klientów), Prefs (dodanie wartości zapisuje plik, Ctrl+Z / Ctrl+Y, drugi plik ma własną historię, krzyżyk zamyka okno).

**Co z 6d zostało.** `EditorApp.h` ma 1016 linii (było 1136) i nadal deklaruje pozostałe panele (`drawHierarchy`, `drawInspector`, `drawContentBrowser`, widok sceny, widok gry, Events, Input Actions, Play settings, Build settings, Project settings, Package Manager, Maps, Instances) razem z ich stanem. Każdy z nich sięga po więcej niż trzy przeniesione: Hierarchy i Inspector po scenę, prefab, C# edytora i okna modalne; widoki po renderer i kamerę; okna ustawień po `settings_` i ich stosy cofania. Kolejność, która nie wymaga dokładania do `PanelContext` połowy `EditorApp` naraz: Events i Input Actions (własny stan, potrzebują `PlayService` i ustawień projektu), okna ustawień (każde ze swoim stosem cofania, jak `PrefsPanel`), na końcu Hierarchy, Inspector, Project i widoki, razem z wydzieleniem tego, po co dziś sięgają (prefab w Inspektorze, operacje na plikach projektu).

Sprawdzenie każdej usługi: pełny `build.bat test` przed commitem (16 zestawów C++, 41 testów C#, cofanie w oknach, tryb agenta, przykłady z dokumentacji) i scenariusze w działającym edytorze przez tryb agenta. Zaznaczenie: klik w Hierarchii, Ctrl+A, Ctrl+D, Delete, Ctrl+Z, plik w oknie Project i powrót do encji. Scena: Ctrl+N przy niezapisanych zmianach (Cancel, Don't save), Ctrl+S bez pliku („Save scene as"), otwarcie, zapis, cofnięcie po zapisie. Play: start z dwoma klientami, upływ czasu, pauza (czas stoi), krok (dokładnie 1/60 s), skala czasu, przełączenie Hierarchii na świat serwera i z powrotem na klienta, F6, stop (scena wraca bez zmian). Buildy: build skryptów udany, z błędem kompilacji (komunikat wraca do narzędzia, `lastBuildFailed`) i po poprawce; `play_start` przy nieaktualnych skryptach (Play rusza po buildzie); `game_build` z uruchomieniem w tle (serwer i dwóch klientów), `build_client_status`, `game_log`, błąd dla nieistniejącego klienta, `game_stop`. Agent: test trybu agenta z `build.bat test` (limit klatek w tle, zrzuty, drzewo UI, akcje UI, blokada okien systemowych) i te same narzędzia używane do wszystkich scenariuszy powyżej.

### 4.4 Okno Action na wspólnej osi czasu (6b) i `AssetDocument` (6c)

`packages/me.actions/editor/ActionWindow.cpp` miało własną oś czasu: suwak „Zoom", linijkę rysowaną ręcznie, przesuwanie zakresów o ruch myszy z klatki na klatkę i przewijanie paskiem okna podrzędnego. Teraz oś to `TimelineView` (`me/editor/Timeline.h`), ta sama co w Audio Designerze.

Skróty i scenariusze spisane **przed** zmianą (stare okno, przejście przez tryb agenta) i wynik **po** niej:

| Scenariusz | Przed | Po |
|---|---|---|
| Klik w linijkę | playhead w to miejsce | bez zmian (z przyciąganiem do siatki 0,05 s; Shift: dokładnie) |
| Przeciąganie po linijce | **przesuwało całe okno** (linijka była pustym miejscem okna, nie widżetem), playhead stał | przesuwa playhead |
| Przeciąganie środka zakresu | przesuwa zakres o ruch myszy | przesuwa; z „Snap" przyciąga do siatki, do końców innych zakresów, zdarzeń i playheada; Shift: swobodnie |
| Przeciąganie końca zakresu | zmienia początek / koniec | bez zmian (z przyciąganiem jak wyżej) |
| Prawy klik w zakres | usuwa zakres | bez zmian |
| Dwuklik w pusty wiersz | nowy zakres 0,1 s w tym miejscu | bez zmian (początek na siatce) |
| Dwuklik w wiersz zdarzeń | nowe zdarzenie, zaznaczone; pola nazwy i „Server" | bez zmian |
| Przeciąganie zdarzenia, „Remove event" | przesuwa / usuwa | bez zmian; **Delete** usuwa zaznaczone zdarzenie |
| „+ track", „x" przy ścieżce | dodaje / usuwa ścieżkę | bez zmian |
| Ctrl+Z / Ctrl+Y, Ctrl+S, „Save" | cofanie kroków okna, zapis | bez zmian (przez `AssetDocument`, niżej) |
| Play / Pause w menu | odtwarza od playheada | bez zmian; **spacja** robi to samo, **Home** wraca na początek |
| Powiększenie | suwak „Zoom" 0,25x–8x | **Ctrl + kółko** w miejscu kursora, **F** i przycisk „Fit" pokazują całą akcję |
| Przewijanie w czasie | pasek przewijania okna podrzędnego | środkowy przycisk myszy, Shift + kółko, pasek osi pod wierszami |

Zmiany, które widać: suwak „Zoom" zniknął (zastąpiły go „Snap" i „Fit"), wiersze i znaczniki biorą kolory z motywu (w jasnym motywie ścieżki były czarne z żółtym playheadem na białym tle), za końcem akcji tło jest przygaszone. Zrzuty: [ciemny przed](architecture-audit/etap6b-action-przed-ciemny.png), [ciemny po](architecture-audit/etap6b-action-po-ciemny.png), [jasny przed](architecture-audit/etap6b-action-przed-jasny.png), [jasny po](architecture-audit/etap6b-action-po-jasny.png).

**`AssetDocument`.** Okno miało własny stos cofania (`SnapshotUndo`), własny znacznik zapisanej wersji i własne Ctrl+S, a przy otwieraniu innego pliku **po cichu zapisywało** bieżący. Teraz dokument jest `AssetDocument` jak w Animatorze i Audio Designerze: gwiazdka w tytule okna, Ctrl+S i cofanie przez wspólną usługę, a przed utratą zmian pytanie Save / Don't save / Cancel. Plik zapisany przez narzędzie (`action_edit`) jest wczytywany ponownie tylko wtedy, gdy okno nie ma niezapisanych zmian (wcześniej okno nadpisywało zapis narzędzia swoim stanem). Przy okazji poprawka: plik źródłowy jest zamykany, zanim importer zacznie go czytać.

### 4.5 Oś czasu okna Animation (6b)

`AnimationWindow` trzymało własną oś (`pxPerSecond_`, `scroll_`), obsługiwało powiększanie i przewijanie obok wierszy i rysowało linijkę ręcznie. Oś to teraz `TimelineView`; `timeToX` / `xToTime` okna wołają `axis_.x()` / `axis_.time()`, więc klucze, zdarzenia, znaczniki, zaznaczanie ramką i widok krzywych liczą położenie z tej samej osi co przedtem. `TimelineView` dostał `frameRate`: linijka i siatka liczą wtedy klatki (przełącznik „The ruler in frames" okna). Czas 0 leży 12 px na prawo od nazw, żeby klucze na początku klipu były całe (stara oś zaczynała od -0,1 s z tego samego powodu).

| Scenariusz | Przed | Po |
|---|---|---|
| Klik i przeciąganie po linijce | playhead, z przyciąganiem do klatek | bez zmian |
| Home, End, `,` / `.`, spacja | początek, koniec, klatka w tył / w przód, odtwarzanie | bez zmian |
| Ctrl + kółko nad kluczami | powiększenie x1,15 na ząbek, w miejscu kursora | x1,2 na ząbek (jak każda oś), w miejscu kursora |
| Samo kółko nad linijką | powiększało | **nic** (powiększa tylko Ctrl + kółko) |
| Shift + kółko | nic | **przewija w czasie** |
| Środkowy przycisk | przewija | bez zmian |
| F | dopasowywało tylko wartości w widoku krzywych | dopasowuje też czas: cały klip w oknie; tak samo po otwarciu klipu (wcześniej stałe 160 px/s) |
| Przeciąganie zdarzenia i znacznika | przesuwa, do klatek | bez zmian |
| Przeciąganie klucza, zaznaczenie ramką i przeciąganie grupy, Alt + przeciąganie (skalowanie), K, Delete, Ctrl+Z | działają | bez zmian |
| Linijka w klatkach, widok krzywych (Tab) | działają | bez zmian (linijka rysowana przez `TimelineView`) |

Przy okazji wyszedł błąd sprzed tej tury: **pasek narzędzi okna Animation był niewidoczny** poza listą klipów. Lista jest zwykłym `ImGui::BeginCombo`, więc pierwszy `ui::toolbarButton` po niej zaczynał nową linię, a pasek ma wysokość jednej: New Clip, Save Copy, Tools, przyciski odtwarzania, pole czasu, Record, Key, Dopesheet / Curves i przełączniki przyciągania oraz klatek były obcięte. Poprawka to jedno `ui::toolbarNextItem()` przed listą. Widać to na zrzutach: [ciemny przed](architecture-audit/etap6b-animation-przed-ciemny.png), [ciemny po](architecture-audit/etap6b-animation-po-ciemny.png), [jasny przed](architecture-audit/etap6b-animation-przed-jasny.png), [jasny po](architecture-audit/etap6b-animation-po-jasny.png), [linijka w klatkach](architecture-audit/etap6b-animation-po-klatki.png).

Zrzuty tej sekcji powstały przed scaleniem z kolorami z motywu (4.2): wiersze, klucze i krzywe są na nich jeszcze ciemne w jasnym motywie; dziś biorą kolory z motywu jak linijka, pasek pętli i playhead.

### 4.6 `AssetDocument` w Shader Graph, Terrain Graph, VFX Graph i UI Builderze (6c)

Trzy edytory grafów miały trzy kopie tego samego kodu: `SnapshotUndo`, licznik `revision_` z `savedRevision_` jako znacznik „niezapisane", własne Ctrl+S i własne okno „Save the changes to …?" przy zamykaniu. UI Builder miał czwartą odmianę: flagę `dirty_` i cichy zapis przy otwieraniu innego pliku. Wszystkie cztery używają teraz `AssetDocument`, jak okno Action (4.4), Animator i Audio Designer:

| Co | Przed | Po |
|---|---|---|
| Znacznik niezapisanych zmian | `revision_ != savedRevision_` (grafy), `dirty_` (UI Builder); cofnięcie do stanu zapisanego zostawiało gwiazdkę | `document_.dirty()`: gwiazdka znika także po cofnięciu do stanu zapisanego |
| Ctrl+S | płótno (`NodeCanvas::requestSave`), własny kod płótna VFX, własny kod UI Buildera: tylko gdy fokus miało płótno | `AssetDocument::handleShortcuts`: w całym oknie edytora, gdy nie jest wpisywany tekst |
| Zamknięcie okna grafu z niezapisanymi zmianami | własne okno modalne w każdym edytorze | `document_.guard` / `drawGuard`: to samo pytanie Save / Don't save / Cancel co w pozostałych edytorach zasobów |
| Otwarcie innego pliku w UI Builderze z niezapisanymi zmianami | bieżący plik był zapisywany bez pytania | pytanie Save / Don't save / Cancel |
| Zapis | `save()` z kopią: zatwierdź krok cofania, zapisz, zapamiętaj wersję | `save()` woła `document_.save()`, a `write()` zawiera to, co edytor robi po zapisie (import shadera lub efektu, odświeżenie terenu, przeładowanie widoków UI) |

Licznik `revision_` w edytorach grafów został: mówi, z jakiej wersji grafu jest skompilowany podgląd, i nie ma już nic wspólnego z zapisem. `NodeCanvasHost::requestSave` w Shader Graph i Terrain Graph jest pusty (skrót należy do dokumentu), a z interfejsu płótna nie zniknął, żeby nie zmieniać nagłówka, z którego korzystają pakiety.

Przejście w działającym edytorze (tryb agenta), w każdym z czterech okien: edycja (pole wyboru w ustawieniach grafu, typ szumu w węźle, „Arrange" i „Note" w VFX, „Clip children" / „Visible" elementu UI) włącza Undo, Ctrl+Z i Ctrl+Y przywracają i ponawiają wartość, Ctrl+S zmienia plik na dysku, zamknięcie tuż po zapisie nie pyta, zamknięcie (w UI Builderze: otwarcie innego pliku) z niezapisaną zmianą pokazuje Save / Don't save / Cancel, Cancel zostawia okno, Don't save zamyka je (otwiera drugi plik) i nie rusza pliku na dysku.

### 4.7 Po scaleniu gałęzi (kolory, cząstki, edytor)

Trzy prace z tej tury powstały równolegle na osobnych gałęziach od `d8373d5` i zostały połączone na `audyt-dokonczenie`: kolory z motywu (4.2) bezpośrednio na niej, cząstki (3.2) przez scalenie `4b5bf3f`, usługi i osie czasu (4.3–4.5) przez `81149bd`, `AssetDocument` w edytorach grafów (4.6) przez `f8811fd` (tam rozwiązane konflikty w `ActionWindow.cpp`, `AnimationWindow.cpp`, `EditorPanels.cpp`, `EditorViewport.cpp`, `Menus.cpp`, `ProjectSettingsWindow.cpp` i w blokadzie stylu) i scalenie obu. Przy łączeniu `kPackageAbiVersion` wzrosło do 14, bo `TimelineView` dostał pole `frameRate`, a widzą go biblioteki edytorowe pakietów.

Po scaleniu pełny `build.bat test` przeszedł, a okna Action i Animation, w których spotkały się kolory i nowa oś czasu, zostały obejrzane w edytorze zbudowanym ze scalonego kodu (dopasowanie widoku, ustawienie głowicy, zakresy, zdarzenia, znaczniki): [Action, ciemny](architecture-audit/etap6-scalenie-action-ciemny.png), [Action, jasny](architecture-audit/etap6-scalenie-action-jasny.png), [Animation, ciemny](architecture-audit/etap6-scalenie-animation-ciemny.png), [Animation, jasny](architecture-audit/etap6-scalenie-animation-jasny.png). Ciemny motyw na tych zrzutach to własny motyw użytkownika ustawiony w edytorze, nie wbudowany „Dark".

Reszta etapu 6 jest w sekcji 6.

## 5. Etap 7: ECS

Opis i pomiary: [ecs.md](ecs.md). W skrócie: indeks puli komponentów i tabela encji to teraz stronicowana tablica rzadka (bez haszowania), `registry.id<T>()` czyta tablicę zamiast mapy po `typeid`, wyszukiwanie po nazwie nie alokuje, C++ dostał `ComponentHandle<T>` i `World::view<A, B>()`.

### 5.1 Uchwyty zamiast `idOf` co klatkę (dokończenie)

Kod, który co klatkę albo co tick pytał rejestr o komponent po nazwie, rozwiązuje teraz uchwyty raz na rejestr.

- `ComponentRegistry::stamp()`: numer nadawany przy `finalize()`, inny dla każdego rejestru w procesie. Po `finalize()` identyfikatory się nie zmieniają, więc para (adres rejestru, numer) wystarcza, żeby wiedzieć, czy zapamiętane uchwyty są aktualne (nowy projekt albo przebudowane skrypty robią rejestr z innym numerem).
- `resolvedComponents<Set>(registry)`: zestaw uchwytów (`struct` z `ComponentHandle<T>`, tworzony z rejestru) rozwiązany raz na rejestr; wątek pamięta zestawy czterech ostatnich rejestrów. Dla funkcji wolnych i kodu bez obiektu, w którym można trzymać uchwyty; systemy trzymają identyfikatory jako pola od konstruktora (tak było już w `AnimationSystem`, `AudioSystem`, `NavigationSystem`, `MapInstance`, `ClientHost`).

| Plik | Co było co klatkę / tick |
|---|---|
| `me.render.universal/src/WorldView.cpp` | 20 wywołań: obiekty do rysowania, światła, mgła lokalna, objętości, kamera |
| `me.physics/src/JoltPhysicsWorld.cpp` | 8: synchronizacja świata fizyki przed krokiem i po nim |
| `me.ui/src/UiSystem.cpp`, `UiRender.cpp` | 5: dokumenty UI świata |
| `me.water` (`sampleWater`, `BuoyancySystem`, rozszerzenie renderera) | 6; `sampleWater` jest wołane dla każdego pływającego ciała co tick |
| `me.terrain` (`terrainsIn`, rozszerzenie renderera) | 4; `terrainsIn` stoi za każdym zapytaniem gry o teren |
| `me.vfx/render/VfxExtension.cpp` | 2 |
| `me.audio` (`AudioEmitterClock`), `me.animation` (`AttachmentIndex`), `me.navigation` (połączenia, modyfikatory) | 5 |

W kodzie runtime zostały 72 wywołania `idOf` (ze 114): w konstruktorach systemów, przy rejestracji komponentów i w kodzie wykonywanym na żądanie (eksporty dla C#, wczytywanie sceny), czyli nie co klatkę.

`World::view` zastąpiło ręczne łączenie pul w `BuoyancySystem` (trzy komponenty; siły encji nie zależą od siebie). W pozostałych miejscach pętle zostały: kolejność, w jakiej `collectDrawItems` i `collectLighting` oddają obiekty i światła, jest kolejnością rysowania i przydziału cieni, a `view` idzie po najmniejszej puli, więc mogłoby ją zmienić (testy obrazów).

Pomiary (Release, ta sama maszyna):

| Co | Przed | Po |
|---|---|---|
| `ecs_bench`: `get(id, encja)` losowo / `get<T>` / `alive` / `view` po dwóch komponentach | 5,92 / 8,04 / 1,54 / 2,73 ns | 5,81 / 8,23 / 1,62 / 2,82 ns (bez zmian: ten kod nie był ruszany) |
| `ecs_bench`: komponent po nazwie (`idOf`) | 11,7 ns na komponent | 0,21 ns na komponent z zestawu trzech uchwytów (`resolvedComponents`) |
| `realtime_bench`: bazowy tick serwera, 500 encji, 20 Hz / 60 Hz | 0,892 / 0,858 ms | 0,866 / 0,897 ms |
| `realtime_bench`: 2000 / 10 000 pocisków w locie, ms pocisków na tick | 0,230 / 1,136 | 0,228 / 1,159 (trzy przebiegi: 0,225–0,245 / 1,127–1,159) |

Wniosek: w skali całego ticka zysk jest poniżej szumu pomiaru (kilkanaście wyszukiwań po 12 ns na tick); zmiana usuwa wyszukiwanie po nazwie z gorących ścieżek i pojedyncze miejsce, gdzie rosło ono z liczbą encji (`sampleWater` na każde pływające ciało).

## 6. Czego nie zrobiono

Lista jest po to, żeby nikt nie zakładał, że plan z audytu jest wykonany w całości. Stan po drugiej turze (gałąź `audyt-dokonczenie`): etapy 4 i 7 są zamknięte poza punktami niżej, etap 5 ma podział klasy i cząstki w `me.vfx` (3.2), z etapu 6 zrobione są przyciski i kolory z motywu (4.1, 4.2). Trzecia tura (gałąź `audyt-etap6-edytor`) dołożyła z etapu 6 usługi `EditorApp` (4.3), okno Action na wspólnej osi czasu i `AssetDocument` (4.4), oś czasu okna Animation (4.5) oraz `AssetDocument` w edytorach grafów i w UI Builderze (4.6).

**Etap 4**

- **Format paczek w buildzie nie powstał** (budżety pamięci i preload mapy są: 2.2). Warunek z zadania brzmiał „bez zmiany formatów plików zasobów" i formatów rzeczywiście nie trzeba zmieniać, ale wszystkie czytniki (`readMesh`, `readTexture`, `readClips`, `readAudioEvent`, dekodery miniaudio, kształty Jolt…) biorą ścieżkę i same otwierają plik. Paczka wymaga, żeby czytały ze strumienia bajtów, czyli zmiany w każdym czytniku i w narzędziach buildu, a bez pomiaru czasu ładowania zbudowanej gry na docelowym dysku nie ma jak ocenić zysku. Projekt do wykonania osobno:
  1. `AssetSource` w core: `open(plik) → bajty` (zakres pamięci albo strumień). Domyślnie plik; w buildzie indeks `Content/assets.pak` (tablica: id + rozszerzenie → offset, rozmiar, opcjonalnie LZ4 per wpis), wpisy ułożone w kolejności ładowania mapy.
  2. `AssetManager::read` podaje loaderowi źródło zamiast ścieżki; loader ze ścieżką zostaje jako adapter (zasób poza paczką).
  3. `GameBuild` pisze paczkę na mapę (zestaw z `mapAssetReferences`, ten sam, którym `GameWarmup` robi preload) i paczkę wspólną.
  4. Czytniki przechodzą na strumień po kolei, od największych (siatki, tekstury, klipy). Banki dźwięku z [audio-engine.md](audio-engine.md) to ten sam mechanizm.
- Próbkowanie i pozowanie animacji działa równolegle tylko na kliencie (serwer nie pozuje); kafle atlasu świateł lokalnych w cullingu cieni zostały szeregowe (2.1).
- `ClientFrame` (2.3) nie obejmuje zdarzeń okna, wejścia ani sesji: zostały u właścicieli pętli, bo klient używa SDL i `GameSession`, a edytor ImGui i `PlaySession`. Widok sceny edytora buduje swoją listę obiektów sam (podświetlenia, znaczniki `ServerOnly`, ukryte encje).

**Etap 5**

- Warstwy `SceneRenderer` (3.1) są klasami połączonymi dziedziczeniem, nie niezależnymi obiektami: nie da się ich utworzyć ani przetestować osobno. Następny krok to zamiana dziedziczenia na pola (`gpu_`, `pipelines_`, `materials_`, `visibility_`), co wymaga zmiany kilkuset odwołań, także w `me.terrain` i `me.water`.
- **Shadery cząstek zostały w rendererze** (3.2): jądra `vfx.slang` i biblioteka `me_vfx.slang` kompilują się z shaderami `me.render.universal`, a wiązania 18 i 19 są w jego układzie zestawu klatki. Przeniesienie jąder do `packages/me.vfx/shaders` (`me_add_package_rendering(... SHADERS ...)`) jest mechaniczne, ale biblioteka musi zostać tam, gdzie jest: dołączają ją skompilowane efekty i `me_lighting.slang`. Nie zrobione: zadanie obejmowało kod C++ bez zmiany logiki, a jądra dzielą z biblioteką struktury buforów i stałe (`VfxPush`), więc rozdzielenie ich między dwa pakiety wymaga osobnej decyzji, gdzie leży ten kontrakt.
- **`TerrainRenderer` nadal jest zaprzyjaźniony z `SceneRenderer`**, a teren i woda z `PostProcess`; `me_add_package_rendering` dodaje im katalog `src/` renderera do ścieżek nagłówków. Publiczne funkcje dodane dla cząstek (3.2) wystarczają `me.vfx`, które nie włącza już żadnego prywatnego nagłówka renderera; teren i woda wymagają tego samego przejścia (ich pomocnicy z `PostProcess`: moduły shaderów, bufory parametrów klatki).
- Interfejs `RendererExtension` ma teraz dwie grupy punktów (geometria sceny i efekty) w jednej klasie; drugie rozszerzenie z własnymi efektami sprawdzi, czy podział jest trafny (scalanie rysowań przezroczystych kilku rozszerzeń jest napisane, ale używa go tylko `me.vfx`).

**Etap 6**

- **Kolory są z motywu (4.2); zostało pięć `IM_COL32`, wszystkie to dane.** Czego ta zmiana nie obejmuje:
  - Paleta odcieni (`ui::Hue`), portów i składni jest tabelą w `Colors.cpp` z wariantem dla jasnych motywów (flaga `light` motywu) i nie ma jej w pliku JSON motywu: własny motyw użytkownika zmienia tło, tekst, akcent i wszystko, co z nich liczone, ale nie przestawi np. koloru słów kluczowych. Dopisanie do `Theme` sekcji `palette` (odcienie, porty, składnia) z edycją w Ustawieniach to osobna praca: format pliku motywu, okno Wygląd, migracja zapisanych motywów.
  - W motywach Graphite, Midnight, High Contrast i Classic obejrzane było sześć głównych okien (4.2), nie każde. W High Contrast siatka płócien i pasy ścieżek (`Grid`, `Lane`) są ledwo widoczne na prawie czarnym tle: wspólne wzory dają tam za mały kontrast i motyw wysokiego kontrastu powinien dostać własne mnożniki.
  - Pierścień pędzla terenu, znaczniki agentów nawigacji w ruchu, tory pocisków i grupy interakcji nie były oglądane z danymi (4.2).
  - Kolory stref profilera liczone z nazwy (`ProfilerWindow.cpp`, HSV z własnym wariantem dla jasnego motywu) zostały, jak były: nie są wpisaną wartością, ale też nie idą przez `Colors.h`.
- **Przyciski: 17 z 391 zostało** (4.1): wymagają decyzji o wyglądzie (ikona zamiast litery, przycisk o własnej wysokości), nie mechanicznej zamiany.
- **Krzywe okna Animation nie są na wspólnym `CurveEditor` (6b, część).** Oś czasu okien Action i Animation jest wspólna (4.4, 4.5). Widok krzywych okna Animation ma styczne (clamped / auto / free / broken), wiele krzywych naraz, zaznaczanie ramką, przesuwanie i skalowanie grup kluczy, normalizację i własne powiększenie wartości; `ui::curveEditor` to łamana z punktów w jednym polu (automatyka dźwięku, krzywe VFX). Podmiana dziś odebrałaby funkcje, więc kolejność jest odwrotna: najpierw wspólny widżet dostaje styczne, wiele krzywych i zaznaczenie (z testem na edytorze dźwięku, który go już używa), potem okno Animation przechodzi na niego. Klawisze kluczy tego okna (K, Tab, `,` / `.`, End, Ctrl+C / V / D, Esc, Alt + przeciąganie) zostały bez zmian; z osi zniknęło jedno zachowanie: samo kółko nad linijką już nie powiększa (powiększa Ctrl + kółko, jak wszędzie).
- **Płótno VFX nie jest na `NodeCanvas` (6c, część).** `AssetDocument` mają już okno Action, trzy edytory grafów i UI Builder (4.4, 4.6), a Shader Graph i Terrain Graph rysują na `NodeCanvas` (`GraphEditor` i `TerrainGraphEditor` są `NodeCanvasHost`; po drugiej turze zapisano tu, że mają własne płótna, co nie było prawdą). Zostało płótno VFX (`VfxGraphCanvas.cpp`, ponad 1200 linii: konteksty, w nich bloki), które wymaga węzłów-kontenerów w `NodeCanvas`. Dziś `CanvasNode` to prostokąt z pinami, a host oddaje płaską listę węzłów i połączeń. VFX potrzebuje: węzła, który ma listę wierszy-bloków o zmiennej wysokości (blok ma własne piny wejściowe i widżety), przeciągania bloku między kontekstami i w obrębie kontekstu (kolejność), przycisku „+ Add block" w kontenerze, połączeń „przepływu" między kontekstami (góra–dół) obok połączeń danych (lewo–prawo) oraz zaznaczenia bloku niezależnie od węzła. To rozszerzenie interfejsu `NodeCanvasHost` (wiersze węzła, trafienie w wiersz, upuszczenie wiersza) i przepisanie ok. 1000 linii rysowania VFX na wywołania hosta; okno, w którym powstają efekty, zmieni przy tym wygląd i trafianie myszą, więc wymaga przejścia każdej operacji ręcznie (dodanie i przeniesienie bloku, połączenia danych i przepływu, kopiuj / wklej) w obu motywach.
- **Większość paneli `EditorApp` nie jest osobnymi klasami (6d, część).** Pięć usług jest (4.3): `SelectionService`, `SceneService`, `PlayService`, `BuildService`, `AgentService`; klasami z `PanelContext` są trzy panele: Console, Network, Prefs. `EditorApp.h` ma 1016 linii (było 1136) i deklaruje pozostałe panele z ich stanem. Kolejność dalszego przenoszenia i powód, dla którego Hierarchy, Inspector, Project i widoki są na końcu, opisuje 4.3. W `EditorApp` zostały też części trybu Play spoza sesji (wejście widoku gry, zapis rozgrzewki shaderów) i składanie buildu gry.

**Etap 7**

- Pola systemów trzymają surowe `ComponentId` rozwiązane w konstruktorze, nie typowane `ComponentHandle<T>` (bez wpływu na koszt). `collectDrawItems` i `collectLighting` łączą pule ręcznie, żeby zachować kolejność obiektów i świateł (5.1).
- Kolejność `forEachEntity` została taka jak przedtem (mapa), więc tabela encji ma dwa indeksy: mapę (kolejność, własność rekordów) i tablicę rzadką (wyszukiwanie).

**Ogólne**

- **Workflow CI (`.github/workflows/ci.yml`) nadal nigdy nie biegł na GitHubie** (wymaga wypchnięcia gałęzi). Przejrzany na sucho i poprawiony: `call build.bat test` (bez `call` wsad wywołujący inny wsad nie wraca do reszty kroku), limit czasu 240 min (zimny przebieg kompiluje też biblioteki zewnętrzne), wzorzec błędów łapie `FAILED:` Ninja i błędy `error C… / LNK…`, test urwany w połowie jest wykrywany po `[ RUN  ]` bez późniejszego `[  OK  ]`, serwer Linuksa budowany przez `bash ./build.sh`. Linux buduje w nim tylko serwer.
- **Kod drugiej tury nie był kompilowany na Linuksie ani przez Emscripten.** Na maszynie, na której powstał, dystrybucja WSL jest uszkodzona (brak dysku), a Emscriptena nie ma. Kod trzyma się standardu C++20 i tego, czego już używa reszta silnika, ale pierwszy przebieg CI (`linux-server`) jest pierwszym sprawdzeniem; najbardziej prawdopodobne miejsca na błędy GCC to szablony w `AssetManager.h`, `ComponentRegistry.h` (`resolvedComponents`) i nagłówki warstw renderera (te ostatnie nie wchodzą do serwera).
- Próba webowa (`build.bat web`, `packages/me.graphics.webgpu/web/CMakeLists.txt`) miała listę źródeł sprzed pierwszej tury audytu. Lista została poprawiona (pliki z podziału renderera, `JobSystem.cpp`, `AssetManager.cpp`, `WorldHost.cpp`, `RenderingAssets.cpp`, `VfxEffect.cpp` w nowym miejscu), a `JobSystem` w buildzie bez wątków wykonuje zadania przy zgłoszeniu. Nie zbudowano jej i nie uruchomiono.
- `render_tests --gpu` (poza `build.bat test`) ma dwa niepowodzenia, które są w logach co najmniej od 2026-11-16 i nie zmieniły się w tej turze: okluzja otoczenia przy styku (`lum(ao, contact) < lum(plain, contact) - 0.01`) i SSGI w zamkniętym pokoju (`ssgi_test.inl:182`). Do osobnego zbadania.
- Krok „przykłady z dokumentacji" (`TutorialSnippets`) w jednym z sześciu pełnych przebiegów tej tury zawiódł na przywracaniu pakietów NuGet projektu tymczasowego (`NETSDK1004`, próbki `me.interactions`) i przeszedł uruchomiony ponownie na tych samych plikach; w pozostałych przebiegach był zielony. Wygląda na wyścig z procesami `dotnet` pozostałymi po buildzie skryptów w edytorze, nie na błąd w kodzie.
- Wydajność serwera po przejściu `WorkerPool` na wspólną pulę zmierzono raz (Release, ta sama maszyna, drzewo commita `a0757dc` obok bieżącego): `navigation_bench --scene open1k --agents 1000,2000,5000 --threads 1,8 --ticks 600` daje np. 5000 agentów / 8 wątków 2,08 → 2,02 ms na tick, 1000 / 8 wątków 0,50 → 0,41 ms; `realtime_bench` mieści się w ±8 % we wszystkich sekcjach (np. 500 + 500 encji w grupach przy 60 Hz: 2,61 → 2,39 ms; 10 000 pocisków: 1,17 → 1,19 ms), a ruch sieciowy (B/s na klienta) jest identyczny. Regresji nie widać; pomiaru nie powtarzano na innej maszynie ani pod obciążeniem wielu instancji map.
