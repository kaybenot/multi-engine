# Poprawki edytora i renderera (listopad 2026)

Osiem poprawek zgłoszonych po pracy z projektem `MultiShowcase`: ładowanie projektu, siatka edytora,
placeholdery, wartości domyślne `Model`, motyw, grupy komponentów, chmury i wspólne undo. Każdy punkt
to osobny etap i osobny commit („Poprawki edytora, etap N: …”), po którym `build.bat test` przechodzi,
a edytor, `MultiShowcase` i tryb gry (serwer + klienci) działają.

Zrzuty „przed / po”: [editor-fixes-2026-11/](editor-fixes-2026-11/). Pomiary w buildzie Debug
(`build.bat`), RTX 3070, projekt `MultiShowcase` (scena startowa `Hub.scene`, 87 encji), chyba że
napisano inaczej.

---

## Etap 1 — otwieranie projektu bez zawieszania okna

### Stan wyjściowy (sprawdzony w kodzie i zmierzony)

`EditorApp::openProject` robił wszystko po kolei na wątku głównym, a przy `--project` jeszcze przed
pokazaniem okna. Pomiar każdego kroku (tymczasowe logi czasu w `openProject` i w pętli `main.cpp`):

| Krok | Ciepły start | Zimny start (kopia projektu bez `Library/`) |
|---|---:|---:|
| `Project::load` + `closeProject` | 4 ms | 3 ms |
| `assets_.open` (skan `Assets/`, `Audio/`, pliki `.meta`) | 350–400 ms | 330 ms |
| `loadPackages` (biblioteki edytora pakietów) | 55–72 ms | 61 ms |
| `writeEngineProps`, `refreshAiFiles`, `ensureEditorScriptsProject`, `buildOutdatedPackages` | 6 ms | 6 ms |
| `refreshAssets` (`refresh` + importery pakietów) | 400–500 ms | **22 957 ms** |
| `loadManagedModule` (.NET, typy, narzędzia, rozszerzenia C#) | 170–190 ms | 149 ms |
| `openScene` | 40–65 ms | 66 ms |
| `codeEditor_.openProject`, `checkRecovery`, sprawdzenie skryptów | 15 ms | 12 ms |
| **Razem, jedna zablokowana klatka** | **1,0–1,2 s** | **23,6 s** |

Po otwarciu kolejne klatki: 330–480 ms (pierwsze rysowanie całego edytora: UI 178 ms, render 144 ms),
200 i 420 ms (wczytywanie meshy, tekstur, materiałów: łącznie ok. 40 ms, reszta to pierwsze
rysowanie), a potem co 3 sekundy skok UI o 120–220 ms. Ten ostatni to okno Project:
`checkProjectLayout` (sprawdzanie układu plików projektu) liczone co 3 s na wątku głównym.

Przy zimnym starcie okno było zablokowane 23,6 s, więc Windows oznaczał je jako „Nie odpowiada”.

### Co zrobione

* **`EditorTask`** (`editor/include/me/editor/EditorTask.h`, `editor/src/EditorTask.cpp`): ogólne zadanie
  z listą kroków. Krok `Worker` działa w wątku w tle, krok `Main` na wątku głównym kawałkami (`More`:
  jeszcze raz w tej klatce, jeśli starczy budżetu; `Wait`: w następnej klatce). `pump(budżet)` raz na
  klatkę, postęp ważony, bieżący krok, notatki, błąd (`fail` albo wyjątek), anulowanie na granicy kroku
  (kroki oznaczone jako nieprzerywalne kończą się przed anulowaniem), czasy kroków i najdłuższy kawałek.
* **Otwieranie projektu jako zadanie** (`editor/src/ProjectOpen.cpp`):

  | Krok | Gdzie | Uwagi |
  |---|---|---|
  | Zamykanie poprzedniego projektu | główny | `closeProject`, `Project` wczytany wcześniej (szybki odczyt `.meproject`, błąd od razu) |
  | Skanowanie assetów | tło | `AssetDatabase::open`; wątek główny w tym czasie nie dotyka bazy |
  | Wczytywanie pakietów | główny, kawałki | jedna biblioteka edytora na kawałek (`beginLoadPackages` / `loadEditorPackage` / `endLoadPackages`) |
  | Importowanie assetów | tło | `refresh` + `importAssetsWork` pakietów, które na to pozwalają |
  | Aktualizacja zaimportowanych | główny, kawałki | `assetsImported` (albo cały `importAssets` pakietu bez podziału), jeden pakiet na kawałek |
  | Wczytywanie C# | tło | `ManagedModule::load` (start .NET, assembly gry) i odczyt JSON sceny startowej |
  | Rejestracja typów C# | główny, 3 kawałki | typy, narzędzia `[EditorTool]`, rozszerzenia edytora |
  | Otwieranie sceny | główny, 2 kawałki | `EditScene::loadData` z JSON-a przeczytanego w tle; potem serwer języka i sprawdzenie skryptów |
  | Przygotowanie widoku sceny | główny, czeka klatki | edytor rysuje się już pod ekranem ładowania, aż renderer wczyta meshe i tekstury (`loadingAssets() == 0`, co najmniej 3 klatki, limit 20 s) |

* **Ekran ładowania**: modal na całe okno (kolory i czcionka z motywu, pasek w kolorze akcentu): nazwa
  projektu, pasek postępu, nazwa kroku, 6 ostatnich linii logu, przycisk Anuluj (wyszarzony w krokach
  nieprzerywalnych), przy błędzie komunikat i „Wróć do Huba”. Tytuł okna: „Otwieranie …”. Do końca
  ładowania nie działają menu, skróty, okna, upuszczanie plików, odświeżanie po powrocie fokusu ani
  dialogi systemowe; wywołania narzędzi MCP czekają w kolejce. To samo przy otwieraniu z Huba, z
  `--project` (zadanie startuje w `init`, okno pokazuje się od razu), z menu, nowego projektu i klonu.
  `project_open` / `project_create` (MCP) odpowiadają po zakończeniu zadania.
* **Importery w tle**: `EditorPackage::importsOnWorker()`, `importAssetsWork()`, `assetsImported()`.
  Rozdzielone w pakietach silnika: `me.modelimport.assimp`, `me.modeler` (`compileFiles` bez renderera),
  `me.shadergraph` (tekstury, grafy), `me.vfx`. Zmiana układu klasy: `kPackageAbiVersion` = 6.
* **Renderer: meshe i tekstury w tle** (`SceneRenderer::setAsyncLoading`, włączone w edytorze): jeden
  wątek czyta pliki `.mesh` / `.tex`, wątek główny wgrywa wyniki na początku `render()` (budżet 4 ms na
  wywołanie). Mesh w drodze: `meshFor` zwraca `kMeshLoading`, element się nie rysuje (bez fallbacku,
  bo to nie błąd). Tekstura w drodze: wartość domyślna właściwości, po wczytaniu materiały odświeżają
  zestawy tekstur. Po nowych meshach czyszczona jest pamięć podręczna cieni. Unieważnienie assetu w
  trakcie odczytu odrzuca wynik (bilet na asset), `invalidateAllAssets` (zamknięcie projektu) czeka
  na bieżący odczyt.
* **Okno Project**: `checkProjectLayout` co 3 s w wątku w tle (`std::async`), wynik odbierany w
  klatce.

### Pomiary po zmianie

Ciepły start (`Project opened in …` z logu):

| Krok | Gdzie | Czas | Najdłuższy kawałek |
|---|---|---:|---:|
| Zamykanie poprzedniego projektu | główny | 1 ms | 1,2 ms |
| Skanowanie assetów | tło | 488 ms | — |
| Wczytywanie pakietów | główny | 121 ms | 42 ms |
| Importowanie assetów | tło | 613 ms | — |
| Aktualizacja zaimportowanych | główny | 3 ms | 3 ms |
| Wczytywanie C# | tło | 163 ms | — |
| Rejestracja typów C# | główny | 85 ms | 79 ms (`rebuildTypes`) |
| Otwieranie sceny | główny | 51 ms | 29 ms |
| Przygotowanie widoku sceny | główny | 458 ms | — |
| **Razem** | | **2,0 s, okno cały czas rysuje** | **79 ms** |

Zimny start: 32,9–34,7 s (import 31–33 s w tle), najdłuższy kawałek na wątku głównym 60–69 ms.
Klatki ekranu ładowania w trakcie importu: zwykle poniżej 50 ms, pojedyncze 80–160 ms (prezentacja
klatki, gdy importery zajmują wszystkie rdzenie); okno ani razu nie przestało odpowiadać. Import w
tle trwa dłużej niż wcześniej w jednej klatce (23 s), bo wątek główny w tym czasie rysuje, a build
Debug importerów konkuruje z nim o procesor.

Pierwsza klatka całego edytora (pod ekranem ładowania): 188 ms (UI 46 ms, render 141 ms: pierwsze
utworzenie celów i pipeline'ów wszystkich przejść). Skoki UI co 3 s zniknęły (okno Project 12–30 ms).

Zmierzone tylko w Debug; w Release wszystkie czasy na wątku głównym są kilkukrotnie krótsze.

### Gdzie warto użyć `EditorTask` (nie przerobione w tym etapie)

* Odświeżanie assetów po powrocie fokusu (`onFocusGained` → `refreshAssets`): 0,5–0,8 s w Debug dla
  MultiShowcase (skan plików). Patrz „Otwarte sprawy”.
* Otwieranie dużej sceny i komórek mapy streamingowej (`openScene`, `openCells`), dodawanie sceny do
  komórek (`addSceneToCells`), budowa HLOD (`buildHlods`).
* Import plików przeciągniętych z Eksploratora (`importAssetFiles` → `refreshAssets`).
* Bake terenu i navmesha w pakietach (dziś osobne wątki z własnym paskiem stanu).

### Test

`editor_tools_tests`, „editor tasks, opening a project without a window”: kroki główne kawałkami,
krok w tle na innym wątku, `Wait` oddaje klatkę, postęp i czasy, błąd i wyjątek zatrzymują zadanie,
anulowanie czeka na koniec kroku nieprzerywalnego; potem nowy projekt z szablonu otwierany bez okna
tymi samymi krokami, które nie rysują (plik projektu, skan assetów w tle, refresh i odczyt sceny w
tle, `EditScene::loadData` na „wątku głównym”). Pełna ścieżka w edytorze sprawdzona przez MCP na
MultiShowcase (ciepły i zimny start) i zrzut ekranu ładowania.

---

## Etap 2 — siatka edytora bez z-fightingu

### Stan wyjściowy

Siatka (`SceneRenderer`, przebieg „Grid” po obiektach nieprzezroczystych; `gridVS` / `gridPS` w
`packages/me.render.universal/shaders/scene.slang`) to czworokąt w płaszczyźnie y = 0 rysowany z testem
głębokości `LessOrEqual`, bez zapisu. Sprawdzone w kodzie:

* konwencja głębokości: zwykłe Z (czyszczenie do 1, porównanie `LessOrEqual`), bufor `D32Float`,
  kamera edytora `zNear` 0,1 m, `zFar` 4000 m: precyzja daleko od kamery jest słaba (krok bufora przy
  1 km to ok. 0,6 m w odległości liniowej);
* siatka dostawała macierz **bez** jittera TAA (`view.viewProj()`), a meshe z jitterem: przy TAA te
  same punkty płaszczyzny lądowały w innych miejscach piksela, więc głębokość siatki i meshu na y = 0
  różniła się co klatkę o nachylenie razy przesunięcie jittera; to główne źródło migania z TAA;
* bez TAA powierzchnia na y = 0 miała tę samą głębokość co siatka z dokładnością do zaokrągleń
  (inne trójkąty: czworokąt siatki o boku 2 × 400 m, małe trójkąty meshu), więc wygrywał to jeden, to
  drugi;
* gęste linie daleko i przy patrzeniu wzdłuż płaszczyzny dawały morę (wygaszanie było tylko z
  odległością).

### Rozwiązanie i uzasadnienie

Wybrany kierunek: **siatka sama porównuje się z głębokością sceny z tolerancją w przestrzeni
liniowej**, ale bez czytania bufora głębokości w shaderze. Fragment siatki liczy swoją odległość od
kamery `d`, przesuwa punkt wzdłuż promienia kamery o tolerancję
`t = 2·10⁻⁴·d + 0,75·fwidth(d)` (błąd względny rosnący z odległością + nachylenie głębokości w tym
pikselu, czyli kąt patrzenia), zapisuje głębokość przesuniętego punktu przez `SV_Depth` i nigdy mniej
niż 16 kroków bufora `D32Float` ponad własną głębokość (daleko od kamery to ten składnik decyduje).
Sprzętowy test głębokości robi resztę: powierzchnia w płaszczyźnie siatki albo tuż pod nią (w
granicach `t`) zawsze wygrywa, obiekty nad płaszczyzną zasłaniają siatkę jak dotąd, a obiekty
przechodzące przez y = 0 przecinają ją tam, gdzie przechodzą (przesunięte o `t`, niewidoczne z bliska).

Dlaczego nie odczyt głębokości sceny w shaderze: wymagałby kopii bufora głębokości (z MSAA: resolve),
dodatkowego zestawu zasobów dla przebiegu siatki i osobnej ścieżki na WebGPU (bufor głębokości nie
może być jednocześnie celem i teksturą). `SV_Depth` jest już używane przez `msaa.slang`, działa na
Vulkan Full, Compat i WGSL, z MSAA (jedna głębokość fragmentu dla wszystkich jego próbek, test na
próbkach) i nie zależy od konwencji Z (głębokość liczona tą samą macierzą co rasteryzacja). Zwykły
depth bias (`depthBiasConstant` / slope) działa w jednostkach bufora, których wartość liniowa zmienia
się z kwadratem odległości, więc albo nie pomaga daleko, albo przykrywa siatkę z bliska.

TAA: siatka dostaje teraz tę samą macierz z jitterem co meshe (`frameViewProj_`), więc rasteryzuje
płaszczyznę dokładnie jak mesh leżący w niej; linie są wygładzane przez TAA jak reszta sceny.
Rysowanie siatki po TAA nie było potrzebne.

Mora: linie siatki 1 m i 10 m gasną płynnie, gdy oczko ma mniej niż ok. 2–7 pikseli (`fwidth`
współrzędnych siatki w obu osiach, więc także przy patrzeniu prawie równolegle do płaszczyzny).

### Sprawdzone

Scena testowa w kopii projektu (nie w MultiShowcase): wbudowany Plane 24 × 24 m na y = 0, sześcian
stojący na 0, sześcian przechodzący przez 0, teren 48 × 48 m na wysokości 0. Widoki z bliska, z daleka
(170 m) i pod ostrym kątem (kamera 0,35 m nad płaszczyzną), z TAA i z MSAA 4×, Vulkan Full i Compat:
zrzuty `2-before-*` / `2-after-*`. Przed zmianą osie siatki przebijały przez teren i Plane, po zmianie
są pod nimi; z bliska siatka nie pokazuje się na Plane ani pod sześcianami. WebGPU: shader siatki
kompiluje się do WGSL (siatkę rysuje tylko edytor, który działa na Vulkanie).

Przy okazji: `view_screenshot` (MCP) wysuwa kartę Scena / Gra na wierzch, gdy jest schowana za inną
kartą (wcześniej zwracało błąd).

---

## Etap 3 — pusta encja nie jest sześcianem

### Stan wyjściowy

`EditorApp::renderScene` (`EditorViewport.cpp`) dawał każdej encji z `Transform` bez `Model` szary
sześcian (mesh 0), poza kilkoma wyjątkami wpisanymi ręcznie (światła, kamery, sam collider, teren,
wolumen terenu). Dotyczyło to m.in. pustych encji, `AudioEmitter`, `VisualEffect`, `Volume` i encji z
samymi komponentami gry. Gra (`collectDrawItems`) rysowała tylko encje z `Model`. W widoku Sceny nie było
zaznaczania prostokątem (tylko klik), a **F** kadrował tylko encje z meshem.

### Co zrobione

* Zasada ogólna zamiast listy wyjątków: renderer dostaje tylko encje z `Model` (i znaczniki
  `ServerOnly`). Nowy pakiet z komponentem bez `Model` nie dostanie więc nagle sześcianu.
* Ikony w nakładce edytora (`drawEntityIcons`) dla encji, których nic nie renderuje: nie `Model`, nie
  światło ani kamera (mają swoje ikony), nie `ServerOnly` (klocek), nie teren (rysuje go pakiet i jest
  klikalny przez `raycastScene`). Ikona: głośnik (`AudioEmitter`), skrypt (dane gry w C#), ogólna.
  Zaznaczona ma kolor akcentu. Respektuje ukrywanie w Hierarchii, wyłącza się w **Gizmo → Pokaż ikony
  encji** i w Preferencjach (`showEntityIcons`, zapisywane w ustawieniach edytora).
* Wybór: lista `sceneIcons_` (dawniej `lightIcons_`) obejmuje światła, kamery i nowe ikony; klik
  wybiera ikonę przed meshem pod nią.
* **Zaznaczanie prostokątem** w widoku Sceny (przeciągnięcie z pustego miejsca, Ctrl / Shift dodaje):
  modele i znaczniki według środka obrysu na ekranie, reszta według ikony; zablokowane pomijane. Działa
  też w trybie gry (wybiera ostatnią).
* **F** dla encji bez meshu kadruje jej położenie.
* Narzędzia MCP: `editor_focus_window` (otwiera okno i wysuwa jego kartę) i `view_pick` (co jest w
  punkcie albo prostokącie widoku Sceny, z zaznaczeniem, jak klik i przeciągnięcie myszą).

### Decyzje

* **Znaczniki `ServerOnly` zostają klockami.** Spawnery i punkty startu mają rozmiar i obrót (klocek
  pokazuje kierunek i skalę obszaru) i podpis z nazwą; ikona zgubiłaby te informacje. Zostają
  przełączane osobno (**Pokaż znaczniki tylko-serwera**).
* Collider bez `Model` dostaje ikonę (dotąd nie był klikalny w widoku, tylko jego szkielet był
  rysowany).

Zrzuty: `3-before-empty-entity.png` (pusta encja i `AudioEmitter` jako sześciany), `3-after-empty-entity.png`
(ikony; zaznaczona pusta encja pod gizmem, spawner bez zmian). Klik i prostokąt sprawdzone
nowym narzędziem MCP `view_pick` (ta sama logika co mysz, współrzędne 0..1 widoku): prostokąt na cały
widok zwraca Floor, Cube, Spawner, Empty i Sound, klik w ikonę głośnika zwraca Sound. Samo przeciąganie
myszą nie było klikane ręcznie (wymagałoby przejęcia okna).

---

## Etap 4 — `Model`: jawne wartości domyślne i fallback błędu

### Stan wyjściowy (sprawdzony w kodzie)

* `Model::mesh = 0` → `SceneRenderer::meshFor(0)` dawał uchwyt 0, czyli sześcian wgrany przy starcie
  renderera; mesh, którego pliku nie było, też dawał 0 (sześcian). `Model::material = 0` → domyślny
  materiał lit; materiał zepsuty → też domyślny (z ostrzeżeniem). Nie dało się odróżnić „nie ustawione”
  od „brakuje”.
* **0 w `material` miało drugie znaczenie**: `appendModelItems` rysował wtedy każdą część
  zaimportowanego modelu materiałem, który zrobił dla niej importer (dopiero gdy `material != 0`, cały
  model dostawał jeden materiał). To samo w `Foliage` („0 = materiały modelu”) i w miniaturach.
* `BuiltinMesh` miał Sphere / Plane / Cylinder / Capsule, bez Cube; menu **Encja → Obiekt 3D → Sześcian**
  dodawało `Model` z 0.
* Kod C# gier tworzy modele jako `new Model { Mesh = x }` (np. MultiShowcase `LabClientSystem`),
  zostawiając materiał 0, czyli materiały z importu.

### Co zrobione

* `BuiltinMesh::Cube` (0x4D45'0000'0000'0005) i `BuiltinMaterial::DefaultLit` (0x4D45'0001'0000'0001),
  `isBuiltinAsset()` w rdzeniu, `builtinMaterialName()`. W C# `BuiltinAssets` (Cube, Sphere, Plane,
  Cylinder, Capsule, DefaultLit).
* Wartości domyślne: `Model{}` (więc `ComponentDesc::defaults`: Add Component, MCP, C# bez wartości) i
  konstruktor C# `Model()` = Cube + Default Lit; `Foliage` material = Default Lit.
* Renderer: `meshFor(0)` = `kMeshNone` (nic się nie rysuje); mesh, którego nie da się wczytać = **siatka
  błędu** (sześcian rysowany materiałem błędu), ostrzeżenie raz na asset; `materialFor(DefaultLit)` =
  materiał domyślny; `materialFor(0)` i materiał zepsuty / nieistniejący / z niekompilującym się
  shaderem = **materiał błędu**. `updateMaterial` nigdy nie zmienia współdzielonego materiału błędu.
* `error.slang`: fioletowo-czarna szachownica w przestrzeni świata (pola 0,5 m), bez oświetlenia
  (`ME_UNLIT`: kolor 1 to 1 niezależnie od ekspozycji), napisana jak shader graph, więc ma wszystkie
  warianty materiału: prepass, cienie (rzuca, jak każda nieprzezroczysta powierzchnia), MSAA, wektory
  ruchu; kompiluje się do SPIR-V Full, Compat i WGSL.
* Efekt VFX, który się nie skompilował: siatka błędu 0,5 m w miejscu efektu (wcześniej nic).
* Ostrzeżenie w konsoli raz na encję i przyczynę, z nazwą encji (`reportModelProblems`, wołane w widoku
  Sceny edytora i w `collectDrawItems` gry), np. „Lamp Post: its material … is drawn with the error
  material: not a material or shader graph”.
* Inspektor `Model`: ostrzeżenia „brak siatki”, „brak materiału”, „siatka błędu: …”, „materiał błędu:
  …”; picker pokazuje wbudowane siatki i Default Lit jako zasoby tylko do odczytu („(wbudowany)”).
  Model bez siatki ma w widoku Sceny ikonę (jak encje bez modelu, etap 3).
* Migracja: wersja scen 4 (`scene::kVersion`), upgrader pakietu me.rendering: w `Model` i `Foliage`
  zapisane albo brakujące 0 w `mesh` → Cube, w `material` → Default Lit. Przechodzą przez nią sceny,
  prefaby, komórki map streamingowych i pliki odzyskiwania (wszystko czytane przez `scene::readJson`),
  także w buildzie gry. Nowo wyczyszczone pole w pliku wersji 4 zostaje 0.
* Miniatury, „Dopasuj do modelu” (fizyka), inspektor modelu i navmesh rozumieją nowe znaczenia (navmesh
  nie szuka pliku kolizji dla wbudowanych siatek).

### Sprawdzone

Test `engine_tests` „Model defaults and the version 4 upgrade”: wartości domyślne struktury i rejestru,
scena v3 z zerami i z brakującym materiałem → Cube / Default Lit (także `Foliage`), scena v4 z
wyczyszczonymi polami zostaje 0. Zrzuty: `4-after-error-material.png` (od prawej: nowy Model, bez
materiału, zepsuty materiał, mesh bez pliku; model bez siatki to ikona), `4-after-inspector.png`
(Cube (built-in), brak materiału, ostrzeżenie). MultiShowcase przed / po tą samą kamerą
(`4-before-showcase-hub.png`, `4-after-showcase-hub.png`): identyczne (poza animowanymi chmurami), bez
ostrzeżeń w konsoli, tryb gry bez błędów.

Przy okazji znaleziony błąd z etapu 1: JSON sceny startowej był czytany w tle przez `readJson`, czyli
z migracją **przed** zarejestrowaniem typów pakietów (upgradery rejestrują się razem z typami), więc
plik dostawał wersję 4 bez uruchomienia migracji. Teraz w tle jest samo parsowanie, a `upgradeScene`
działa na wątku głównym po rejestracji typów.

---

## Etap 5 — domyślny motyw: kanciasty, z ustawień użytkownika, respektowany wszędzie

### Stan wyjściowy

Motywy w `EditorUi.cpp` (`builtinThemes()`, domyślny „Multi Dark”), `applyTheme` wymuszało
`ScrollbarRounding = max(frame, 2) × 2` (pasek przewijania zawsze zaokrąglony), `ui::badge` rysował
pigułki (`box.y × 0.5`), a ok. 40 miejsc w edytorze i pakietach miało zaokrąglenie wpisane liczbą
(węzły grafów 6–8 × zoom, karty i miniatury 6, chipy, panele nad widokami, ikony w widoku Sceny).
Ustawienia użytkownika: `settings.json` → motyw własny „ZAJEBISTY STYL” (`Themes/ZAJEBISTY STYL.json`,
odczytany tylko do odczytu).

### Co zrobione

* **Motyw „Multi”** (pierwszy na liście, domyślny dla nowych instalacji: `EditorSettings::theme`):
  kolory, akcent, czcionka 16, odstępy, ramki i kolumna nazw dokładnie z motywu użytkownika, wszystkie
  zaokrąglenia 0 (także tych, które w pliku użytkownika miały 1: okna, karty, popupy). Ustawienie
  użytkownika (`theme` w jego `settings.json`) nie zostało zmienione: jego edytor dalej używa jego
  własnego motywu, „Multi” wybiera się w Ustawieniach → Wygląd.
* **Jedno źródło prawdy**: `ui::rounding(ui::Shape)` (`Frame`, `Window`, `Popup`, `Tab`, `Grab`,
  `Scrollbar`, `Pill`, `Node`, `Card`), z DPI i skalą motywu; `Pill` z wysokością chipa (najwyżej
  połowa). Nowe pola motywu: `scrollbarRounding` (< 0 = jak dotąd, dla starych plików), `pillRounding`,
  `nodeRounding`, `cardRounding`; zapis i odczyt w plikach motywów (stare pliki: wartości domyślne, czyli
  wygląd jak przedtem). Wymuszenie `ScrollbarRounding` usunięte.
* Wszystkie literały zaokrągleń zamienione (edytor: picker, okno Projekt, edytor kodu, widok Sceny,
  kanwa węzłów, chipy; pakiety: VFX Graph, Animator, Audio Designer, Modeler, Profiler, Shader Graph,
  Terrain, Terrain Graph, UI Builder). Okna C# rysują widżetami edytora (bez własnych zaokrągleń).
* Edytor motywów: „Zaokrąglenie narożników” ustawia wszystkie (0 = kanciasto wszędzie), „Narożniki” —
  każdy rodzaj osobnym suwakiem.
* **Zabezpieczenie**: test `editor_tools_tests` „rounding comes from the theme” przegląda `editor/` i
  `packages/*/editor`: argument zaokrąglenia `AddRect`, `AddRectFilled`, `PathRect`, `AddImageRounded`,
  `drawAssetPicture` i wartość `PushStyleVar(ImGuiStyleVar_*Rounding)` nie może zawierać liczby różnej
  od 0 (ani dodanej do zaokrąglenia z motywu, np. `FrameRounding + 2`), chyba że komentarz
  `rounding-ok` podaje powód. Test przy pierwszym uruchomieniu znalazł dwa pominięte miejsca.
  Zasada opisana w podręczniku (Edytor → Motywy).
* Przy okazji: flaga edytora `--user-dir <folder>` (ustawienia, motywy, układ i adres MCP w innym
  folderze niż `%APPDATA%`), żeby testy i zrzuty nie dotykały ustawień użytkownika.

Zrzuty: `5-after-multi-editor.png` / `5-after-multi-hub.png` (Multi: chipy „Server + clients” i
„Gameplay”, węzły Shader Graph, karty kanciaste) i `5-rounded-multi-dark-*.png` (motyw zaokrąglony:
pigułki, zaokrąglone węzły).

Gdzie zostały kształty z zaokrągleniem niezależnym od motywu: rysunki ikon (`ui::drawIcon`: folder,
kamera itd. to glify, nie elementy interfejsu) i UI gry w pakiecie me.ui (`UiRender.cpp`: zaokrąglenia
z dokumentów `.meui`, nie z edytora).

---

## Etap 6 — grupy komponentów w „Add Component”

### Stan wyjściowy

Popup „Add Component” (`EditorPanels.cpp`) miał dwie płaskie listy („Game (C#)”, „Engine”), menu
**Component** grupowało po przestrzeni nazw C#. `ComponentDesc` nie miał kategorii, `ComponentAttribute`
w C# tylko `Name`.

### Co zrobione

* `ComponentDesc::category` (ścieżka „Rendering/Lights”), `ComponentRegistry::setCategory` (także po
  `finalize`: to tylko metadana edytora). Hash schematu jej nie uwzględnia (test).
* Kategorie komponentów silnika nadane w rejestracji każdego pakietu: Core (Transform, Name,
  Attachment), Network (ServerOnly, ClientOnly, Static, Relevance, AlwaysRelevant), Rendering (Model,
  Foliage, Camera), Rendering/Lights, Rendering/Environment (Volume, LocalFogVolume), Physics, Animation,
  Audio, Navigation, Terrain, Water, UI, Effects (VisualEffect).
* C#: `[Component(Category = "Combat/Weapons")]` — właściwość nazwana w istniejącym atrybucie (nie osobny
  atrybut: kategoria opisuje komponent tak jak `Name`, a jedno miejsce jest łatwiejsze do znalezienia w
  podpowiedziach). Rejestracja (`Registration.cs`) przekazuje ją nową funkcją interfejsu natywnego
  `componentSetCategory` (wersja API 19). Działa dla komponentów gry i pakietów projektu; serwer języka
  i dokumentacja API biorą opis z komentarza `///` właściwości.
* `ComponentTree` (edytor): drzewo „Game (C#)” z grupami gry, potem grupy silnika, „Other” na końcu.
  Popup „Add Component”: drzewo z liczbą komponentów w grupie, rozwinięcie zapamiętywane w ustawieniach
  edytora (`modules.addComponent`), strzałki / Enter / Esc (nawigacja klawiaturą ImGui), wyszukiwanie
  spłaszczające (nazwa, pełna nazwa typu, ścieżka grupy, także po polsku), Enter dodaje pierwszy wynik;
  podpowiedź z polami i replikacją jak dotąd, komponenty encji ukryte jak dotąd. Menu **Component**:
  te same grupy jako podmenu. Narzędzie MCP `components_list` podaje kategorię. Hierarchia filtruje
  tekstem (nie ma listy typów komponentów), prefaby używają tego samego inspektora.

### Sprawdzone

Test `editor_tools_tests` „component groups (Add Component)”: gałęzie gry i silnika, „Other”,
wyszukiwanie po ścieżce grupy, filtr, niezmieniony hash schematu po zmianie kategorii. End-to-end w
kopii MultiShowcase: `[Component(Category = "Showcase/Characters")]` na `Hero`, build skryptów przez
MCP, `components_list` → `MultiShowcase.Hero -> Showcase/Characters`, `MultiShowcase.Health -> Other`,
`MultiEngine.PointLight -> Rendering/Lights`.

---

## Etap 7 — wolumetryczne chmury

### Odtworzenie

Pusta scena (kopia projektu), słońce, płaszczyzna, `Volume` z profilem włączającym niebo fizyczne i
chmury z **domyślnymi** parametrami: `7-before-ground.png` (z ziemi: pionowe „piszczałki” z płaskimi
ścianami), `7-before-side.png` (z boku na wysokości chmur), `7-before-above.png` (z góry: smugi
zbiegające się w nadirze, czyli stałe wzdłuż pionu świata). MultiShowcase (`7-before-showcase-hub.png`):
to samo, plus prawie całkowite zachmurzenie nad horyzontem.

### Przyczyna (sprawdzone hipotezy)

* **Zła oś / rozmiar tekstury: nie.** Szum generuje się izotropowo (`cloudnoise.slang`, ten sam okres w
  trzech osiach, tekstura 64³ / 32³ typu 3D z głębokością 64 / 32: `VulkanDevice` tworzy
  `VK_IMAGE_TYPE_3D` z pełną głębokością). Eksperyment: gęstość zastąpiona sztuczną kratą 3D (pasy co
  300 m w pionie, szachownica 1,6 km) renderuje się poprawnie, z wyraźnymi poziomymi pasami — marsz
  promieni i składanie obrazu nie rozmazują w pionie.
* **Właściwa przyczyna: kształt powstawał z maski 2D, nie z szumu 3D.** Szum Perlin-Worley po
  przemapowaniu przez Worley fBm leży prawie cały w przedziale 0,72–1, więc tam, gdzie mapa pogody
  dawała pełne pokrycie, gęstość była prawie stała w każdej osi. O kształcie decydowały: mapa pogody z
  ostrym progiem (`/0.08`: pionowe ściany), prawie prostokątny gradient wysokości (szybkie wejście, płasko
  do 60% wysokości) mnożący gęstość zamiast przesuwać próg, oraz kafel szumu 8 km przy warstwie 3 km.
  Wynik: obrys 2D wyciągnięty w górę.
* Krok marszu i zakres warstwy: bez błędu (krata 3D się zgadza); krok jest dłuższy przy promieniach
  prawie poziomych, ale to nie on robił słupy.

### Co zmienione

* Profil wysokości (`cloudHeightGradient`): gładkie, szybkie wejście (płaska podstawa) i ćwiartka koła ku
  górze; typ chmury przesunięty ku niskim (`top = lerp(0,25, 1, typ²)`): większość chmur jest niska i
  szeroka, nieliczne sięgają szczytu warstwy, stratus (typ 0) zostaje niski i płaski.
* Pokrycie maleje z wysokością i **przesuwa próg szumu** zamiast mnożyć gęstość: przy szczycie przechodzą
  tylko najsilniejsze kłęby, więc chmura się zwęża i kończy kopułą; szum przed progowaniem rozciągnięty z
  0,72–1 na 0–1.
* Mapa pogody: łagodny próg (pasmo 0,22 zamiast 0,08), komórki ~7 i ~20 km.
* Szum kształtu: kafel 4,5 km (było 8 km) — kłęby ~1 km, porównywalne z grubością warstwy; erozja
  0,9 km. Pochylenie szczytów z wiatrem 200 m.
* Marsz światła z przesunięciem (jitter) per piksel i krok: z 4–6 krokami stałe pozycje rysowały smugi
  w kierunku słońca. Pomijany dla bardzo rzadkich próbek (brzegi kłębów i tak są prawie w pełni
  oświetlone); wczesne wyjście przed szumem 3D, gdy pokrycie na danej wysokości nic by nie przepuściło.
* Wartości domyślne: podstawa 1000 m (było 1500), grubość 1800 m (było 3000). Wolumeny z zapisanymi
  wartościami zostają przy swoich; MultiShowcase nadpisuje tylko `coverage`, więc dostaje nowy wygląd.
* Cienie chmur używają tej samej funkcji gęstości: zgodne z nowym kształtem. Działa na każdym poziomie
  jakości (Compat: chmury na poziomie 1) i kompiluje się do SPIR-V Full / Compat i WGSL.
* Opisy parametrów w inspektorze (zakresy) i nowa sekcja „Chmury wolumetryczne” w dokumentacji pakietu
  me.rendering (PL/EN).

### Wydajność

Ta sama scena i kamera (z ziemi), `profiler_record` 4 s, licznik „GPU ms” całej klatki widoku sceny,
chmury włączone minus wyłączone:

| | Z chmurami | Bez chmur | Koszt chmur |
|---|---:|---:|---:|
| Przed | 1,66 ms | 0,62 ms | 1,04 ms |
| Po (pierwsza wersja kształtu) | 1,93 ms | 0,61 ms | 1,32 ms |
| Po (z pominięciem marszu światła w rzadkich próbkach i wczesnym wyjściem) | 1,27 ms | 0,60 ms | **0,67 ms** |

Zrzuty po: `7-after-ground.png`, `7-after-side.png`, `7-after-above.png`, `7-after-showcase-hub.png`.
Z góry (9 km nad warstwą) przy horyzoncie zostają cienkie smugi wzdłuż promieni (za mało kroków dla
promieni prawie poziomych) — patrz „Otwarte sprawy”.

---

## Etap 8 — wspólny system undo / redo (Ctrl+Z)

### Stan wyjściowy (sprawdzony w kodzie)

Siedem osobnych mechanizmów: `EditScene` (scena + „uczestnicy” `addUndoParticipant`, np. teren i
modeler), `JsonUndo` (Shader Graph, Terrain Graph, `AssetDocument` = Animator i Audio Designer),
własne wektory stanów w VFX Graph i UI Builder, undo dokumentów edytora kodu. Ctrl+Z / Ctrl+Y były
sprawdzane w sześciu miejscach (`Menus.cpp`, `AssetDocument.cpp`, `NodeCanvas.cpp`, `UiBuilder.cpp`,
`VfxGraphCanvas.cpp`, `CodeEditorDraw.cpp`), a `Menus.cpp` oddawał skróty modułom przez
`wantsShortcuts()`. Bez undo: Project Settings (z Input Actions i Maps), Preferences (z motywem i AI
Assistants), Play settings, Build Settings, Prefs, Audio Mixer, Inspektor pliku (materiały, ustawienia
importu), operacje na plikach w oknie Project, okna C#. Edit → Undo działało tylko dla sceny.

### Co zrobione

* **`me/editor/Undo.h`**: `UndoStack` (historia z nazwami kroków), `SnapshotUndo` (stos „capture /
  restore” JSON: okno podaje tylko te dwie funkcje), `UndoService` (jeden na edytor,
  `EditorContext::undo()` / `undoService()`): okno wiąże stos podczas rysowania (`bind`), mówi, że nie
  edytuje danych (`bindNone`), używa stosu edytora (`bindShared("scene" | "projectSettings" |
  "preferences")`), pola nie-danych są w `UndoService::Ignore`. Okno History ma `passFocus()`.
* **Automatyczne zgłaszanie edycji** każdego widżetu (ImGui, `ui::`, C# `Gui`): hooki „test engine”
  Dear ImGui (`IMGUI_ENABLE_TEST_ENGINE`, `cmake/imgui/ImGuiHooks.cpp` w `imgui.dll`) dają status
  każdego widżetu; liczą się zmiany pól wartości (check box, drag, slider, input, kolor, wybór w combo).
  Pola liczbowe zatwierdzane Enterem ImGui oznacza jako zmienione dopiero po zwolnieniu aktywnego id —
  te łapie koniec klatki (`ActiveIdHasBeenEditedThisFrame` + element aktywny w tej lub poprzedniej
  klatce). Wybór w listach (Selectable) i komendy menu nie są edycjami. Krok kończy się, gdy nic nie
  jest przeciągane ani wpisywane (jak dotąd w scenie); nazwa kroku to etykieta pola albo wiersza
  właściwości („Change “Position””), a kod może nadać własną (`changed("Add Wave")`,
  `markChanged("Delete Entity")`).
* **Jedno miejsce skrótów**: `UndoService::handleShortcuts()` w `EditorApp::handleShortcuts()`; Ctrl+Z,
  Ctrl+Y i Ctrl+Shift+Z idą do stosu okna z fokusem (przy otwartym menu: ostatniego okna z fokusem),
  bez stosu — do sceny. Aktywne pole tekstowe ImGui zachowuje własne undo tekstu. Lokalne sprawdzanie
  tych klawiszy usunięte ze wszystkich sześciu miejsc; `wantsShortcuts()` zostaje dla Ctrl+S / F2,
  `JsonUndo` i `CanvasHost::requestUndo/Redo` zostają dla starszych pakietów (oznaczone jako
  przestarzałe).
* **Stosy**: scena (adapter na `EditScene`, nazwy kroków dla tworzenia / usuwania / powielania encji,
  folderów Hierarchii, gizmo Move/Rotate/Scale, narzędzi MCP), pliki projektu (rename, move, create,
  duplicate, delete, zapis przez `file_write` / `file_edit`), Project Settings (+ Input Actions, Maps,
  Navigation), Preferences (+ motyw, AI Assistants), Play settings, Build Settings, Prefs, Audio Mixer,
  Inspektor pliku (plik + `.meta`), każdy dokument (Shader Graph, Terrain Graph, VFX Graph, UI Builder,
  Animator, Audio Designer — przez `SnapshotUndo`), edytor kodu (adapter na undo dokumentu), okna C#.
  Teren i modeler zostają przy swoich wydajnych krokach w historii sceny.
* **Menu Edit**: „Undo <krok>” / „Redo <krok>” bieżącego stosu, wyszarzone bez kroków, oraz **History**
  (też Window → General): kroki stosu okna z fokusem, kliknięcie przeskakuje.
* **Pliki**: usunięcie przenosi plik z `.meta` do kosza projektu `Library/Trash` (Ctrl+Z przywraca z tym
  samym id); przy zamknięciu projektu kosz trafia do systemowego kosza. Pozycje „Create” pakietów są
  krokami (nowe pliki folderu po kliknięciu).
* **MCP**: kroki sceny nazwane od narzędzia („Tool scene_update_entity”, także zmiany pakietów przez
  `markSceneChanged` w trakcie narzędzia), `file_write` / `file_edit` / `file_move` / `file_delete` to
  kroki okna Project, `scene_undo` ma `history: "files"` i zwraca nazwy kroków.
* **C#**: `EditorWindow.UndoMode` (`Auto`, `Own`, `Scene`, `None`), `CaptureUndoState` /
  `RestoreUndoState`, `Undo.Ignore()`, `Undo.MarkChanged(name)`; `EditorGuiApi` w wersji 2, ABI pakietów 7.
  Szablon okna C# deklaruje `UndoMode`.
* **Zabezpieczenia**: w Debug ostrzeżenie w konsoli (raz na okno), gdy widżet zmienił wartość w oknie
  bez stosu i bez `bindNone`. Test `editor.exe --self-test undo` (w `build.bat test`, pomijany przez
  `ME_TEST_SKIP_EDITOR=1`): tworzy projekt z szablonu w `%TEMP%` (z dwoma oknami C#), otwiera każde
  okno z menu Window (edytora, pakietów, C#) i dokumenty pakietów, w każdym zmienia wartość jak
  użytkownik (aktywacja widżetu z klawiatury, wpisanie liczby, Enter), naciska Ctrl+Z i Ctrl+Y przez
  kolejkę wejścia ImGui i porównuje stan; potem rename i delete w oknie Project. Raport JSON, kod
  wyjścia 0 / 1. Do tego test jednostkowy stosów w `editor_tools_tests`.
* Dokumentacja: manual 08 (PL/EN): „Undo and redo” dla użytkownika, „Undo” w rozszerzaniu w C# (z
  przykładem okna z własnym stanem) i w pakietach C++ (z przykładem okna); manual 06 (MCP).

### Błędy znalezione przez test (naprawione)

* **Pola okien C# zmieniały ImGui id co klatkę**: licznik tabel `##csgrid<N>` nie był zerowany, więc
  przeciąganie albo wpisywanie w polu okna C# mogło się urywać. Licznik wraca do 0 na początku okna,
  paska i inspektora.
* **Edytor kodu tracił fokus tekstu po otwarciu pliku** (opóźnione ustawienie fokusu okna zabierało
  klawiaturę polu tekstu — trzeba było kliknąć w tekst).
* Undo ustawień projektu nie usuwało sekcji, która powstała przy edycji (`ProjectSettings::fromJson`
  scala) — przywracanie jest teraz dokładne.
* Opcje widoku traktowane jak dane: podgląd VFX (Night, Ground, Move, prędkość, bloom), siatka i
  przyciąganie modelera, opcje nakładki Navigation, wyszukiwanie w Audio Designer — teraz `Ignore`.

### Wynik testu

36 celów: 13 „ok” (krok cofnięty i ponowiony: Inspector, Input Actions, Play settings, Maps, Build
Settings, Project Settings, AI Assistants, Preferences, Audio Mixer, Navigation, okno C# z własnym
stanem, Shader Graph, edytor kodu), 14 jawnie bez undo (Game, Console, Network, Instances, Events,
Package Manager, History, Project Layout, Database, Profiler, Frame Debugger, UI Builder bez pliku, Git,
okno C# `None`), 9 bez pola do edycji w stanie testu (Scene view — edycja gizmo, Hierarchy i Project —
tylko wyszukiwanie, Animator i Audio Designer bez dokumentu, Modeler bez edytowanej siatki, Prefs bez
plików, VFX — pola węzłów w kanwie, nie widżety). Operacje na plikach: 7/7. Okien edytujących bez
undo: 0.

---

## Decyzje

### Etap 1

1. **Wywołania narzędzi MCP w trakcie ładowania czekają**, zamiast dostawać błąd: `tools_.pump()`
   nie działa, dopóki projekt się otwiera. Narzędzia pakietów nie sprawdzają, czy projekt jest w
   połowie otwarty, więc czekanie jest jedyną bezpieczną odpowiedzią, a klient MCP i tak czeka na
   odpowiedź do limitu czasu narzędzia.
2. **Pipeline'y materiałów zostają synchroniczne**. Pomiar pierwszej klatki z MultiShowcase: 31
   pipeline'ów w 4,5 ms (sterownik ma je w pamięci podręcznej), odczyt skompilowanego shadera 2 ms;
   meshe (13–16 ms na 36) i tekstury (17 ms na 5) to większość kosztu. Tworzenie pipeline'u w tle
   wymagałoby bezpiecznego wątkowo RHI także na WebGPU (Dawn), więc zostaje na wątku głównym.
3. **Importery w tle tylko po deklaracji pakietu.** Wcześniejsze `importAssets` pakietów silnika
   dotykały renderera i podglądów (`invalidateAsset`, `materialPreview_`), więc uruchomienie ich w
   tle bez podziału byłoby wyścigiem. Pakiet zewnętrzny bez podziału działa jak dotąd, jeden na klatkę.
4. **.NET startuje w wątku w tle.** `ManagedModule::load` nie woła niczego z edytora poza logiem;
   rejestracja typów, narzędzi i okien C# zostaje na wątku głównym.
5. **Test bez okna nie tworzy `EditorApp`**: edytor wymaga urządzenia graficznego i okna SDL. Test
   sprawdza `EditorTask` i kroki, które nie rysują, na nowym projekcie; pełna ścieżka jest sprawdzana
   w edytorze (MCP).
6. Przy okazji pomiarów: zrzuty okna do dokumentacji robione są przez `PrintWindow` (sam obraz okna
   edytora, bez zmiany fokusu), a nie zrzutem pulpitu.

### Etap 4

1. **Default Lit zachowuje dawne znaczenie 0 dla zaimportowanych modeli** (części dostają materiały
   z importu, reszta domyślny materiał lit), zamiast rysować cały model jednym materiałem. Prompt mówi
   o migracji 0 → Default Lit; gdyby Default Lit oznaczał jeden materiał na cały mesh, każdy
   zaimportowany model z teksturami (np. postacie i budynki MultiShowcase) po migracji straciłby
   tekstury, a kod C# `new Model { Mesh = x }` zmieniłby wygląd. Tak migracja i konstruktor C# są
   zgodne wstecz, a wymuszenie jednego materiału na całym modelu robi się jak dotąd: własnym `.mat`.
2. **Siatka błędu = sześcian z materiałem błędu** (osobny uchwyt, żeby renderer i narzędzia odróżniały
   go od wbudowanego Cube). Osobny kształt nie dawałby więcej informacji niż szachownica.
3. **Materiał błędu rzuca cienie**: to zwykła nieprzezroczysta geometria; brak cienia sugerowałby, że
   obiekt jest efektem albo jest przezroczysty.
4. **Inne komponenty z polem materiału / shadera** (przejrzane): `Foliage` — te same zasady co `Model`;
   renderer features (`RendererFeatures.cpp`) — 0 znaczy „funkcja bez materiału / wyłączona” i tak
   zostaje, materiał zepsuty daje teraz materiał błędu (override) albo ostrzeżenie (pełny ekran, jak
   dotąd); VFX — siatka błędu w miejscu efektu; teren (`TerrainMaterial`, własny shader warstw), woda
   (własny shader), UI (tekstury) nie mają pól materiału typu `.mat` / shader graph, więc nie dotyczy.
   Shader Graph z błędem kompilacji → materiał błędu (przez `shaderFor`).

### Etap 8

1. **Okna bez undo z wyboru**: Events (nagrywanie, filtry, pułapki — narzędzie debugowania), Instances
   (komendy dla działającego serwera: kick, ban, zamknięcie instancji — tego nie da się cofnąć),
   Network i Profiler (pomiary), Console, Game, Package Manager (instalacja / usuwanie pakietów: akcje
   z potwierdzeniem), Version control (historia gita jest jego własna), Database (żywa baza: wysłane
   zapytania się nie cofają), Hub. Zapisane jako `bindNone()` z powodem w kodzie.
2. **Usuwanie przez kosz projektu** (`Library/Trash`), a nie od razu do systemowego kosza: przywrócenie
   z kosza systemowego wymaga API powłoki zależnego od systemu, a kosz projektu działa tak samo wszędzie;
   przy zamknięciu projektu zawartość i tak trafia do kosza systemowego.
3. **Sekcja „Packages” ustawień projektu nie jest w historii**: włączenie / wyłączenie pakietu to akcja
   (ładowanie bibliotek), jak w Package Manager.
4. **Historia Inspektora pliku**: migawka pliku i `.meta` (do 1 MB, tylko tekst; dla obrazów i modeli —
   ich `.meta` z ustawieniami importu), osobno dla każdego pliku (do 32 naraz), przywrócenie = zapis i
   ponowny import.
5. **Prefs**: zmiana pliku z zewnątrz (zapis grającego świata) zaczyna historię od nowa, żeby undo nie
   cofało zmian, których użytkownik nie zrobił.
6. **Opcje widoku i narzędzi nie są danymi** (podgląd, przyciąganie, filtry, rozmiar miniatur, opcje
   w menu i menu kontekstowych): nie są krokami. Wybór w listach (Selectable) też nie.
7. **Test zmienia wartości przez klawiaturę ImGui** (aktywacja widżetu i wpisanie), nie przez symulację
   myszy: pozycja kursora z backendu SDL nadpisywałaby wstrzykniętą, gdy okno edytora ma fokus.
8. **Nazwy kroków po angielsku w kodzie, tłumaczone przy tworzeniu** (`tr`), więc zmiana języka nie
   zmienia nazw kroków już zapisanych w historii.

---

## Otwarte sprawy

1. **Odświeżanie assetów po powrocie fokusu blokuje klatkę** (0,5–0,8 s w Debug dla MultiShowcase,
   głównie skan plików w `AssetDatabase::refresh`). Propozycja: skan do nowego indeksu w tle
   (`EditorTask`, krok `Worker`) i podmiana indeksu na wątku głównym; importery w tle przy żywym
   edytorze wymagałyby od pakietów jawnej deklaracji, że ich `importAssetsWork` nie dzieli stanu z UI
   (np. kolejka importu z blokadą na pakiet).
2. ~~**Pierwsza klatka renderera** (140 ms w Debug: cele, pipeline'y wszystkich przejść, tablice nieba)
   jest pod ekranem ładowania, ale to wciąż jedna długa klatka.~~ Zamknięte w
   [pipeline-cache.md](pipeline-cache.md): krok otwierania projektu „Preparing shaders” (`EditorTask`)
   rozgrzewa pipeline'y silnika na wątkach pipeline'ów, a `VkPipelineCache` projektu jest w
   `Library/ShaderCache` (zapis po rozgrzaniu, w tle i przy wyjściu). Pipeline'y tworzone przy starcie
   renderera kompilują się obok siebie (`rhi::AsyncPipelines`). Zostaje: trwały cache Dawn (otwarta
   sprawa w pipeline-cache.md).
3. `rebuildTypes` (79 ms w Debug) i pojedyncza biblioteka pakietu (do 42 ms) to najdłuższe niepodzielne
   kawałki. Rozbicie `rebuildTypes` wymaga przebudowy rejestru typów w tle i podmiany.
4. `me.navigation`: `update` co 700 ms czyta mapy projektu (`MapRegistry::load`), ok. 30 ms w Debug.
   Propozycja: odczyt tylko po zdarzeniach `SceneOpened` / `SceneSaved` / `FilesChanged`.
5. **Chmury z dużej wysokości**: promienie prawie poziome przechodzą przez warstwę na dziesiątkach
   kilometrów przy stałej liczbie kroków (32–64), więc przy horyzoncie widać cienkie smugi. Propozycja:
   krok rosnący z odległością i limit długości marszu zależny od poziomu jakości.
6. Okno Project kosztuje ok. 8 ms na klatkę w Debug przy otwartym MultiShowcase (strefa profilera
   „Project”): do sprawdzenia (siatka miniatur / listowanie folderów).
7. **Pozycje „Create” pakietów, które pytają o nazwę w osobnym oknie** (i tworzą plik później), nie są
   krokiem tworzenia — krokami są pliki, które powstają od razu po kliknięciu. Propozycja: zdarzenie
   „plik utworzony” w `EditorContext` dla pakietów.
8. **Przenoszenie plików przez Tools → Check Project Layout** nie jest krokiem okna Project.
9. **Historie dokumentów nie przetrwają zamknięcia dokumentu ani edytora** (jak dotąd); okno C# po
   przebudowie skryptów zaczyna historię od nowej instancji.
10. **Test undo potrzebuje GPU i pulpitu** (`ME_TEST_SKIP_EDITOR=1` go pomija) i trwa ok. 2–3 min w
    Debug (budowa C# projektu testowego). Część okien sprawdza tylko w stanie „pusty dokument / brak
    zaznaczenia” (Animator, Audio Designer, Modeler, VFX — pola węzłów rysowane bez widżetów ImGui).
