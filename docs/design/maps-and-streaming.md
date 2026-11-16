# Mapy, instancje i otwarty świat ze streamingiem

Dokument projektowy przebudowy systemu scen. Opisuje stan wyjściowy, docelową architekturę,
kolejne etapy (każdy = osobny commit, kompiluje się `build.bat` i przechodzi `build.bat test`)
oraz decyzje i odstępstwa od pierwotnego opisu zadania, wynikające z tego, co jest w kodzie.

Status etapów jest aktualizowany na bieżąco w sekcji [Postęp](#postęp).

---

## 1. Stan wyjściowy (sprawdzony w kodzie)

| Obszar | Co jest | Gdzie |
|---|---|---|
| Scena | Plik JSON z encjami, komponenty i pola po nazwach. Tylko format pliku, w runtime nie istnieje. | `core/include/me/assets/Scene.h` (`saveWorld/loadWorld/saveEntity/loadEntity`) |
| Serwer | Wczytuje jedną scenę (`GameConfig::startupScene` albo `--scene`) do jedynego `World`, bez encji `ClientOnly`. Brak zmiany sceny w trakcie gry. | `runtime/server/main.cpp` |
| `ServerHost` | Jeden `World` + jeden `PhysicsWorld` + jeden `SpatialGrid` + `HostSystem`-y + listener (C#). Transport, klienci, handshake, komendy ruchu, replikacja — wszystko w jednej klasie. | `packages/me.netcode/.../ServerHost.h/.cpp` |
| AOI | Jeden `interestRadius` (+ histereza) dla wszystkich. `replicate()` co tick czyści i przebudowuje `SpatialGrid` ze **wszystkich** encji z `Transform`, potem dla każdego klienta liczy zbiór widocznych. | `ServerHost::replicate()` |
| Klient | Jeden `World` (id lokalne od `kFirstLocalEntity = 0x80000000`). Ze sceny wczytuje tylko encje `ClientOnly`, resztę dostaje z replikacji. Każde drzewo / kamień / budynek to encja serwera replikowana przez AOI. | `runtime/client/main.cpp`, `ClientHost` |
| PlaySession | Serwer + N klientów w jednym procesie, każdy z własnym `World`, wspólny niezmienny `ComponentRegistry`. | `packages/me.netcode/.../PlaySession.h` |
| C# | `WorldContext.Current` jest `[ThreadStatic]`; `ServerContext` trzyma `ServerHost*` jako `NativeHost`. | `managed/Engine.Managed/Runtime/WorldContext.cs`, `CurrentWorld.cs` |
| Precyzja | `Transform.position` to `float Vec3`; kwantyzacja pozycji w sieci: ±`kWorldExtent` = 16 384 m, 24 bity. `JoltPhysicsWorld.cpp` ma `#ifdef JPH_DOUBLE_PRECISION`, flaga wyłączona. | `core/include/me/world/Builtins.h` |
| Teren | CDLOD, kafle obok siebie; komponent `Terrain` jest **AlwaysRelevant i replikowany** (każdy klient dostaje encje terenu przez sieć). | `packages/me.terrain` |
| Edytor | `EditScene` edytuje jedną scenę; `startupScene` ustawiany w kilku miejscach (Content Browser, menu, narzędzia MCP, GameBuild). | `editor/src/*` |

### Rzeczy w kodzie, których opis zadania nie uwzględniał (i jak je uwzględniam)

1. **Fizyka podpina się do świata przez `NetcodeHooks::onServerCreated(ServerHost&)`** (me.physics,
   me.animation, me.water i pakiety projektów — `tests/sdk_project`). Po wydzieleniu `MapInstance`
   fizyka i systemy pakietów są *per instancja*, więc hooki dostają nowe wywołania
   `onInstanceCreated(MapInstance&) / onInstanceDestroyed(MapInstance&)`. `onServerCreated(ServerHost&)`
   zostaje dla rzeczy procesowych. Pakiety silnika przechodzą na nowy hook w etapie 3; to zmiana API
   pakietów natywnych (pakiet z SDK, który używa `onServerCreated` do `setPhysics/addSystem`, musi
   przejść na `onInstanceCreated`) — opisana w dokumentacji me.netcode.
2. **C# woła natywne API serwera z `ServerHost*`** (`ServerNet`, `Physics`, `Animation`, `Water`,
   `Terrain` przez `CurrentWorld.NativeHost`). Po etapie 3 `NativeHost` serwera to `MapInstance*`,
   a funkcje `Server*` w `NativeApi` przyjmują instancję. Kod C# gier się nie zmienia.
3. **Teren jest dziś replikowany jako AlwaysRelevant.** Warstwa statyczna (etap 1) to naprawia: teren
   oznaczony `Static` jest wczytywany lokalnie po obu stronach i nie idzie przez sieć. Nowe tereny
   tworzone w edytorze dostają `Static` automatycznie. Stare sceny działają jak dotąd.
4. **Kwantyzacja pozycji ogranicza świat do ±16 km** (`kWorldExtent`). Rendering względem kamery
   (etap 10) nie zmienia formatu sieci; większe mapy wymagałyby pozycji relatywnych do komórki w
   protokole — zapisane jako droga na później razem z `JPH_DOUBLE_PRECISION`.
5. **Fizyka klienta już tworzy ciała ze wszystkich encji z `Collider` w świecie klienta**, także
   lokalnych (`ClientOnly`). Encje statyczne wczytane lokalnie dostają więc kolizję (predykcja) bez
   zmian w me.physics; streaming komórek na kliencie (etap 9) sam ogranicza, ile ich jest.
6. **W silniku nie ma pojęcia "skrypt na encji"** — gameplay to systemy C#, a encje mają tylko dane.
   "Encja bez skryptów" = encja bez komponentów z kodu gry (`Game.*`) i bez komponentów ruchu
   (`RigidBody` nie-statyczny, `CharacterController`). Tak definiuję kandydata na `Static` w edytorze.

---

## 2. Docelowa architektura

```
 proces serwera (ServerHost)
 ├── transport, klienci (połączenie, handshake, epoch), routing pakietów do instancji
 ├── systemy globalne C# (GlobalSystem: czat, party, matchmaking, przenosiny)
 ├── MapRegistry: mapy z Project Settings (polityka, limity, spawn, streaming)
 └── MapInstance × N   (samodzielna jednostka; kiedyś osobny proces)
     ├── World, PhysicsWorld (statyczne kształty współdzielone w obrębie mapy), HostSystem-y
     ├── kontekst C# (ServerContext: systemy z [OnMaps] pasującym do mapy)
     ├── InterestGrid (AOI przyrostowe) + SimulationCells (uśpione komórki, LOD symulacji)
     └── członkowie: klient → stan replikacji (known, historia snapshotów, komendy ruchu, RPC)
```

### 2.1 Warstwa statyczna
* Znacznik `MultiEngine.Static` (pakiet me.netcode, obok `ServerOnly/ClientOnly/AlwaysRelevant`;
  lustro w C# `MultiEngine.Static`).
* Pierwszeństwo: `ClientOnly` > `ServerOnly` > `Static` (encja z `ClientOnly` jest tylko u klientów,
  z `ServerOnly` tylko na serwerze, nawet jeśli ma też `Static`).
* Serwer: wczytuje encje `Static` tylko jeśli mają znaczenie dla symulacji (dziś: `Collider` albo
  `Terrain`; w przyszłości navmesh) — reszta (sama dekoracja) w ogóle nie trafia do pamięci serwera.
  Encje statyczne zachowują id ze sceny, ale nigdy nie trafiają do replikacji ani do siatki AOI.
* Klient: wczytuje lokalnie (nowe id z puli lokalnej) encje `ClientOnly` **i** `Static`. Komponenty
  nieznane klientowi (komponenty tylko serwera) są pomijane bez ostrzeżeń.
* Encja statyczna nie ma tożsamości sieciowej: id po stronie serwera i klienta są różne. Gra nie
  odnosi się do nich przez sieć (to, co ma być interaktywne, nie jest `Static`).
* Edytor: chip „Static” w Inspectorze, ikona w Hierarchy, sugestia dla kandydatów z przyciskiem,
  akcja „Mark selection Static”. Nowe tereny są `Static`. Teksty EN + PL.

### 2.2 AOI przyrostowe, Relevance, uśpione komórki
* `InterestGrid` zastępuje przebudowywany co tick `SpatialGrid`: encja jest w siatce trwale i zmienia
  komórkę tylko przy przekroczeniu granicy. Nowe / usunięte encje i zmiany zestawu komponentów
  wykrywa dziennik zmian strukturalnych `World` (`World::trackStructuralChanges`), więc klasyfikacja
  encji (replikowana? globalna? właściciel?) jest liczona tylko dla zmienionych encji. Pozycje są
  sprawdzane jednym liniowym przejściem po gęstej puli `Transform` (porównanie indeksu komórki).
* Komponent `MultiEngine.Relevance { float radius; }` — promień widoczności per encja
  (0 = `ServerSettings.interestRadius`). Encje z promieniem ≤ domyślnego są w siatce i filtrowane
  własnym promieniem; encje z większym promieniem trafiają do krótkiej listy „szerokich” sprawdzanej
  osobno (żeby zapytania wszystkich graczy nie rosły do największego promienia).
* `SimulationCells`: komórki symulacji (rozmiar `ServerSettings.simulationCellSize`, domyślnie 128 m).
  Komórka jest *aktywna*, gdy w promieniu `wakeRadius` (domyślnie interestRadius + 1 komórka) jest
  widz jakiegoś gracza; inaczej po `sleepDelay` sekundach zasypia. Encje w uśpionych komórkach:
  NPC (`CharacterController` bez właściciela) nie są przesuwane, ciała fizyki są dezaktywowane
  przez Jolt naturalnie. Dla C#: `Simulation.IsAwake(e)`, `Simulation.Lod(e)` (0 = blisko gracza,
  1 = średnio, 2 = daleko/uśpiona), `Simulation.Due(e, interval)` (rzadszy tick daleko od graczy),
  zdarzenie `CellWoke { Cell, SleptSeconds }` do nadrabiania (timery liczone od znaczników czasu
  `Net.Time`). Ustawienia w Project Settings > Network.

### 2.3 MapInstance i ServerHost
* `MapInstance`: World, PhysicsWorld, InterestGrid, SimulationCells, HostSystem-y, listener C#,
  `tick()`, replikacja, członkowie (stan replikacji per klient). Nie zna transportu: wysyła przez
  interfejs `IInstanceHost` (ServerHost), żeby dało się ją przenieść do innego procesu.
* `ServerHost`: transport, połączenia, handshake, epoch, routing wiadomości do instancji klienta,
  tworzenie / zamykanie instancji, przenosiny. API `ServerHost` z dziś (`world()`, `physics()`,
  `addSystem`, …) w etapie przejściowym deleguje do jedynej instancji, a testy regresji replikacji
  sprawdzają, że zachowanie jest identyczne.
* Id encji mogą się powtarzać między instancjami (klient widzi jedną naraz).

### 2.4 Asset mapy i rejestr map
Plik `*.map` (JSON, w `Assets/`, z `.meta` jak inne assety):
```json
{ "version": 1,
  "name": "Dungeon_Crypt",
  "scenes": ["Assets/Scenes/Crypt.scene"],
  "instancing": { "policy": "PerParty", "maxPlayers": 5, "emptyLifetime": 300, "persistent": false },
  "spawnPoints": [ { "name": "Entrance", "position": [0, 0, 0], "yaw": 0 } ],
  "streaming": { "enabled": false, "cellSize": 256, "cellsFolder": "Assets/Maps/Crypt.cells" } }
```
* Polityki: `Shared` (jedna instancja), `Channels` (nowy kanał po przekroczeniu `maxPlayers`),
  `PerParty`, `Personal`, `Manual` (tylko z kodu / okna Instances).
* Project Settings > Maps (`ProjectSettings/Maps.json`): lista map + `defaultMap`. Zastępuje
  `startupScene`. **Migracja**: projekt bez `Maps.json`, który ma `startupScene`, dostaje w pamięci
  mapę domyślną `Main` zrobioną z tej sceny (polityka Shared); plik `.map` powstaje dopiero, gdy
  użytkownik zapisze ustawienia map. Stare sceny ładują się bez zmian. `--scene` serwera dalej działa
  (tworzy mapę ad hoc).
* Build gry: `game.json` dostaje sekcję map; pliki `.map` i komórki idą do `Content/`.

### 2.5 Protokół zmiany mapy
```
serwer → klient  ChangeMap(mapId, instanceId, epoch, mapAsset)   (reliable)
klient           czyści encje zreplikowane, ekran ładowania, wczytuje ClientOnly + Static nowej mapy
klient → serwer  Ready(epoch)                                    (reliable)
serwer           tworzy / przenosi encję gracza w nowej instancji, zaczyna replikację
```
* `epoch` (u32, rośnie przy każdej zmianie) jest w nagłówku każdej wiadomości serwera do klienta
  (Snapshot/Spawn/…) — klient odrzuca pakiety starej instancji; serwer ignoruje Ack/Input ze starym
  epoch. Wersja protokołu rośnie.
* Przeniesienie encji gracza między instancjami przez `saveEntity/loadEntity` (te same komponenty,
  nowe id w nowej instancji), potem `setViewer`.

### 2.6 C# API
* `Maps.Transfer(Player, string map, InstanceSelector selector = default)`, `InstanceSelector`
  (`Any`, `New`, `Id(n)`, `Party(id)`, `Personal`).
* `CurrentWorld.Instance` → `MapInstanceInfo { Map, Id, Name }` (np. „Dungeon_Crypt#2”).
* Zdarzenia `PlayerEntered { Player }` / `PlayerLeft { Player }` (per instancja).
* `[OnMaps("Dungeon_*")]` — system tworzony tylko w instancjach pasujących map (wzorce `*`, `?`).
* `GlobalSystem` — systemy procesu bez `World` (czat, party, matchmaking, przenosiny); własny kontekst
  bez świata. Nazwy: „Instantiate” zostaje dla prefabów, w API używam `MapInstance`.

### 2.7 Komórki (World Partition)
* Mapa ze streamingiem dzieli się na siatkę XZ (`cellSize`, domyślnie 256 m). Komórka `(x, z)` to plik
  `<cellsFolder>/<x>_<z>.cell` w formacie sceny (warstwa statyczna + dynamiczna w jednym pliku,
  rozróżniane znacznikiem `Static`), plus `index.json` (lista komórek, bounding boxy, HLOD).
* Edytor: edycja całej mapy jako jednego `World`; przy zapisie encje są rozdzielane po komórkach wg
  pozycji (encje bez `Transform` i globalne → `global.cell`). Wczytywanie wybranego regionu.
* Serwer: na start wszystkie komórki (kolizje całości); streaming kolizji serwera — później.

### 2.8 Streaming na kliencie
* `CellStreamer`: wokół kamery pierścienie z histerezą — pełne (obiekty + kolizje), uproszczone
  (niższy LOD, bez kolizji), HLOD (jeden połączony mesh na komórkę), horyzont (CDLOD terenu).
  Odczyt plików i parsowanie JSON w wątku w tle, tworzenie encji / upload GPU limitowany budżetem
  na klatkę, budżet pamięci w ustawieniach.
* Roślinność: instancjonowanie GPU (bez encji) — sprawdzę, co jest w me.terrain / renderze.
* Nakładka debug w Game view: wczytane komórki, pamięć, czasy streamingu.

### 2.9 Rendering względem kamery
* `SceneRenderer` liczy macierze modeli względem pozycji kamery (odejmowanie w double po stronie CPU),
  macierz widoku bez translacji. Bez zmian formatu danych; `JPH_DOUBLE_PRECISION` jako opcja CMake
  (`ME_PHYSICS_DOUBLE_PRECISION`, domyślnie OFF) — kod nie zamyka tej drogi.

### 2.10 Równoległość i współdzielenie
* Instancje tickowane w puli wątków (`std::thread` × N, praca = instancje do ticku). Każda instancja
  ma swój `WorldContext` C# (`[ThreadStatic]` Current już to wspiera); dostęp do rzeczy procesowych
  (transport, wysyłka) przez kolejki per instancja, opróżniane przez ServerHost po ticku.
* Puste instancje: tick co `emptyTickDivisor` ticków, po `emptyLifetime` zamykane (chyba że stałe).
* Statyczne kształty fizyki współdzielone w obrębie mapy: cache kształtów Jolt (`RefConst<Shape>`)
  per mapa, przekazywany instancjom.

### 2.11 Podgląd i zarządzanie
* Okno **Maps** (lista map, ustawienia), okno **Instances** (Window > Server): drzewo Proces → Mapa →
  Instancja → Gracze, statystyki (gracze, encje, czas ticka, pamięć), akcje (przenieś gracza,
  utwórz / zamknij / zablokuj instancję, kick). Działa w Play Mode i po podłączeniu do serwera
  dedykowanego przez kanał admina.
* Wybór instancji w Scene view i Hierarchy; Game view pokazuje swojego klienta.
* Play Settings: mapa startowa per klient testowy.
* Mapa komórek w edytorze, widok serwera (komórki aktywne / uśpione, gracze, koszt ticka per region).
* Kanał admina (osobny port, token z pliku / zmiennej środowiskowej), komendy konsoli serwera,
  narzędzia MCP: `list_instances`, `transfer_player`, `create_instance`, `close_instance`.
* Logi i profiler z prefiksem instancji (`[Dungeon_Crypt#2]`).

---

## 3. Etapy

| # | Etap | Zakres |
|---|---|---|
| 1 | Warstwa statyczna | `Static`, ładowanie po obu stronach, pominięcie w replikacji, edytor (chip, ikona, sugestia), teren `Static`, testy |
| 2 | AOI przyrostowe, Relevance, uśpione komórki | dziennik zmian `World`, `InterestGrid`, `Relevance`, `SimulationCells`, C# `Simulation`, testy |
| 3 | MapInstance | wydzielenie z ServerHost, hooki per instancja, NativeApi, testy regresji replikacji |
| 4 | Asset mapy i rejestr | `.map`, `MapRegistry`, polityki, Project Settings > Maps, migracja `startupScene`, build gry |
| 5 | Zmiana mapy | `ChangeMap/Ready/epoch`, przeładowanie mapy na kliencie, przenoszenie gracza, testy |
| 6 | C# API | `Maps.Transfer`, `CurrentWorld.Instance`, `PlayerEntered/Left`, `[OnMaps]`, `GlobalSystem`, docs |
| 7 | Edytor: wiele instancji | PlaySession z instancjami, okna Maps / Instances, wybór instancji, Play Settings per klient |
| 8 | Komórki | format komórek, zapis per komórka w edytorze, wczytywanie regionu, mapa komórek |
| 9 | Streaming klienta | async, pierścienie, HLOD, roślinność, nakładka debug |
| 10 | Rendering względem kamery | macierze camera-relative, opcja CMake dla podwójnej precyzji fizyki |
| 11 | Równoległość | pula wątków, usypianie pustych instancji, współdzielone kształty statyczne |
| 12 | Admin + MCP | kanał admina, konsola serwera, narzędzia MCP, logi / profiler per instancja |

---

## 4. Decyzje i zmiany planu w trakcie

* **Static w me.netcode, nie w core** — `ServerOnly/ClientOnly/AlwaysRelevant` też tam są, a sens
  `Static` dotyczy replikacji.
* **Serwer nie trzyma statycznej dekoracji** (encje `Static` bez `Collider`/`Terrain`) — oszczędność
  pamięci na otwartym świecie; zmienia to wynik `entityCount()` serwera w porównaniu z dziś tylko
  dla scen, które użyją `Static`.
* **Które komponenty serwer potrzebuje na encjach statycznych, deklarują pakiety**: nowa flaga
  `ComponentDesc::serverStatic` (`ComponentRegistry::setServerStatic`), ustawiona dla `Collider`
  (me.physics), `Terrain` (me.terrain) i `WaterSurface` (me.water, pływanie). me.netcode nie zna
  nazw komponentów innych pakietów.
* **Wczytywanie scen**: `withoutClientOnly` / `loadClientOnlyEntities` zastąpione przez
  `serverPart(scene, registry)` i `loadClientPart(world, scene)` (+ `sceneLayer(entity)`).
* **Kandydat na Static w edytorze**: ma `Transform` i `Model`/`Collider`/`Terrain`, nie ma
  komponentów gry (spoza `MultiEngine.*`), `CharacterController`, kamery, ruchomego `RigidBody` ani
  komponentów z polami Unreliable (poza `Transform`).
* **Etap 2 — AOI**: `SpatialGrid` usunięty, zastąpiony przez `InterestGrid` (encje trwale w komórkach,
  zmiana komórki tylko przy przekroczeniu granicy, promień per encja w elemencie siatki). `World`
  dostał `trackStructuralChanges/takeStructuralChanges` (tworzenie, usuwanie, dodanie/usunięcie
  komponentu, zmiana właściciela) i `forEachWith` (iteracja po gęstej puli). ServerHost trzyma indeks
  replikowanych encji (`Grid` / `Wide` / `Global` + właściciel) i przelicza go tylko dla zmienionych
  encji; promienie `Relevance` są sprawdzane osobnym przejściem po puli `Relevance` (to zwykłe pole),
  pozycje — jednym przejściem po gęstej puli `Transform`.
* **Etap 2 — uśpione komórki**: `SimulationCells` (me.netcode), ustawienia w Project Settings >
  Network (`sleepCells`, `simulationCellSize`, `sleepDelay`, `farTickInterval`). Serwer nie przesuwa
  NPC (`CharacterController` bez gracza) w uśpionych komórkach; C# dostaje `Simulation.Lod/LodAt/
  IsAwake/ShouldTick` i zdarzenie `CellWoke` przez `NativeApi` v11 (`serverSimulationLod`). Ciała
  fizyki (Jolt) usypiają się same — bez zmian w me.physics. Usypianie jest domyślnie włączone; komórki
  bez graczy śpią od startu serwera (pierwsze `CellWoke` ma `SleptSeconds` = czas od startu).

* **Etap 3 — MapInstance**: `me/replication/MapInstance.h`: World, fizyka, systemy natywne, listener
  (kod gry), `InterestGrid`, `SimulationCells`, członkowie (stan replikacji per gracz). Wysyła tylko
  przez `IInstanceHost` (`send`, `kick`). `ServerHost`: transport, połączenia, handshake, routing
  Ack/Input/RPC do instancji gracza, `createInstance` / `closeInstance` (gracze dostają kick) /
  `closeAllInstances` (zamknięcie procesu, bez kicków), `defaultInstance()` (tam trafiają nowi gracze),
  `setInstanceCallbacks(setup, teardown)` — proces (PlaySession, serwer dedykowany) przygotowuje w nim
  instancję: hooki pakietów, scena, listener, `start()`. Typ id: `MapInstanceId` (nie `InstanceId`:
  ta nazwa jest już w me.audio).
* **API dla pakietów**: `NetcodeHooks::onInstanceCreated/onInstanceDestroyed(MapInstance&)` (fizyka,
  animacja, woda przeszły z `onServerCreated`), `IGameModule::createServerListener(MapInstance&)`;
  `kPackageAbiVersion` 4 → 5. Uchwyt serwera w `NativeApi` i w eksportach pakietów (`CurrentWorld.NativeHost`)
  to teraz `MapInstance*` — sygnatury bez zmian, kod C# gier bez zmian.
* **Regresja**: test „replication regression” porównuje bajty, snapshoty i encje deterministycznej sesji
  (demo natywne, 3 klientów, 60 ms) z liczbami zmierzonymi przed podziałem — identyczne. Przy jitterze i
  utracie pakietów liczby się różnią, bo gracze są teraz w mapie po `ClientId` (wcześniej po
  `ConnectionId`), więc kolejność wysyłki — a z nią losowania symulowanej sieci — jest inna; zbieżność
  replikacji w takiej sieci sprawdza dalej `testReplicationConverges`.
* **Edytor** pokazuje w Play Mode `EditorApp::viewedInstance()` (na razie domyślną instancję; wybór w etapie 7).

* **Etap 4 — decyzje użytkownika** (zapytany, bo to format plików projektów): mapy jako pliki `.map` w
  `Assets/` (asset z id, `AssetType::Map`) + `ProjectSettings/Maps.json` (`maps`: lista id, `defaultMap`);
  migracja `startupScene` **w pamięci** (projekt bez sekcji Maps dostaje mapę "Main" ze sceny startowej,
  nic nie jest zapisywane, `startupScene` zostaje w `.meproject` dla starszych edytorów); mapa nazywa
  się jak plik (`Dungeon_Crypt.map` → "Dungeon_Crypt").
* **Etap 4 — kod**: `me/maps/Maps.h` (me.netcode): `MapDefinition` (format pliku, clamp wartości),
  `MapSettings`, `MapRegistry` (wczytanie przez `AssetDatabase`, migracja, mapy ad hoc), `loadMapScenes`.
  `ServerHost::setMaps` / `placeFor(map, client, group)` — polityki Shared / Channels (limit, domyślnie
  100) / PerParty (`group` = drużyna; bez drużyny drużyna jednoosobowa) / Personal / Manual, blokada
  instancji (`setLocked`), zamykanie pustych po `emptyLifetime` (mapy `persistent` nigdy; domyślnie
  `persistent = true`). Nowi gracze → `placeFor(defaultMap)`. Serwer dedykowany: `--map`, `--scene` jako
  mapa ad hoc; instancja mapy domyślnej Shared/Channels startuje od razu. `GameRuntime::maps()` (serwer i
  klient). `PlaySettings`: `maps` (`PlayMap`: definicja + sceny jako JSON) i `startMap` zamiast `sceneJson`;
  edytor gra mapą otwartej sceny (z niezapisanymi zmianami) albo mapą ad hoc z samej sceny.
* **Etap 4 — edytor**: Project Settings > Maps (lista, nowa mapa z otwartej sceny, dodanie istniejącego
  `.map`, sceny, zasada, limity, czas życia, punkty startowe, streaming), inspektor assetu `.map`, "Set as
  startup scene" ustawia pierwszą scenę mapy domyślnej (projekt sprzed map: `startupScene`), nowe
  projekty dostają `Assets/Maps/Main.map` od razu. Okno Maps (etap 7) użyje tej samej strony.
  Klient do etapu 5 ładuje zawsze część kliencką mapy domyślnej (protokół zmiany mapy przyjdzie w etapie 5).

* **Etap 5 — protokół 3**: `Welcome` (id, tickRate) → `ChangeMap(epoch, nazwa mapy, id assetu, id instancji,
  tick instancji)` → klient: usuwa encje zreplikowane (`onEntityDespawned`), czyści stan replikacji i
  predykcji, podmienia część kliencką mapy (`ClientHost::setMapLoader`; ta sama mapa = bez przeładowania),
  `onMapChanged` → `Ready(epoch)` (w kolejce niezawodnej po RPC dla starej mapy, które serwer odrzuca).
  Pierwsze wejście do gry to ten sam przebieg (epoch 1). `Epoch` jest pierwszym rekordem każdego pakietu
  zawodnego w obie strony; niezawodne są uporządkowane, więc go nie potrzebują. `ClientHost::mapReady()`
  (ekran ładowania w kliencie gry: do pierwszego stanu nowej instancji albo 1 s).
* **Etap 5 — przenosiny**: `ServerHost::transfer(gracz, mapa, grupa, spawn)` / `transferTo(gracz, instancja,
  spawn)`. Encja gracza = jego viewer, jeśli gracz jest jej właścicielem: `onPlayerLeft` (encja jeszcze
  istnieje) → `saveEntityTree` (encja i wszystko, co do niej przypięte przez `Attachment`) + `destroy` → po `Ready`:
  `loadPrefabEntities` (nowe id, `Attachment::parent` przepięte na nowe), właściciel, punkt spawnu
  (pusty = pierwszy; mapa bez punktów = pozycja bez zmian) → `MapInstance::arrive` → `onPlayerEntered(gracz,
  encja)`. Pierwsze wejście → `onClientConnected` jak dotąd. Rozłączenie w trakcie przenosin gubi niesioną
  encję (gra może ją zapisać w `onPlayerLeft`). Test „replication fingerprint” ma nowe liczby (wejście czeka
  na Ready, rekord epoch).
* **Etap 6 — C# API**: `Maps.Transfer(player, mapa, InstanceSelector.ByPolicy | Party(id) | Exactly(instancja),
  spawnPoint)`, `Maps.Instances / Open / Close / SetLocked / GetSpawnPoint / Current`, `CurrentWorld.Instance`
  (`MapInstanceInfo`: mapa, id, gracze, blokada, grupa) i `CurrentWorld.IsGlobal`; zdarzenia `PlayerEntered`,
  `PlayerLeft` (emitowane natywnie przez `MapInstance`) i `MapChanged` (klient); `ServerSystem.OnPlayerArrived` /
  `OnPlayerLeaving` (synchronicznie — zdarzenia są odroczone, a encja przenoszonego gracza znika od razu);
  `[OnMaps("Dungeon_*")]` (`*`, `?`, bez rozróżniania wielkości liter): system serwera nie powstaje w innych
  mapach, system klienta działa tylko na pasujących mapach (sprawdzane w `ForEach`, handlerach RPC i zdarzeń).
* **Etap 6 — systemy globalne**: `GlobalSystem` + `GlobalNet` (gracze procesu, wysyłka do gracza w dowolnej
  mapie, kick). Natywnie: `IProcessListener` w `ServerHost` (start, tick przed instancjami, połączenie po
  handshake, rozłączenie, każde RPC — instancja gracza też je dostaje) i świat procesu (`processWorld()`, nigdy
  nie replikowany; opis zadania mówił „bez World” — świat jest potrzebny dla zdarzeń i stanu systemów
  globalnych, ale nie zawiera encji map). `CurrentWorld.NativeHost` w kodzie globalnym = 0 (pakiety
  natywne sprawdzają pusty host); `IsServer` = true (np. `Db` działa).
* **Etap 6 — granica instancji**: `IInstanceHost` rozszerzony o usługi procesu (`transfer`, `transferTo`,
  `instanceSummaries`, `openInstance`, `closeInstance`, `setLocked`, `mapDefinition`, `clients`, `sendRpcTo`):
  instancja nadal zna proces tylko przez ten interfejs. `NativeApi` v12, eksporty `CreateGlobalWorld`,
  `PlayerMoved`. Nazwa kontekstu serwera w logach to nazwa instancji ("Dungeon_Crypt#3").
* **Etap 7 — edytor**: wybór instancji serwera w menu świata Hierarchy i (nowym) w pasku Scene view
  (`viewedInstanceId_`; Inspector pokazuje encje wybranej instancji, Game view dalej swojego klienta). Okna
  Window > Server > **Maps** (ta sama strona co Project Settings > Maps) i **Instances** (Proces → Mapa →
  Instancja → Gracze: gracze, encje, obudzone komórki, czas ticka, pamięć; akcje: pokaż, zablokuj, zamknij,
  nowa instancja, przenieś gracza, kick) — na razie dla serwera trybu Play; serwer dedykowany przez kanał
  admina w etapie 12. Play Settings: mapa startowa per klient ("Map" albo "Map#2" — druga instancja,
  otwierana w razie potrzeby; `PlaySettings::clientStartMaps`, `ServerHost::setJoinPlacement`); klient wczytuje
  wcześniej swoją mapę startową. `MapInstance::Stats` ma czas ticka, `World::approximateBytes()` pamięć.
* **Etap 8 — komórki**: `me/maps/MapCells.h`: `<mapa>.cells/` obok pliku `.map` (`MapDefinition::cells`,
  ustawiane przez `MapRegistry`), `global.cell` + `x_z.cell` (format sceny) + `index.json` (rozmiar komórki,
  liczba encji i granice per komórka). Do części globalnej trafiają encje bez `Transform`, z `AlwaysRelevant`,
  z komponentem `alwaysRelevant` (teren, słońce, woda) oraz kamera / UI / słuchacz audio (rzeczy klienta całej
  mapy). `AssetDatabase` pomija foldery `*.cells` (to dane mapy, nie assety: bez `.meta`). Serwer
  (`loadMapScenes`) ładuje sceny mapy i wszystkie komórki.
* **Etap 8 — edytor**: `EditScene::loadCells(folder, cellSize, region)` — komórki (wszystkie albo region) jako
  jedna edytowana scena; `saveFile` zapisuje per komórka (puste komórki z regionu znikają, encja przeniesiona
  do niewczytanej komórki jest dopisywana do jej pliku), "Save As" zapisuje zwykłą scenę. W Project Settings >
  Maps (i oknie Maps) przy mapie streamingowej: mapa komórek (komórki z encjami, wczytane podświetlone,
  zaznaczanie regionu przeciąganiem), "Edit all cells", "Edit the region", "Add the open scene to the cells".
  Tryb Play używa niezapisanego stanu edytowanych komórek (+ komórki spoza regionu z dysku).
* **Etap 9 — streaming klienta**: `me/maps/CellStreamer.h` (me.netcode): pierścienie Full (z kolizjami, do
  predykcji) / Reduced (bez `Collider`) / Hlod / nic, z histerezą; odczyt i parsowanie w wątku roboczym
  (najbliższe najpierw, nieaktualne zamówienia odrzucane po numerze generacji), tworzenie encji na wątku
  klienta z limitem `entitiesPerFrame`, stary poziom komórki zostaje do skompletowania nowego; budżet pamięci
  (szacunek z rozmiaru JSON): zamówienia tylko w granicach budżetu, powyżej — najdalsze komórki wypadają.
  Źródła: folder (`cellsFromFolder`, build) albo pamięć (`cellsFromMemory`, tryb Play z niezapisanymi zmianami:
  `PlayMap::cells`). Klient wczytuje od razu sceny mapy i `global.cell`, resztę streamuje
  (`ClientHost::setCellStreamer`, środek = kamera o najwyższym priorytecie albo własna postać; `MapLoader`
  dostaje `ClientHost&`). Serwer dalej trzyma wszystkie komórki.
* **Etap 9 — HLOD**: "Build HLODs" w sekcji komórek: statyczne modele komórki → jeden mesh (wierzchołki
  względem środka komórki, kolor z tint) uproszczony klasteryzacją wierzchołków (krok = rozmiar komórki / 64)
  → `Library/Imported/<id>.mesh` (id stałe per komórka; build gry i tak kopiuje wszystkie `.mesh`), id w
  `index.json` (`hlod`; zapis komórek zachowuje id, trzeba przebudować po zmianach). Impostory na horyzoncie
  nie są zrobione — horyzont pokrywa teren CDLOD (globalny).
* **Etap 9 — roślinność**: komponent `Foliage` (me.rendering, lustro w C#) + plik `.foliage`
  (`AssetType::Foliage`): instancje jednego mesha bez encji; `WorldView` zamienia je na DrawItem-y, które
  renderer i tak łączy w jedno instancjonowane wywołanie (odcięcie po `maxDistance` od aktywnej kamery,
  cache plików z odświeżaniem). W edytorze Hierarchy → "Convert to Foliage". Rozmieszczanie pędzlem na
  terenie — na później.
* **Etap 9 — nakładka**: `render::drawStreamingOverlay` (nagłówek w me.render.universal): komórki wokół kamery
  per poziom, ładowane, pamięć, czasy; klient gry F3, edytor Play Settings > Streaming overlay.
* **Etap 10 — zmiana planu (rendering względem kamery)**: zamiast przeliczać macierze każdego modelu względem
  kamery w double, `SceneRenderer::render` przesuwa całą klatkę o **origin renderowania** — pozycję kamery
  zaokrągloną do 1000 m na płaszczyźnie XZ (wysokość zostaje). Powody: pozycje w silniku są i tak floatami
  (`Vec3`, `SceneInstance::position`), więc double na CPU nic by nie dał; odjęcie wielokrotności 1000 m jest
  dokładne, a bliskie kamery wierzchołki trafiają do GPU jako małe liczby (precyzja shaderów i głębi); stały
  origin między krokami nie psuje TAA/motion vectorów, a krok 1000 m nie przesuwa linii siatki edytora.
  Przesunięcie origin czyści poprzednie macierze instancji (jak cięcie kamery). Przy origin 0 (mapy do ~500 m)
  ścieżka jest dokładnie ta sama co wcześniej. Przesuwane: macierz widoku, pozycja kamery, DrawItem-y, światła,
  objętości mgły, woda, teren. Efekty VFX trzymają cząstki w świecie (żyją dłużej niż krok origin), więc ich
  shadery same odejmują `meFrame.origin` (środek cząstki, ślady, światła cząstek, kolizje z głębią, sortowanie).
  Szumy terenu, wody (ocean), mgły i chmur liczone są od pozycji w świecie (`meAbsoluteWorld`), więc nie skaczą.
  W Shader Graph "World" = przestrzeń renderu (camera-relative: względem kamery), "Absolute World" = świat
  (`Position` i `Transform` dodają origin). Opcja CMake nazywa się `ME_PHYSICS_DOUBLE_PRECISION` (OFF, włącza
  `DOUBLE_PRECISION` Jolta = `JPH_DOUBLE_PRECISION`); nie jest włączona ani budowana w CI. Test render_tests:
  ta sama scena 50 km od środka daje ten sam obraz.
* **Etap 11 — równoległe instancje**: `ServerHost::tick` tickuje instancje w puli wątków (`ServerSettings::instanceThreads`,
  w projekcie Network > Map instances; 0 = rdzenie CPU, 1 = po kolei; wątek wywołujący też pracuje). Zamiast
  kolejek wysyłki per instancja z planu: **wszystko, o co instancja prosi proces** (pakiety, transfer, transferTo,
  openInstance, closeInstance, setLocked, kick, sendRpcTo) trafia w trakcie ticku do kolejki tej instancji i jest
  wykonywane po tickach wszystkich, instancja po instancji. Dzięki temu w trakcie ticku stan procesu się nie
  zmienia (odczyty — listy instancji, gracze, mapy — są bezpieczne z każdego wątku), a wynik nie zależy od liczby
  wątków (test: 4 instancje, 1 i 4 wątki → te same bajty u klientów). Zmiana semantyki: transfer z systemu
  serwerowego zwraca "przyjęto" (gracz i mapa istnieją), przeniesienie następuje po ticku; jeśli wtedy się nie
  uda (Manual bez otwartej instancji), jest logowane. `openInstance` w trakcie ticku od razu rezerwuje id
  (atomowo), instancja powstaje po ticku — id instancji otwartych w tym samym ticku przez różne instancje
  mogą zależeć od kolejności wątków. Wyjątek C++ z ticku instancji jest logowany, nie zabija procesu.
* **Etap 11 — puste instancje**: instancja bez graczy tickuje co `emptyTickInterval` ticków (Network > Empty
  instance tick interval, domyślnie 4; w `ServerSettings` domyślnie 1, żeby biblioteka bez ustawień działała jak
  wcześniej), rozłożone po id. Jej czas (tick, `time()`) płynie wolniej — świadoma decyzja zamiast ticku z
  większym krokiem (fizyka i predykcja zakładają stały krok). Zamykanie po `emptyLifetime` już było (etap 4).
* **Etap 11 — współdzielona fizyka statyczna**: w kodzie już były współdzielone w całym procesie (lepiej niż "per
  mapa" z planu) kształty mesh i height field (cache po pliku kolizji, z mutexem). Doszedł cache prymitywów
  (box / sphere / capsule po rozmiarze i skali, limit 4096), więc identyczne kolidery wszystkich instancji mapy
  mają jeden kształt Jolt. Wspólny `JobSystemThreadPool` dostał więcej barier (256) i zadań, bo kilka światów
  fizyki robi `Update` naraz (każdy ma własny `TempAllocator`).
* **Etap 11 — C#**: statyczne słowniki czytane w trakcie ticku (`EventRouter`, `ComponentTypes`, nazwy
  profilera, rejestr światów w `Bootstrap`) są współbieżne; `WorldContext.Current` już był `[ThreadStatic]`.
  Dokumentacja: kod systemów serwerowych nie powinien dzielić pól `static` między instancjami bez blokady.
* **Etap 12 — admin**: `me/replication/ServerAdmin.h` (me.netcode): komendy jako JSON (`status` / `list_instances`,
  `transfer_player`, `create_instance`, `close_instance`, `lock_instance`, `kick`, `help`) wykonywane na wątku
  serwera między tickami — jedno źródło dla trzech wejść: konsoli serwera dedykowanego (stdin, czytany w osobnym
  wątku: `status`, `transfer 3 #4`, `open Arena`, `close #4`, `lock`/`unlock`, `kick`, `quit`), kanału admina i
  edytora. Kanał admina to HTTP (`POST /admin` z komendą, `GET /admin` = status) na osobnym porcie
  (`--admin-port`, `--admin-bind` domyślnie 127.0.0.1) z tokenem `Authorization: Bearer`: `ME_ADMIN_TOKEN`, inaczej
  plik `admin.token` obok serwera (`--admin-token-file`), a gdy brak obu — losowy token zapisany do tego pliku.
  Zamiast nowego protokołu na ENet: HTTP, bo działa z curl i skryptami, a edytor miał już serwer HTTP (MCP) —
  przeniesiony z `editor/src/mcp` do me.netcode (`me/net/HttpServer.h`, adres nasłuchu jako parametr) i uzupełniony
  o prostego klienta `httpRequest` (z limitem czasu na połączenie i odpowiedź). Bez TLS: domyślnie tylko localhost;
  przy `--admin-bind 0.0.0.0` token idzie otwartym tekstem (do sieci zaufanej / tunelu) — zapisane w dokumentacji.
* **Etap 12 — edytor**: okno Instances rysuje status w formacie admina z dwóch źródeł: trybu gry (bezpośrednio) albo
  serwera dedykowanego (adres, port, token trzymany tylko w pamięci; zapytania w tle, status co sekundę, komendy
  w kolejce). Narzędzia MCP `list_instances`, `transfer_player`, `create_instance`, `close_instance` (nazwy z
  zadania, bez prefiksu obszaru) działają na serwerze, który pokazuje okno (dedykowany, gdy połączony i wybrany albo
  gdy tryb gry nie działa).
* **Etap 12 — logi i profiler**: `LogContext` (core) — prefiks wątku `[Mapa#2] ` dla wszystkiego, co loguje kod
  instancji (tick, RPC, wejście/wyjście graczy, start); wiadomości C#, które już zaczynają się od tej nazwy, nie
  dostają jej drugi raz. Strefa profilera ticku instancji nazywa się `[Mapa#2] tick`.

---

## Postęp

- [x] 1. Warstwa statyczna
- [x] 2. AOI przyrostowe, Relevance, uśpione komórki
- [x] 3. MapInstance
- [x] 4. Asset mapy i rejestr
- [x] 5. Zmiana mapy
- [x] 6. C# API
- [x] 7. Edytor: wiele instancji
- [x] 8. Komórki
- [x] 9. Streaming klienta
- [x] 10. Rendering względem kamery
- [x] 11. Równoległość
- [x] 12. Admin + MCP
