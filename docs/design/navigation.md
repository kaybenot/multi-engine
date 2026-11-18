# Nawigacja: navmesh i agenci (pakiet me.navigation)

Dokument projektowy pakietu `me.navigation`: navmesh (Recast/Detour) i agenci, którzy po nim chodzą, w
architekturze ECS silnika i przy otwartym świecie z tysiącami NPC w jednej instancji mapy. Opisuje stan
wyjściowy sprawdzony w kodzie, docelową architekturę, formaty plików, kolejność systemów, wątki,
determinizm, pamięć, API i etapy. Każdy etap to osobny commit („Nawigacja, etap N: …”), po którym
`build.bat test` przechodzi, a edytor i tryb gry działają.

Status etapów: sekcja [Postęp](#postęp). Pomiary: [navigation-benchmark.md](navigation-benchmark.md).

---

## 1. Stan wyjściowy (sprawdzony w kodzie)

| Obszar | Co jest | Gdzie |
|---|---|---|
| ECS | `World`: pule komponentów jako gęste tablice bajtów (`Pool::dense` + `data` + `index` jako `unordered_map`). `get/add` to wyszukanie w haszu; wskaźnik ważny do następnego `add/remove/destroy` tego typu. `forEachWith(c, f)` iteruje gęstą pulę, ale tylko w wersji `const`. `entitiesWith(c)` zwraca gęstą listę encji. | `core/include/me/world/World.h` |
| Dziennik zmian | `trackStructuralChanges/takeStructuralChanges` — jeden konsument: AOI w `MapInstance::syncInterest`. `take` czyści listę, więc drugi konsument „zjadłby” zmiany AOI. | `World.h`, `MapInstance.cpp` |
| Komponenty | Opis bajtów (`ComponentDesc`, pola z trybem replikacji). C# ma lustra (`[Component("MultiEngine.X")] partial struct`); `ManagedModule` sprawdza tylko zgodność rozmiaru z opisem z C++. `serverStatic` decyduje, czy serwer wczytuje encję `Static`. | `ComponentRegistry.h`, `ManagedModule.cpp` |
| Zdarzenia | `EventBus` świata: typy opisane jak komponenty, emisja odroczona, C# `[Handler]`; nazwy pól typów zdarzeń jak w C# (`"Trigger"`, `"Entity"`). | `EventBus.h`, `JoltPhysicsWorld.cpp` (TriggerEntered) |
| Pakiety | `Package` + `NetcodeHooks::onInstanceCreated/onInstanceDestroyed(MapInstance&)`, `onClientCreated`. Systemy natywne: `HostSystem::update(World&, dt)` dodawane przez `MapInstance::addSystem`, szukane `findSystem<T>()`. | `Package.h`, `NetcodeHooks.h`, `HostSystem.h` |
| Tick instancji | `physics.sync` → `SimulationCells` → `moveCharacters` (gracze z komend; NPC z `CharacterController.move`, tylko w obudzonych komórkach) → gameplay C# → **systemy pakietów** → zdarzenia → `physics.sync + step` → `endFrame` → replikacja. | `MapInstance::tick` |
| Równoległość | `ServerHost` tickuje instancje w prywatnej puli `Workers` (`instanceThreads`, 0 = rdzenie). Gdy tickuje jedna instancja, pula w ogóle nie powstaje (`threads = min(most, due.size())`). Jolt ma własny `JobSystemThreadPool` (proces, ukryty w `JoltPhysicsWorld.cpp`). Ogólnego „parallel for” w silniku nie ma. | `ServerHost.cpp`, `JoltPhysicsWorld.cpp` |
| Komórki symulacji | `SimulationCells`: `lod(p)` (Near/Far/Asleep), `shouldTick(p, e, tick)`, `woke()` + zdarzenie `CellWoke { cellX, cellZ, center, sleptSeconds }`. Uśpione NPC z `CharacterController` nie są przesuwane. | `SimulationCells.h` |
| Fizyka | `Collider` (Box/Sphere/Capsule/Mesh; Mesh = plik `Library/Imported/<id>.col`, 0 = `Model` encji), warstwy 0..31, teren jako `.hcol` (wysokości, wiersze z, krok `cellSize`, pozycja = `Transform.position`, bez obrotu i skali). Czytniki `.col`/`.hcol` są tylko w nagłówkach (`CollisionMesh.h`, `HeightFieldCollision.h`) — można ich użyć bez linkowania fizyki. `CharacterController`: `radius 0.4, height 1.8, maxSlope 0.87 rad, stepHeight 0.35`. `Physics.Raycast` w C#. | `me.physics` |
| Woda | `WaterSurface` (ocean = nieskończona płaszczyzna na wysokości `Transform`; jezioro/rzeka = prostopadłościan `size`, obrócony `Transform`), `sampleWater` w C++. | `me.water` |
| Mapy | `MapDefinition` (`id` assetu `.map` albo 0 dla map z samej sceny), `cells` = folder `<mapa>.cells` dla map streamingowych. `IInstanceHost::mapDefinition(map)` działa od chwili `onInstanceCreated`. `AssetDatabase` pomija foldery `*.cells`. Build gry (`copyContent`) kopiuje wszystkie pliki `Assets/` (poza modelami, teksturami, `.cs`, ...) na serwer i klienta; `.col`/`.hcol` z `Library/Imported`. | `Maps.h`, `MapCells.h`, `GameBuild.cpp`, `AssetDatabase.cpp` |
| Klient | `ClientHost::map()` (zmiana mapy = nowa nazwa), `CellStreamer` (pierścień Full z kolizjami), `onClientCreated`. | `ClientHost.h`, `CellStreamer.h` |
| Ekran → świat | `Input.MousePosition` / `Input.ViewSize` (C#, z `InputState`); edytor: pozycja myszy względem lewego górnego rogu obrazu Game view (z letterboxem proporcji), rozmiar = rozmiar celu renderowania (1 piksel na jednostkę UI). Klient gry: piksele okna × gęstość pikseli SDL, rozmiar w pikselach. `Camera.ScreenPointToRay(transform, point, viewSize, ...)` — pionowy FOV, `orthographicSize` = połowa wysokości, jak `cameraView()` renderera; renderer obcina FOV do [1°, 179°] i near do ≥ 0,001, metoda C# nie. | `Input.cs`, `GameView.cpp`, `runtime/client/main.cpp`, `Camera.cs`, `WorldView.cpp` |
| Narzędzia | Edytor: `EditorPackage` (okna, strony Project Settings, nakładka Scene view, `sceneTool`, inspektor, narzędzia MCP `registerTools`). Generator C# (`ProjectNamesGenerator`) robi `PhysicsLayers` z `ProjectSettings/Physics.json` (pliki dodawane w `Library/Engine.props`). | `EditorPackage.h`, `ProjectNamesGenerator.cs`, `EditorApp.cpp` |

### Założenia z opisu zadania, które kod zmienia

1. **Recast/Detour nie w `cmake/Dependencies.cmake`**: ten plik jest tylko dla buildów z grafiką
   (`ME_BUILD_GRAPHICS`). Serwer dedykowany (`build.sh release server`) potrzebuje Detoura, więc zależność
   jest w `cmake/DependenciesCore.cmake` (jak Jolt i ENet), jako statyczna biblioteka `me_recast`
   linkowana prywatnie do `me.navigation` (nie do core). Recast (bake) też jest w niej — kilkaset kB,
   a dzięki temu serwer może kiedyś przebudowywać kafle (TileCache potrzebuje części Recasta).
2. **Dane kafla Detoura nie mogą być współdzielone między obiektami `dtNavMesh`**: `dtNavMesh::addTile`
   zapisuje połączenia (`dtLink`, `dtPoly::firstLink`) i flagi w buforze kafla. Współdzielenie navmesha
   między instancjami mapy to więc **jeden `dtNavMesh` na (mapę, typ agenta) w procesie**, używany przez
   instancje tylko do odczytu, a zmiany per instancja idą dwiema drogami bez kopiowania wspólnych danych:
   * włączanie / wyłączanie obszarów (drzwi, most: `SetAreaEnabled`) — filtr zapytań instancji
     (`dtQueryFilter` z `DT_VIRTUAL_QUERYFILTER`) ze zbiorem wyłączonych polygonów; wspólny navmesh
     zostaje nietknięty;
   * przeszkody wycinające (`NavObstacle.carve`) — kopia przy zapisie: przy pierwszej takiej przeszkodzie
     instancja dostaje własny `dtNavMesh` zbudowany ze wspólnych, niezmiennych danych kafli z pliku (memcpy
     bloków + `addTile`) i własny `dtTileCache` nad wspólnymi skompresowanymi warstwami. Koszt pamięci:
     jeden navmesh na instancję z wycięciami. Drobniejsze współdzielenie wymagałoby zmian w Detourze
     (połączenia poza danymi kafla) — „Otwarte sprawy”.
3. **`dtPathCorridor` nie jest używany jako klasa**: alokuje własną tablicę ścieżki per agent. Korytarz
   jest własny (pozycja, cel, wskaźnik do bloku w puli ścieżek), a operacje korzystają z funkcji Detoura
   `dtMergeCorridorStartMoved / StartShortcut / dtMergeCorridorEndMoved` (plik `DetourPathCorridor.cpp`
   z katalogu DetourCrowd jest kompilowany; `dtCrowd` nie).
4. **Kolejność względem fizyki nie wymaga nowego API**: `HostSystem::update` działa po gameplayu, przed
   `physics.step`. NPC z `CharacterController` są przesuwane w `moveCharacters` na początku *następnego*
   ticku (z `move` zapisanego teraz). „Korekta po fizyce” jest więc pierwszą fazą `update` w kolejnym ticku:
   `Transform` jest wtedy już po kroku fizyki i po ruchu postaci. Agenci `Direct` w ogóle nie są w fizyce.
   Skutek: agent `CharacterController` reaguje na nowy cel o jeden tick później niż `Direct` (50 ms przy
   20 Hz) — taki sam jak dla każdego NPC sterowanego z C#.
5. **Równoległość wewnątrz instancji wymaga małego rozszerzenia me.netcode**: pula `ServerHost::Workers`
   staje się publiczną klasą `WorkerPool` (`me/replication/WorkerPool.h`) z zagnieżdżonym
   `parallelFor`: w trakcie ticku instancji wątki puli, które nie mają już instancji do ticku, pomagają w
   pracy `parallelFor` tickujących instancji. Wątek wywołujący też pracuje. Nowych wątków per instancja
   nie ma, a gdy wszystkie wątki tickują inne instancje, `parallelFor` robi się po prostu na wątku
   wywołującym (bez nadsubskrypcji). Pula powstaje też przy jednej instancji, gdy `instanceThreads ≠ 1`.
6. **Gather bez `World::get` w pętli**: `World` dostaje dwie małe funkcje: niestałe `forEachWith` (zapis do
   komponentów jednym przejściem po puli) i `denseData(c)` (wskaźnik na dane gęstej puli; element i = `data
   + i × stride`). System zapamiętuje per agent indeks encji w gęstej puli `Transform` / `NavDestination` /
   `NavAgentState` i sprawdza go w O(1) (`entitiesWith(c)[i] == e`); wyszukanie w haszu tylko gdy element
   się przesunął (usunięcie innej encji z puli zamienia z ostatnim).
7. **Navmesh nie trafia do `<mapa>.cells/nav/`**: mapy bez streamingu i mapy z samej sceny nie mają
   folderu komórek. Wszystkie mapy mają folder `<mapa>.navmesh/` obok pliku `.map` (mapa bez pliku: obok
   pierwszej sceny), a mapy streamingowe dzielą w nim kafle na pliki per komórka mapy. `AssetDatabase`
   pomija `*.navmesh` jak `*.cells` (jedna linia w core); build gry kopiuje folder sam (`copyContent`).

---

## 2. Docelowa architektura

```
 proces (serwer / klient / edytor)
 ├── NavMeshLibrary: wczytane navmeshe (mapa × typ agenta), shared_ptr, tylko do odczytu
 │     dtNavMesh + surowe dane kafli + (leniwie) skompresowane warstwy TileCache + graf HPA*
 └── MapInstance × N
       └── NavigationSystem (HostSystem)
             ├── NavMeshView per typ agenta: wspólny dtNavMesh albo prywatna kopia (wycięcia)
             ├── filtr instancji: maski i koszty obszarów, wyłączone polygony (SetAreaEnabled)
             ├── agenci (SoA, sloty posortowane po id encji) + pula ścieżek (bloki 256 polygonów)
             ├── kolejka żądań + sloty zapytań (dtNavMeshQuery każdy) z budżetem węzłów na tick
             ├── hasz przestrzenny (4 m) + podwójny bufor pozycji / prędkości (unikanie)
             └── zapytanie gameplayu (C#: SamplePosition, FindPath, ...) — wątek instancji
```

### 2.1 Pakiet

* `packages/me.navigation`: `package.json` (konteksty server, client, editor), biblioteka runtime
  `me.navigation` (C++), edytor `me.navigation.editor`, C# `MultiEngine.Navigation`, `Documentation~/pl|en`,
  `Samples~`, `locales/pl.json`, `tests/`.
* Zależności: `me.netcode` (wymagana: `MapInstance`, hooki, komórki), opcjonalne `me.physics`
  (komponent `Collider` i warstwy), `me.terrain` (`Terrain` → `.hcol`), `me.water` (obszar Water). Komponenty
  innych pakietów są znajdowane po nazwie w rejestrze (jak fizyka znajduje `Terrain` i `Model`), pliki
  `.col`/`.hcol` czytane nagłówkami me.physics — bez linkowania tych pakietów.
* Hooki: `onInstanceCreated` → `NavigationSystem` w instancji; `onClientCreated` → navmesh klienta (gdy
  włączony w ustawieniach).

### 2.2 Ustawienia projektu (Project Settings > Navigation, `ProjectSettings/Navigation.json`)

| Grupa | Ustawienia |
|---|---|
| Typy agentów | nazwa, promień, wysokość, `maxClimb`, `maxSlope`, pływanie (gdy me.water). Domyślny „Humanoid” = domyślny `CharacterController` (0,4 / 1,8 / 0,35 / 0,87 rad). Każdy typ ma osobny navmesh. Do 16 typów. |
| Obszary | do 32: nazwa, koszt (mnożnik długości), kolor (edytor). Wbudowane: 0 Walkable, 1 NotWalkable (nigdy w navmeshu), 2 Water, 3 Jump. |
| Bake | rozmiar woksela (XZ, Y), rozmiar kafla w wokselach (domyślnie 32 m: komórka 256 m = 8 × 8 kafli), minimalny region, błąd uproszczenia, detail mesh (odstęp próbek / błąd), filtr warstw fizyki (maska), auto-bake. |
| Runtime | węzły A* na tick (budżet), liczba slotów zapytań, przebudowy kafli na tick, próg wspólnego celu (K) i promień pola przepływu, odległość długiej ścieżki (graf HPA*, 200 m), „Navmesh na kliencie” (wył.). |

C#: generowane stałe `NavAgentTypes.Humanoid`, `NavAreas.Walkable` (jak `PhysicsLayers`).

Mapowanie obszarów na Detour: pole obszaru polygonu (6 bitów) = indeks obszaru + 1; 0 = `RC_NULL_AREA`
(NotWalkable — nie wchodzi do navmesha). Maska obszarów agenta i zapytań: bit i = obszar i.

### 2.3 Dane i formaty plików

```
Assets/Maps/Overworld.map
Assets/Maps/Overworld.navmesh/          (mapa bez .map: Assets/Scenes/Level.navmesh/ obok pierwszej sceny)
  navmesh.json                          wersja, ustawienia bake'u (hash), typy agentów, granice, kafle + hash wejścia
  Humanoid.navtiles                     mapa bez streamingu: wszystkie kafle typu agenta w jednym pliku
  Humanoid.navlayers                    skompresowane warstwy TileCache (przeszkody wycinające)
  Humanoid.navgraph                     graf HPA* (portale między kaflami, krawędzie z kosztami; "MEGP")
  Humanoid/3_-1.navtiles                mapa streamingowa: kafle jednej komórki mapy (np. 8 × 8 kafli)
  Humanoid/3_-1.navlayers
```

* `.navtiles`: `"MENAVT"` + wersja, liczba kafli, potem per kafel `(tx, tz, hash wejścia u64, rozmiar)` i
  bajty `dtCreateNavMeshData` (gotowe do `addTile`). Little endian. `.navlayers` analogicznie, bloki
  `dtTileCacheLayer` (kompresja: własny prosty kompresor, bez dodatkowych bibliotek).
* `navmesh.json`: `{"version":1, "settingsHash":..., "tileSize":32, "cellSize":0.2, "origin":[x,z],
  "agents":[{"name":"Humanoid","radius":0.4,...,"tiles":[[tx,tz,"hash"],...]}], "cellSize":256}`.
* Hash wejścia kafla: geometria w granicach kafla + margines (trójkąty po transformacji, obszary
  modyfikatorów, linki, woda) i ustawienia bake'u typu agenta. Bake przyrostowy przelicza tylko kafle,
  których hash się zmienił.
* Build gry: folder `.navmesh` jest w `Assets/`, więc `copyContent` kopiuje go na serwer i klienta. Klient
  bez „Navmesh na kliencie” go nie potrzebuje — build pomija go wtedy po stronie klienta (klient, który nie uruchamia serwera lokalnego).

### 2.4 Bake (edytor, w tle)

1. Zbieranie wejścia na wątku głównym (szybkie, tylko kopia danych): encje z `Collider` (nie trigger, warstwa
   w masce bake'u, bez ruchomego `RigidBody`, bez `CharacterController`), bryły `Box/Sphere/Capsule` jako
   siatki trójkątów, `Mesh` z `.col`; tereny z `.hcol`; `NavModifier` (bryła: obszar albo wycięcie);
   `NavLink`; `WaterSurface`. Edytowany świat = cała mapa (komórki wczytane jako jedna scena).
2. Wątek roboczy: siatka kafli z granic, hash wejścia per kafel, dla zmienionych kafli: rasteryzacja
   (`rcRasterizeTriangles`, obszar wg nachylenia), wypełnienie brył `Box/Sphere/Capsule` od spodu do wierzchu
   (`rcAddSpan`: grunt w środku budynku nie jest chodliwy), filtry, woda (spany pod powierzchnią → null, powierzchnia
   → Water), compact heightfield, erozja promieniem agenta, `NavModifier` (`rcMarkBoxArea` /
   `rcMarkCylinderArea` / wypukła bryła), regiony (watershed), kontury, polymesh, detail mesh,
   `dtCreateNavMeshData` (+ off-mesh z `NavLink`), warstwy TileCache (`rcBuildHeightfieldLayers` +
   `dtBuildTileCacheLayer`). Kafle liczone równolegle (`std::async` w edytorze — edytor nie ma puli
   serwera), postęp w oknie i pasku.
3. Graf HPA*: per kafel i spójna część kafla polygony na krawędziach połączonych z sąsiadem (portal = część ×
   bok), koszty przejść wewnątrz kafla (Dijkstra po polygonach kafla), krawędzie do portali sąsiadów; zapis
   `.navgraph`. Budowany z całego navmesha po kaflach (jeden wątek, 0,1–0,2 s dla 4 × 4 km).
4. Zapis plików, `navmesh.json` na końcu (atomowo: plik tymczasowy + rename).

Auto-bake: po zmianie sceny (debounce 1 s) przeliczane są kafle, których hash się zmienił.

### 2.5 Komponenty (POD, lustra w C#)

```cpp
struct NavAgent {              // konfiguracja (gameplay), tylko serwer (ServerOnly w replikacji: pola None)
    uint32_t agentType;        // NavAgentTypes.*
    float speed, acceleration, angularSpeed, stoppingDistance;
    uint32_t areaMask;         // bit i = obszar i
    uint32_t motion;           // Direct | CharacterController
    uint8_t avoidancePriority; // 0 = najważniejszy (inni ustępują), 255 = ustępuje wszystkim
    uint8_t quality;           // None | Separation | Avoidance
    uint8_t autoTraverseLinks; // 1: link przechodzony liniowo bez czekania na gameplay
    uint8_t reserved;
};
struct NavDestination { Vec3 target; uint32_t version; uint32_t mode; };  // gameplay; mode: Move | Stop
struct NavAgentState {         // pisze system
    uint32_t status;           // Idle, Pending, Moving, Arrived, Failed, OnLink
    uint32_t failReason;
    uint64_t poly;
    Vec3 desiredVelocity, velocity;
    float remainingDistance;
    uint32_t path;             // uchwyt do puli ścieżek (indeks 20 bitów + generacja 12 bitów)
    uint32_t link;             // OnLink: encja NavLink
};
struct NavObstacle { uint32_t shape; Vec3 size; uint32_t carve; float moveThreshold; };
struct NavModifier { uint32_t shape; Vec3 size; uint32_t area; uint32_t mode; uint32_t agentTypes; };  // mode: area | cut; runtime
struct NavLink { Vec3 start, end; float width; uint32_t bidirectional, area, agentTypes, autoTraverse; };
```

* Wszystkie pola `SyncMode::None` (nic nie jest replikowane: klienci widzą `Transform`). `NavModifier` i
  `NavLink` mają `serverStatic` (serwer potrzebuje ich na encjach `Static`: `SetAreaEnabled` i linki).
* Lustra C#: te same nazwy (`MultiEngine.NavAgent`, ...), ten sam układ; enumy `NavStatus`, `NavMotion`,
  `NavQuality`, `NavFailReason`.

### 2.6 Pipeline ticku (per instancja, `NavigationSystem::update`)

| Faza | Co robi | Równolegle |
|---|---|---|
| 0. Polecenia | `Warp`, `CompleteLink`, `SetAreaEnabled` z C# (kolejka, wątek instancji). | — |
| 1. Gather | jedno przejście po gęstej puli `NavAgent` → sloty agentów (nowe, usunięte → zwolnienie ścieżki); pozycja z `Transform` przez zapamiętany indeks gęstej puli; `NavDestination.version`; LOD z `SimulationCells`. | — |
| 2. Korekta | agent zepchnięty z polygonu (fizyka, gameplay) → `findNearestPoly`; odejście od korytarza dalej niż próg → nowe żądanie. | tak |
| 3. Żądania | nowy cel / unieważniona ścieżka → kolejka (priorytet: LOD, odległość od graczy, czas oczekiwania). | — |
| 4. Pathfinding | sloty zapytań (`dtNavMeshQuery` każdy) dostają przydział węzłów z budżetu ticku w kolejności kolejki; sliced A* w slotach równolegle; wynik → blok w puli. Długie trasy (> 200 m): najpierw plan po grafie HPA* w tym samym slocie i budżecie (porcjami), zapamiętany przy agencie; dokładny A* tylko do portalu 2,5 kafla dalej. Wspólny cel (≥ K agentów): pole przepływu. | tak (sloty) |
| 5. Sterowanie | `findCorners` z korytarza → następny róg → żądana prędkość (przyspieszenie, obrót, hamowanie); co N ticków `optimizePathVisibility` / `Topology`. | tak |
| 6. Unikanie | hasz przestrzenny 4 m z pozycji i prędkości poprzedniego ticku (podwójny bufor), ORCA (sąsiedzi wg id encji), `NavObstacle` bez `carve` jako okręgi/odcinki. LOD 1: sama separacja. | tak |
| 7. Ruch | `Direct`: `moveAlongSurface` + wysokość z detail mesha (`getPolyHeight`), korytarz (`dtMergeCorridorStartMoved`). `CharacterController`: `move = v / moveSpeed`. | tak |
| 8. Scatter | `Transform` (Direct), `CharacterController.move`, `NavAgentState`; zdarzenia `NavArrived`, `NavFailed { reason }`, `NavLinkReached { link }` (po kolei wg id encji). | — |

Usunięta encja: przy gather slot bez encji w puli `NavAgent` zwalnia blok ścieżki i slot zapytania.
System nie korzysta z `takeStructuralChanges`.

### 2.7 SimulationCells

* LOD 0 (Near): pełne sterowanie i unikanie (ORCA).
* LOD 1 (Far): tick co `farTickInterval` (`SimulationCells::shouldTick`, rozłożony po id), sama separacja,
  krok czasu = przespane ticki.
* Uśpiona komórka: agent zamrożony (nie przesuwa się, ścieżka czeka). Dla `CharacterController` robi to
  już `moveCharacters`; dla `Direct` — system.
* `CellWoke`: agenci w obudzonej komórce są przesuwani wzdłuż korytarza o `speed × sleptSeconds` (albo do
  celu: `Arrived`), bez symulowania przespanego czasu.

### 2.8 Wątki i determinizm

* `dtNavMesh` wspólny tylko do odczytu; każdy slot zapytań i każdy wątek `parallelFor` ma własny
  `dtNavMeshQuery` (bufor węzłów), tworzony raz.
* Praca dzielona na stałe porcje agentów (nie na wątki); każdy agent czyta tylko stan poprzedniego ticku
  (pozycje i prędkości sąsiadów z bufora poprzedniego ticku) i pisze tylko swój slot. Kolejność slotów =
  id encji. Wynik nie zależy od liczby wątków. Test: 1 i N wątków → identyczne pozycje (bitowo).
* Budżet pathfindingu przydzielany sekwencyjnie przed fazą równoległą (liczba slotów = ustawienie, nie
  liczba wątków), więc wyniki zapytań też nie zależą od wątków.
* Zdarzenia i zapis do `World` tylko na wątku instancji (scatter).

### 2.9 Pamięć

* Navmesh: wspólny per mapa i typ agenta (raporty w oknie Navigation / `navmesh_status`).
* Pula ścieżek: bloki 256 × `dtPolyRef` (64 bity: `DT_POLYREF64`, bo mapy 4 × 4 km mają > 2^14 kafli) = 2 kB;
  rośnie stronami po 256 bloków, nie maleje (ponowne użycie).
* SoA agentów: ~200 B na agenta + korytarz w puli.
* Plan HPA* agenta: blok puli ścieżek (do 256 portali). Planer grafu: tablice wielkości grafu w slocie zapytań,
  który kiedykolwiek planował (mapa 4 × 4 km: 82 tys. portali → ~1,3 MB na slot, najwyżej `querySlots`).
* Graf HPA*: ~75 B na portal (4 × 4 km: 6,1 MB), wspólny jak navmesh.

### 2.10 C# API (`MultiEngine.Navigation`)

```csharp
World.Add(e, new NavAgent { AgentType = NavAgentTypes.Humanoid, Speed = 3.5f });
Navigation.SetDestination(e, target);  Navigation.Stop(e);  Navigation.Warp(e, pos);  Navigation.CompleteLink(e);
World.Get<NavAgentState>(e).Status        // NavStatus.Arrived ...
[Handler] void OnArrived(in NavArrived ev) { }
Navigation.SamplePosition(pos, maxDistance, out NavPoint onMesh, agentType, areaMask);
Navigation.RandomPointInRadius(center, radius, out NavPoint p, agentType, areaMask);
Navigation.Raycast(origin, direction, maxDistance, out NavHit hit, agentType, areaMask);  // promień 3D w powierzchnię navmesha
Navigation.Linecast(a, b, out NavHit hit, agentType, areaMask);                          // raycast Detoura po powierzchni
int n = Navigation.FindPath(a, b, Span<Vector3> corners, agentType, areaMask);
Navigation.IsReachable(a, b, agentType);
Navigation.SetAreaEnabled(volumeEntity, bool);
```

* Natywnie: eksporty `meNav*` z `me.navigation` (`[DllImport("me.navigation")]`), host = `MapInstance*`
  albo `ClientHost*` (jak me.physics i me.water). Na kliencie bez navmesha klienta: wyjątek
  `InvalidOperationException` z opisem ustawienia.
* `Navigation.Raycast` (3D): przecięcie promienia z trójkątami detail mesha polygonów kafli, które promień
  przecina (AABB kafli → BVH kafla `queryPolygons` po odcinkach promienia → trójkąty detail). Ta sama
  konwencja co `Physics.Raycast` (kierunek normalizowany, `maxDistance` w metrach).

### 2.11 Edytor

* Okno **Navigation** (Window > Tools): typy agentów, obszary, bake / auto-bake / postęp, statystyki
  (kafle, polygony, pamięć, czas bake'u), nieaktualne kafle.
* Nakładka Scene view: polygony w kolorach obszarów, granice kafli, linki, wycięcia, kafle nieaktualne.
* Inspektory komponentów (enumy, maski), uchwyty `NavLink` (początek/koniec) i `NavModifier`.
* Play: dla zaznaczonego agenta w wybranej instancji: ścieżka, rogi, prędkości, status. Okno Instances:
  agenci, żądania, ms nawigacji na tick (`MapInstance` → statystyki systemu przez `findSystem`).
* MCP: `bake_navmesh`, `navmesh_status`, `find_path`.

---

## 3. Etapy

| # | Etap | Zakres |
|---|---|---|
| 0 | Rozpoznanie, projekt, benchmark | ten dokument, scenariusz benchmarku |
| 1 | Pakiet, Recast/Detour, bake | pakiet, zależność, ustawienia, zbieranie geometrii, bake w tle (przyrostowy), pliki, wczytywanie w instancji (wspólne), okno Navigation, nakładka, testy |
| 2 | Zapytania | C# API zapytań, eksporty, testy, łańcuch ekran → świat |
| 3 | Agenci | komponenty, pula ścieżek, kolejka z budżetem, korytarz, sterowanie, Direct / CharacterController, korekta, zdarzenia, pomiary |
| 4 | Unikanie, LOD, wątki | ORCA, hasz, podwójny bufor, `WorkerPool.parallelFor`, SimulationCells, test determinizmu, pomiary |
| 5 | Obszary i linki | koszty, maski, `NavLink`, `CompleteLink`, `SetAreaEnabled`, gizmo |
| 6 | Przeszkody dynamiczne | TileCache, `NavObstacle`, przebudowa w budżecie, unieważnianie ścieżek, kopia per instancja, pomiary |
| 7 | Otwarty świat | HPA*, pola przepływu, kafle w komórkach, streaming kafli klienta, pomiary 4 × 4 km |
| 8 | Klient, edytor, dokumentacja, sample | navmesh klienta, debug Play, Instances, MCP, sample, dokumentacja, tutorial |

---

## 4. Decyzje i zmiany planu w trakcie

* **Etap 0**: założenia sprawdzone w kodzie, odstępstwa w sekcji 1 („Założenia z opisu zadania, które kod
  zmienia”): Recast w `DependenciesCore.cmake`; wspólny `dtNavMesh` per mapa + filtr instancji + kopia przy
  zapisie dla wycięć; własny korytarz zamiast `dtPathCorridor`; korekta po fizyce jako pierwsza faza
  następnego ticku; `WorkerPool` z zagnieżdżonym `parallelFor` w me.netcode; `World::denseData` i niestałe
  `forEachWith`; folder `<mapa>.navmesh/`.

* **Etap 1 — pakiet i bake**: `packages/me.navigation` (runtime + edytor), Recast/Detour v1.6.0 (zlib,
  sumą SHA256 przypiętą) jako `me_recast` z `DT_POLYREF64` i `DT_VIRTUAL_QUERYFILTER`. Pliki:
  `NavMeshBuild` (zbieranie wejścia, kafle Recastem, hash wejścia), `NavMeshFiles` (folder `.navmesh`),
  `NavMesh` (`dtNavMesh` z kafli, `NavMeshLibrary` procesu: `weak_ptr` po folderze i znaczniku czasu
  `navmesh.json`), `NavQuery` (zapytania, filtr obszarów), `NavigationSystem` (instancja: navmeshe po nazwie
  typu agenta).
* **Wejście bake'a**: tylko encje z `Static` (zgodnie z opisem zadania); pozostałe kolidery statyczne są
  liczone i pokazywane w oknie Navigation jako uwaga („N koliderów nie ma Static”). Kolidery w świecie
  (prymitywy jako siatki trójkątów, `Mesh` z `.col`, skala jak w fizyce), tereny jako height fieldy (trójkąty
  generowane per kafel, nie dla całego terenu naraz). Mapa z kilkoma scenami: otwarta scena z edytora +
  pozostałe sceny mapy wczytane z dysku do tymczasowego `World`.
* **Walkability obu stron trójkąta**: pliki `.col` z różnych importerów mają różne nawinięcie; trójkąt jest
  „do chodzenia”, gdy |n.y| > cos(maxSlope). Jedyny skutek uboczny (płaska pojedyncza powierzchnia
  odwrócona do dołu nad pustką staje się chodliwa od góry) jest akceptowalny dla geometrii poziomów.
* **Woda**: po rasteryzacji spany pod powierzchnią głębiej niż `max(0,5 × wysokość agenta, maxClimb)` są
  wyłączane; typy agentów z `swim` dostają span na powierzchni (`rcAddSpan`, obszar Water); płytka woda to
  obszar Water na dnie.
* **TileCache**: warstwy (`rcBuildHeightfieldLayers` + `dtBuildTileCacheLayer`) są liczone przy bake'u razem z
  kaflem i zapisywane w `.navlayers` (kompresor = kopia bajtów; mała różnica rozmiaru wobec LZ, bez
  zależności). Serwer czyta je dopiero, gdy instancja dostanie pierwszą przeszkodę wycinającą (etap 6).
* **Kafle bez niczego do chodzenia** zostają w pliku z samym hashem (bez danych), więc bake przyrostowy ich
  nie liczy drugi raz.
* **Edytor**: okno Window > Tools > Navigation, strona Project Settings > Navigation, nakładka (polygony w
  kolorach obszarów, krawędzie brzegowe, linki, granice kafli, nieaktualne kafle na pomarańczowo), gizmo
  zaznaczonego `NavLink` / `NavModifier` / `NavObstacle`, inspektory. Bake w tle na `std::thread` + pula
  wątków `bakeNavMesh` (edytor nie ma puli serwera). Nieaktualne kafle: co 2 s (gdy okno albo nakładka są
  widoczne lub auto-bake włączony) zebranie wejścia na wątku głównym i hashe kafli w tle; auto-bake rusza,
  gdy dwa kolejne sprawdzenia dały ten sam odcisk (scena przestała się zmieniać). Narzędzia MCP
  `bake_navmesh` (czeka na koniec bake'u: `ToolCall::defer`), `navmesh_status`, `find_path` są już teraz
  (plan: etap 8), bo ułatwiają sprawdzanie kolejnych etapów w edytorze.
* **Sprawdzone w edytorze** (projekt z szablonu, przez MCP): bake sceny (podłoga, bloki) → 4 kafle w
  `Assets/Maps/Main.navmesh`, `find_path` omija blok; tryb gry (serwer + 2 klientów): instancja `Main#1`
  wczytuje navmesh mapy.

* **Etap 2 — zapytania**: `NavQuery` (C++): `samplePosition`, `randomPointInRadius` (Detour losuje punkt w
  całym wielokącie, więc duże wielokąty dawały punkty poza promieniem: do 8 prób, pierwszy w okręgu, inaczej
  najbliższy), `raycast` 3D (odcinki promienia co pół kafla → `queryPolygons` → trójkąty detail mesha,
  najbliższe trafienie, normalna do góry), `linecast` (`dtNavMeshQuery::raycast` po powierzchni), `findPath`
  (+ wynik pełny / częściowy), `isReachable`. Eksporty `meNav*` + `meNavError` (powód, który C# zamienia na
  `InvalidOperationException`). C#: `Navigation.SamplePosition / RandomPointInRadius / Raycast / Linecast /
  FindPath / IsReachable`, `NavAreaMask`, `NavPoint`, `NavHit`, lustra komponentów i zdarzeń.
* **Stałe `NavAgentTypes` / `NavAreas`**: `ProjectNamesGenerator` (jak `PhysicsLayers`) z
  `ProjectSettings/Navigation.json`; projekt, który jeszcze nie zapisał ustawień nawigacji, dostaje w
  Game.Shared wartości domyślne (Humanoid; Walkable, NotWalkable, Water, Jump). `Library/Engine.props`
  dodaje plik tylko, gdy istnieje (`Condition="Exists(...)"`) — bez tego brak pliku psuł kompilację skryptów
  (błąd CS2001, znaleziony w teście w edytorze).
* **Navmesh na kliencie**: `NavigationClient` (HostSystem klienta, tylko przy włączonym ustawieniu) wczytuje
  navmesh mapy klienta przy każdej zmianie mapy (`preUpdate`, przed kodem klienta) przez tę samą
  `NavMeshLibrary` (w trybie gry edytora serwer i klienci dzielą jedną kopię). Klient musiał znać pliki map:
  `ClientHost::setMaps(const MapRegistry*)` (me.netcode), ustawiane przez `PlaySession` i klienta gry. Mapy
  streamingowe na kliencie: w etapie 7 kafle z komórek.
* **Łańcuch ekran → świat sprawdzony w kodzie i w edytorze**: `Input.MousePosition` w Game view to pozycja
  względem lewego górnego rogu obrazu (po letterboxie proporcji), `Input.ViewSize` = rozmiar celu
  renderowania (1 piksel na jednostkę UI, także przy innym DPI); w kliencie gry oba w pikselach okna (kursor ×
  gęstość pikseli SDL). Przy kilku klientach wejście (i rozmiar widoku) ma tylko klient w Game view — pozostali
  mają `ViewSize` = 0. Kamera „o najwyższym priorytecie” ma tę samą regułę w C# i C++ (remis: starsza encja).
  Jedyna rozbieżność była w `Camera.ScreenPointToRay`: renderer obcina FOV do [1°, 179°], near do ≥ 0,001 m i
  `orthographicSize` do ≥ 0,001; metoda C# robi teraz to samo (test C#: środek ekranu = kierunek kamery,
  rogi zgodne z FOV i proporcjami, punkt promienia rzutuje się z powrotem na piksel, kamera ortograficzna,
  ograniczenia). Kamer z prostokątem widoku ani renderowania do tekstury silnik nie ma. Sprawdzone w trybie gry
  (skrypty testowe przez MCP): promień ze środka ekranu w `Navigation.Raycast` trafia w navmesh 0,1 m nad
  punktem `Physics.Raycast` (navmesh leży jeden woksel wysokości nad podłogą).

* **Etap 3 — agenci**: `NavigationSystem` z tabelami agentów (sloty stałe na czas życia agenta, kolejność wg id
  encji), `PathPool` (bloki 256 × `dtPolyRef`, uchwyt = indeks 20 bitów + generacja 12 bitów, strony po 256 bloków,
  które się nie przesuwają) i korytarzem (`NavCorridor`: operacje `dtPathCorridor` na bloku z puli, funkcje
  `dtMergeCorridor*` Detoura). Gather: jedno przejście po slotach z indeksami gęstych pul `NavAgent`, `Transform`,
  `NavDestination`, `NavAgentState`, `CharacterController` (sprawdzenie O(1), wyszukanie tylko po przesunięciu);
  nowi agenci są szukani tylko wtedy, gdy pula `NavAgent` ma więcej encji, niż system zna. `NavAgentState`
  system dodaje sam.
* **Żądania i budżet**: kolejka (LOD, potem najstarsze, potem id), `querySlots` slotów wyszukiwania (każdy z
  własnym `dtNavMeshQuery` per typ agenta i własnym filtrem — Detour trzyma wskaźnik do filtra przez całe
  wyszukiwanie), budżet `nodesPerTick` dzielony po równo między działające sloty, a slot, który skończy, w tym
  samym ticku bierze następne żądanie (pomiar: pierwotnie jedna ścieżka na slot na tick zapychała kolejkę).
  Odległość od graczy w priorytecie: przez LOD (`SimulationCells`: Near = w zasięgu wzroku gracza);
  dokładniejsza odległość wymagałaby pozycji widzów z `MapInstance` (prywatne) — nie było potrzeby.
* **Ścieżki niepełne**: wyszukiwanie, które skończyło węzły (`DT_OUT_OF_NODES`) albo miejsce w korytarzu (256),
  daje korytarz „częściowy”; gdy zostaje ≤ 6 polygonów, agent dostaje kolejne żądanie (od miejsca, w którym jest).
  Cel nieosiągalny (inna wyspa): agent idzie najbliżej, jak się da, i kończy `Arrived` z `FailReason = Partial`
  (C# `NavFailReason.Partial`) — gameplay wie, że to nie cel.
* **Sterowanie i ruch**: rogi (`findStraightPath`, do 4), skrót widoczności co 4 ticki, topologii co 40
  (rozłożone po id encji), hamowanie przed celem (prędkość ≤ √(2·a·d)), przyspieszenie, obrót z
  `angularSpeed`. `Direct`: `moveAlongSurface` + wysokość z detail mesha, zapis `Transform` (pozycja, obrót wg
  kierunku ruchu). `CharacterController`: `move = v / moveSpeed`. Korekta (pierwsza faza ticku): agent przesunięty
  przez fizykę albo gameplay (inny `Transform` niż zapisany) → `moveAlongSurface` korytarza do tej pozycji; dalej
  niż 2 promienie (min. 1 m) → nowy polygon i nowe żądanie.
* **C#**: `Navigation.Warp` (eksport `meNavWarp`: `Transform` od razu, ścieżka od nowa w następnym ticku).
* **Uśpione komórki** (już w etapie 3, bo to tani warunek w gather): agent w uśpionej komórce jest zamrożony;
  w komórce Far tickuje co `farTickInterval` z odpowiednio dłuższym krokiem.
* **Sprawdzone**: testy (Direct: rampa, schody, za ścianą, wyspa → `Partial`, nieznany typ → `NoNavMesh` +
  `NavFailed`, Stop, Warp, nowy cel w trakcie, usunięcie encji / `NavAgent` zwalnia blok ścieżki, 60 żądań w
  budżecie; `CharacterController` z fizyką Jolt w `MapInstance` wchodzi po schodach 0,2 m). W edytorze (C#): 12
  NPC (9 Direct, 3 CharacterController) dochodzi do celów, `[Handler] OnArrived` dostaje zdarzenia. Uwaga z
  testu: bez gracza (widza) wszystkie komórki śpią i agenci stoją — to zgodne z projektem (`sleepCells`).

* **Etap 4 — wątki**: `me/replication/WorkerPool.h` (me.netcode) zastąpił prywatną pulę `ServerHost::Workers`:
  `run(count, job)` (instancje) i statyczne `parallelFor(count, grain, fn(begin, end, worker))`. W trakcie
  `run` wątki bez instancji do ticku biorą kawałki `parallelFor` tickujących instancji; wątek, który wywołał
  `parallelFor`, pracuje tylko nad swoją grupą; zagnieżdżone `parallelFor` i wywołanie bez puli idą na tym samym
  wątku. Pula powstaje teraz także przy jednej instancji, gdy `instanceThreads ≠ 1` (inaczej jedna duża instancja
  otwartego świata nie miałaby z czego korzystać). `worker` (0 = wątek wywołujący, 1..N = wątki puli) indeksuje
  scratch per wątek. Testy benchmarku i `navigation_tests` używają `WorkerPool::Scope`.
* **Fazy równoległe**: korekta (ziarno 512) i jedno przejście sterowanie + unikanie + ruch (ziarno 128 agentów);
  wyszukiwania ścieżek — sloty obok siebie w każdej rundzie budżetu, gdy slot dostaje ≥ 256 węzłów. Wszystko,
  co dzielone, jest przygotowane sekwencyjnie: bloki ścieżek przydzielane przy dodaniu agenta (pula nie jest
  bezpieczna wątkowo), filtry obszarów w gather, scratch wątków przed fazami, zdarzenia i zapis do `World` w
  scatter. Liczniki (np. „moving”) per wątek, sumowane po fazie.
* **Unikanie** (`NavAvoidance`): ORCA na płaszczyźnie (własna implementacja algorytmu van den Berga i in.: linie
  ORCA, programowanie liniowe 2D z fallbackiem 3D, stałe bufory na stosie), 10 najbliższych sąsiadów w zasięgu
  max(6 r, v·1,5 s + 2 r) z haszu przestrzennego 4 m (adresowanie otwarte, sortowanie zliczające w kolejności
  agentów → ten sam układ w każdym uruchomieniu; remisy odległości wg id encji), sąsiedzi o innej wysokości (piętro)
  pominięci. Tabela sąsiadów (pozycje, prędkości) powstaje na końcu ticku, unikanie w następnym czyta tylko ją —
  podwójny bufor, więc wynik nie zależy od kolejności ani liczby wątków. Udział w uniku z priorytetów (waga
  (p + 1) / 100: 0 = prawie nie ustępuje); agent, który w tym ticku nie unika (stoi, śpi, `NavQuality::None`), i
  `NavObstacle` bez `carve` mają wagę 0 — dla innych to przeszkoda, którą omija się w całości. Ograniczenie
  przyspieszenia wchodzi do prędkości preferowanej przed ORCA, a prędkość z ORCA jest stosowana bez dalszego
  ograniczenia (inaczej agent nie nadążał za swoim udziałem i tłum się zderzał). Daleko od graczy (LOD Far) i dla
  `NavQuality::Separation`: samo odpychanie nachodzących sąsiadów.
* **Błąd znaleziony w teście tłumu**: klucz komórki (−1, −1) haszu był równy znacznikowi pustego kubełka (`~0`),
  więc agenci w tej komórce byli dla innych niewidzialni (najbliższe zbliżenie w tłumie 0,26 m przy sumie
  promieni 0,8 m). Klucz jest teraz przesunięty o 2^30 — po poprawce 0,67 m.
* **Uśpione komórki i `CellWoke`**: agent w obudzonej komórce idzie wzdłuż korytarza (róg po rogu) o
  `speed × sleptSeconds` albo do celu (`Arrived` + zdarzenie), bez symulacji przespanego czasu; `CharacterController`
  dostaje nową pozycję w `Transform` (fizyka widzi teleport). Każdy agent raz, wg komórki, w której spał (pierwsza
  wersja nadrabiała drugi raz, gdy agent przeszedł do sąsiedniej, też obudzonej komórki — 26,7 m zamiast 14 m).
* **Determinizm**: tłum 24 agentów (unikanie, priorytety) w `navigation_tests` i 2000 agentów w benchmarku: 1 i 8 /
  16 wątków → pozycje identyczne bit w bit.

* **Etap 5 — obszary i linki**: koszty obszarów i maski agentów działały już przez filtr (`AreaFilter`:
  `passFilter` = maska + wyłączone polygony, `getCost` = długość × koszt obszaru polygonu, do którego się wchodzi).
  Filtry agentów są teraz per (typ agenta, maska): referencje polygonów różnych navmeshy (typów agentów) mogą być
  równe, więc zbiór wyłączonych polygonów też jest per typ.
* **`NavLink` w czasie gry**: róg off-mesh (zawsze ostatni z `findCorners`) bliżej niż 1,5 promienia →
  `corridorMoveOverLink` (jak `dtPathCorridor::moveOverOffmeshConnection`), status `OnLink`, zdarzenie
  `NavLinkReached { Entity, Link, Start, End }` (`Link` = `userId` połączenia = id encji `NavLink` ze sceny;
  serwer wczytuje sceny z zachowaniem id, a `NavLink` jest `serverStatic`, więc encja jest na serwerze także jako
  `Static` — sprawdzone w edytorze). Przejście: liniowo z prędkością agenta (`Transform`; dla `CharacterController`
  jako teleport w każdym ticku), albo czekanie, gdy `NavAgent.autoTraverseLinks = 0` lub `NavLink.autoTraverse = 0`,
  aż C# wywoła `Navigation.CompleteLink(e)` (agent ląduje na końcu linku).
* **`SetAreaEnabled(volume, enabled)`**: polygony bryły `NavModifier` (zapytanie AABB w każdym navmeshu typu
  agenta z maski bryły; środek polygonu w bryle i obszar polygonu = obszar bryły; dla wycięć bez sprawdzania
  obszaru) trafiają do zbioru wyłączonych polygonów instancji — wspólny navmesh się nie zmienia, inne instancje
  mapy nic nie widzą. Zapytania C# tej instancji też je pomijają. Po każdej zmianie agenci w ruchu planują
  ścieżkę od nowa (w budżecie). `IsAreaEnabled` odpowiada od razu (zmiana działa od następnego ticku). Wskazówka w
  dokumentacji: drzwi jako własny obszar, wtedy bryła wyłącza dokładnie przejście.
* **C#**: `Navigation.CompleteLink`, `SetAreaEnabled`, `IsAreaEnabled` (eksporty `meNavCompleteLink`,
  `meNavSetAreaEnabled`, `meNavIsAreaEnabled`).
* **Edytor**: uchwyty początku i końca zaznaczonego `NavLink` w widoku sceny (przeciąganie po płaszczyźnie
  poziomej, Shift: w górę i w dół; jeden krok cofania), łuk linku i bryły modyfikatorów jak w etapie 1.
* **Testy**: koszt błota (10) → ścieżka dookoła; koszt 1 → na wprost; maska bez obszaru → dookoła; link nad 3 m
  przerwą (agent sam przechodzi; drugi czeka `OnLink` do `CompleteLink`; dwa zdarzenia z encją linku); drzwi w
  przejściu muru wyłączone → agent kończy `Partial` przed murem, zapytanie instancji nie widzi drzwi, wspólny
  navmesh tak; włączone → agent przechodzi.

* **Etap 6 — przeszkody dynamiczne**: `NavCarving` (`CarvedMesh` per typ agenta w instancji). Pierwsza
  przeszkoda wycinająca w instancji robi prywatną kopię navmesha: kafle wspólnego navmesha kopiowane w kolejności
  ich indeksów, więc nowe kafle dostają te same indeksy i sole — referencje polygonów w korytarzach agentów zostają
  ważne. Nad kopią `dtTileCache` z warstwami mapy (`.navlayers`, czytane leniwie do `NavMeshSet` i dzielone przez
  instancje; tile cache czyta je w miejscu, bez kopii). Przeszkody: walec (`addObstacle`) albo prostopadłościan
  obrócony wokół Y (`addBoxObstacle`), dodawane / przesuwane (dalej niż `moveThreshold`) / usuwane wg encji; kafle
  przebudowywane po `tileRebuildsPerTick` na tick (`dtTileCache::update` buduje jeden kafel na wywołanie). Kafel,
  którego żadna przeszkoda już nie dotyka, dostaje z powrotem dane z bake'u (z detail meshem), a nie przebudowane
  warstwy. Przebudowany kafel zachowuje `NavLink` zbake'owanego (`dtTileCacheMeshProcess` dokłada połączenia
  off-mesh tego kafla).
* **Po przebudowie**: wyszukiwania tego typu agenta zaczynają od nowa (ich węzły mogły wskazywać usunięte
  polygony); korytarz z nieważnym polygonem (inna sól po przebudowie) → agent stawiany na navmeshu i nowe
  żądanie. To samo działa po usunięciu przeszkody (przywrócony kafel też ma nowe referencje), więc agent idący
  dookoła wraca na krótszą trasę. Wszystkie zapytania (sloty, wątki, gameplay) przepinają się na aktywny navmesh
  (`activeMesh`: wspólny albo kopia) przy pierwszym użyciu po zmianie.
* **Przeszkody bez `carve`** — tylko w unikaniu (od etapu 4).
* **Testy**: przeszkoda na prostej drodze → kafle przebudowane w budżecie (≤ 2 na tick), zapytanie tej instancji
  nie widzi navmeshu pod przeszkodą, druga instancja tej samej mapy widzi (wspólny navmesh nietknięty, zero
  pamięci prywatnej); agent obchodzi przeszkodę (3,3 m od prostej); usunięcie przeszkody w trakcie marszu → agent
  przechodzi przez miejsce po niej (0,8 m od prostej), kafel z bake'u wraca. Z testu: dwóch agentów nie może
  stanąć w tym samym punkcie (drugi dochodzi pod pierwszego i czeka) — tak ma być, test usuwa stojącego.
* **Błąd znaleziony w trybie gry** (skrypt C# z przeszkodą w projekcie testowym): navmesh wczytany z plików
  zapamiętywał pustą listę warstw TileCache (`createNavMeshSet` dla bake'u bez warstw), więc kopia instancji nie
  miała z czego przebudowywać kafli i przeszkoda nic nie wycinała; testy C++ tego nie widziały, bo brały warstwy
  z bake'u w pamięci. Poprawione (warstwy z plików czytane przy pierwszej potrzebie) + test regresyjny; w grze
  agent obchodzi przeszkodę 4,3 m od prostej, po jej usunięciu idzie prosto. Testy dostały też raport awarii ze
  stosem (DbgHelp) i niebuforowane wyjście.

* **Etap 7 — otwarty świat**. Graf HPA* (`NavHierarchy`): węzeł = spójna część kafla × bok kafla (polygony części
  z połączeniem do sąsiada po tym boku), pozycja = średnia środków ich krawędzi; krawędzie: do portalu sąsiada
  (po drugiej stronie granicy, w części, do której prowadzi połączenie) i między portalami jednej części kafla
  (Dijkstra po polygonach kafla z kosztami obszarów). Budowany przy każdym bake'u z całego navmesha (0,1–0,2 s dla
  4 × 4 km), zapisywany jako `<agent>.navgraph`, czytany przy tworzeniu systemu instancji (nie w ticku).
* **Długa ścieżka** (dalej niż `longPathDistance`, domyślnie 200 m, i dalej niż 3,5 kafla): slot zapytań najpierw
  planuje po grafie (`HierarchyPlanner`: A* porcjami w budżecie węzłów ticku, tablice ze znacznikiem generacji —
  bez alokacji po pierwszym planie), plan (do 256 portali) zostaje przy agencie w bloku puli ścieżek. Dokładny
  sliced A* idzie tylko do portalu planu ~2,5 kafla dalej; korytarz jest częściowy, więc przed jego końcem
  (≤ 6 polygonów) agent prosi o następny odcinek — bez ponownego planu po grafie. Nowy plan: nowy cel, plan dłuższy
  niż blok (dokończenie), portal nieosiągalny (wycięcie, wyłączony obszar — graf jest z bake'u). Trzy odcinki bez
  zbliżenia do celu → agent szuka bez grafu. Start lub cel w części kafla bez portali (dach, zamknięte podwórze) →
  plan od razu odpada (zwykłe wyszukiwanie ustali, że celu nie ma).
* **Pierwsza wersja planowała po grafie przy każdym odcinku** (pełny plan 1–2 km co ~80 m): na 4 × 4 km 12,7 tys.
  węzłów na tick przy budżecie 4096, faza żądań 2,3 ms (p95 5,6). Plan przy agencie + planowanie w budżecie: 511
  węzłów na tick, faza żądań 0,06 ms (p95 0,21). Druga poprawka: progiem był 3,5 kafla (112 m), więc zwykłe trasy
  benchmarku open1k (do 150 m) też szły przez graf (2× więcej węzłów); stąd ustawienie `longPathDistance`.
* **Błąd znaleziony testem długiej trasy**: start wypadł wewnątrz bryły budynku — Recast rasteryzuje tylko
  powierzchnie, więc grunt pod dachem (prześwit > wysokości agenta) był chodliwą wyspą, a planer brał portale
  całego kafla zamiast części startu i agent „dochodził” po 16 m z 707 m. Poprawki: planer bierze tylko portale
  części startu i celu (dla kafla przebudowanego przez wycięcie, gdzie numeracja części inna: portale boków, do
  których ta część sięga); bryły `Box/Sphere/Capsule` są wypełniane od spodu do wierzchu (`rcAddSpan` z obszarem
  null, scalany z górną ścianą, więc dach zostaje chodliwy). Navmesh open1k: 9021 → 7321 polygonów (zniknęły
  wnętrza budynków). Test sprawdza teraz odległość od celu, nie tylko status.
* **Bake dużych map**: wypiek 4 × 4 km trwał 66 s i nie przyspieszał od wątków (1 wątek: 67 s; 2 km: 3,8 s, 3 km:
  18,8 s — ponad liniowo). Przyczyna: sterta procesu — każdy kafel alokuje i zwalnia megabajty (heightfield,
  regiony, kontury), a gotowe kafle w pamięci ją fragmentują. Recast dostał alokator z pamięcią podręczną bloków
  per wątek (klasy potęg dwójki, do 64 MB na wątek; `rcAllocSetCustom` — rcAlloc używa tylko bake), bufory trójkątów
  kafla są per wątek. 4 × 4 km: 8,8 s na 16 wątkach.
* **Pola przepływu**: gdy w kolejce jest ≥ `sharedTargetAgents` żądań z tym samym typem, filtrem i celem (±0,5 m),
  system liczy raz Dijkstrę od celu po polygonach w promieniu `flowFieldRadius` (drzewo „następny polygon w stronę
  celu”) i każdemu z nich składa korytarz z łańcucha rodziców — bez własnego A*. Pole żyje 10 s od ostatniego
  użycia albo do zmiany navmesha (wycięcie). Agent spoza pola dostaje zwykłe wyszukiwanie. 1000 agentów 40–180 m od
  jednego punktu: wszystkie ścieżki w 1 ticku, 752 węzły (osobno: 11 ticków, 45,8 tys. węzłów).
* **Kafle w komórkach**: mapa streamingowa (`mapCellSize` = rozmiar komórki mapy) ma kafle w plikach per komórka
  (`<agent>/<x>_<z>.navtiles`, od etapu 1). Klient z „Navmesh na kliencie” na takiej mapie (`NavMeshStreamer`) nie
  wczytuje całości: ma własny `dtNavMesh` per typ agenta (miejsce na wszystkie kafle mapy, liczba z
  `navmesh.json`) i trzyma w nim kafle komórek, które `CellStreamer` ma na poziomie Full; nowe komórki czyta wątek
  w tle, komórki spoza pierścienia są zdejmowane (`removeTile`). Zapytania C# klienta poza pierścieniem nic nie
  znajdują (komunikat błędu mówi dlaczego). Serwer wczytuje całą mapę (Otwarte sprawy).
* **Testy**: pole przepływu (12 agentów, wszyscy z pola, 12/12 przy celu); długa trasa 709 m na mapie 600 m z
  budżetem 512 węzłów na wyszukiwanie (750 m przejścia, 0,1 m od celu); wnętrze bryły nie jest chodliwe;
  streamer: komórka wczytana → zapytanie w niej działa, poza nią nie; zamiana komórek; pusta lista → zero kafli;
  folder bez streamingu odrzucony.

* **Etap 8 — klient, edytor, dokumentacja, sample**. Statystyki systemów w statusie serwera: `HostSystem` dostał
  `describe(json&)` (domyślnie nic), `MapInstance::describeSystems`, a `ServerAdmin::status` dokłada do każdej
  instancji `systems: {nazwa: {title, values: [[etykieta, liczba]]}}`. Okno Instancje rysuje to generycznie (tytuł i
  etykiety przez `tr()`, tłumaczenia w `locales/pl.json` pakietu) — rdzeń edytora nie zna nawigacji, a to samo
  widzi serwer dedykowany przez protokół administracyjny. Nawigacja podaje: agenci, w ruchu, czeka na ścieżkę, ms na
  tick (średnia wykładnicza ~1 s), przeszkody wycinające, własny navmesh instancji.
* **Debug w trybie gry** (nakładka widoku sceny pakietu): świat serwera — instancja szukana po `&instance->world() ==
  view.world` (serwer trybu gry tickuje synchronicznie w `update` edytora, więc rysowanie czyta stan bez blokad);
  agenci w promieniu 120 m od kamery (do 4000): okrąg w kolorze statusu, linia prędkości; zaznaczony:
  `NavigationSystem::debugAgent` (rogi korytarza, cel, prędkość zamierzona / po ORCA, status, ile zostało, czy
  ścieżka jest częściowa). Świat klienta mapy streamingowej: navmesh klienta (`NavMeshStreamer`, przeliczany do
  rysowania, gdy zmieni się liczba kafli) zamiast zbake'owanego i licznik komórek. `navmesh_status` (MCP) dostał
  graf (portale, bajty) i stan instancji w trybie gry.
  Navmesh klienta jest rysowany w widoku Sceny, gdy ten pokazuje świat klienta, a nie w oknie Gra: Gra to obraz
  gracza bez nakładek edytora (zasada edytora, podręcznik „Wejście i kamery”).
* **Błąd znaleziony samplem**: tryb gry dla sceny spoza mapy robił `MapDefinition` bez `scenes` (scena idzie jako JSON z
  niezapisanymi zmianami), więc `navMeshFolder` nie wiedział, gdzie leży navmesh (bake w edytorze kładzie go obok
  sceny): „map … has no file to keep a navigation mesh next to”. Edytor wpisuje teraz ścieżkę sceny do definicji
  mapy (serwer dalej ładuje scenę z JSON-a). Testy C++ tego nie widziały, bo dają system z navmeshem w pamięci.
* **Sample** (`Samples~`): scena z geometrią (encje Static z `Collider` i `Model`), markery C# (`Guard`,
  `PatrolPoint`, `Chaseable`, `Runner`; `CrowdSpawner`, `CrowdGate`) ze stanem w komponentach (reguła ME107), system
  serwera dodaje `NavAgent` przy pierwszym ticku (plik sceny nie ma domyślnych wartości konstruktora C#). Gracz bez
  postaci (nowy projekt) dostaje encję-widza w środku sceny — klient widzi tylko encje w zasięgu swojego widza.
  Sprawdzone w edytorze (MCP): strażnik patroluje, goni, szuka i łapie; 300 przechodniów (1,3–1,8 ms na tick w
  buildzie Debug) zbiera się przy bramie przez pole przepływu. Kod sampli kompiluje `TutorialSnippets` (jak
  sample innych pakietów).
* **Build gry**: klient, który nie uruchamia serwera lokalnego i nie ma „Navmesh na klientach”, nie dostaje folderów
  `*.navmesh` (`copyContent` z flagą; ustawienie czytane z sekcji JSON `Navigation`, bez zależności od pakietu).
* **Edytor**: zestaw navmesha do wyświetlania (`createNavMeshSet` z bake'u) ma teraz `folder`, więc graf długich
  tras czyta się z pliku także po ponownym uruchomieniu edytora.
* **Dokumentacja**: strony pakietu PL/EN (agenci, zapytania, obszary i linki, przeszkody, otwarte światy, edytor,
  wydajność), tutorial 7 „Pierwszy NPC chodzący po navmeshu” (kod kompilowany przez `TutorialSnippets`), strona
  podręcznika „Od kliknięcia do punktu w świecie” (łańcuch `Input.MousePosition` → `ScreenPointToRay` →
  `Physics.Raycast` / `Navigation.Raycast` → RPC → `SamplePosition` → `SetDestination` / `FindPath`; przykłady
  skompilowane w projekcie testowym), sekcja i wiersz tabeli pakietów w README.

---

## 5. Otwarte sprawy

* Agenci latający (nawigacja 3D wokselowa) — poza zakresem. Propozycja: osobny typ agenta z rzadką siatką
  wokseli (SVO) budowaną z tych samych danych wejściowych co bake, A* po węzłach SVO, sterowanie jak dla
  `Direct` bez rzutowania na powierzchnię.
* Kamera zreplikowana z serwera (nie `ClientOnly`) jest rysowana z interpolowanej pozycji
  (`ClientHost::sampleTransform`), a C# czyta w `World.Get<Transform>` ostatnią otrzymaną: promień z
  `ScreenPointToRay` może być wtedy o ułamek ticku obok. Kamery są w praktyce `ClientOnly`. Propozycja: C#
  `Net.InterpolatedTransform(e)` (już istniejące próbkowanie klienta) i użycie go w przykładach.
* Współdzielenie kafli między instancjami z wycięciami: Detour trzyma połączenia w danych kafla. Propozycja:
  fork Detoura z tablicą połączeń poza danymi kafla (per `dtNavMesh`), wtedy instancja kopiowałaby tylko
  przebudowane kafle.
* Streaming kafli na serwerze — nie zrobione: serwer wczytuje navmesh całej mapy (4 × 4 km: 26,7 MB kafli + 6,1 MB
  grafu, wspólne dla instancji mapy, więc koszt jest raz na proces). Propozycja: `NavMeshStreamer` w
  `NavigationSystem` z komórkami obudzonymi w `SimulationCells` (i sąsiednimi), graf HPA* zawsze w całości (jest
  mały) — plan po grafie działa bez kafli, dokładny A* potrzebuje kafli tylko kilku komórek przed agentem. Do
  rozwiązania: agenci w komórkach śpiących nie potrzebują kafli, ale `CellWoke` przesuwa ich po korytarzu
  (korytarz musiałby zostać ważny albo zostać przeliczony po wczytaniu), oraz wspólny navmesh mapy przestałby być
  jeden na proces (instancje mają różne obudzone komórki).
* Drugi poziom grafu HPA*: na 4 × 4 km plan po grafie 1–2 km rozwija ~17 tys. portali (1,6–2,3 ms, tyle co A*
  Detoura po całym navmeshu, bo kafle tej sceny mają po ~7 polygonów). Teraz to koszt raz na cel agenta i w
  budżecie ticku, ale agent czeka na plan kilka ticków. Propozycja: klastry 8 × 8 kafli (komórka mapy) z portalami
  na granicach klastrów i kosztami z grafu kafli; plan najpierw po klastrach, potem po kaflach tylko w pierwszym
  klastrze.
* Zamknięte siatki z `.col` (budynki modelowane jako bryła z plików) są rasteryzowane jako powierzchnie: grunt w
  środku zostaje chodliwą wyspą, jak przed poprawką dla prymitywów. Na razie: `NavModifier` NotWalkable we
  wnętrzu. Propozycja: przy imporcie `.col` sprawdzać, czy siatka jest zamknięta (każda krawędź w dwóch
  trójkątach) i zapisywać to w pliku; bake wypełniałby takie siatki jak prymitywy (dla niewypukłych: parzystość
  przecięć pionowej linii).
* Graf HPA* nie wie o wycięciach i wyłączonych obszarach instancji (jest z bake'u): plan może prowadzić przez
  zamknięte przejście; dokładne wyszukiwanie to wykrywa (portal nieosiągalny → nowy plan, po trzech odcinkach bez
  postępu — bez grafu). Propozycja: koszt krawędzi grafu × nieskończoność dla portali w kaflach z wyłączonymi
  polygonami (per instancja: mała tablica nadpisań).
* Debug agentów na serwerze dedykowanym: okno Instancje pokazuje statystyki (protokół administracyjny), ale rysowanie
  ścieżek i prędkości działa tylko dla serwera trybu gry w procesie edytora. Propozycja: komenda administracyjna
  z agentami w prostokącie (pozycje, status, rogi zaznaczonego) i ta sama nakładka zasilana z niej.

---

## Postęp

- [x] 0. Rozpoznanie, projekt, benchmark
- [x] 1. Pakiet, Recast/Detour, bake
- [x] 2. Zapytania
- [x] 3. Agenci
- [x] 4. Unikanie, LOD, wątki
- [x] 5. Obszary i linki
- [x] 6. Przeszkody dynamiczne
- [x] 7. Otwarty świat
- [x] 8. Klient, edytor, dokumentacja, sample
