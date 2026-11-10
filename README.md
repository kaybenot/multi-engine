# Multi Engine

Silnik pod grę sieciową (docelowo MMO). Serwer jest autorytatywny, rdzeń jest w C++, a gameplay piszesz w C# po obu stronach. To repozytorium to tylko silnik i edytor. Każda gra jest osobnym projektem we własnym folderze i własnym repozytorium Git, jak w Unity.

- **Tryb gry w edytorze (F5)**: serwer i N klientów w jednym procesie, sieć w pamięci z symulowanym lagiem i utratą pakietów.
- **Build gry**: osobny serwer dedykowany (bez okna) i osobny klient z oknem, łączące się przez UDP (ENet).

```
┌────────────────────────────────────────────────────────────┐
│ Gameplay (C#)  Game.Shared / Game.Server / Game.Client     │  ← tu dodajesz funkcje
├────────────────────────────────────────────────────────────┤
│ Engine.Managed (C#): World, Net, systemy, hot reload       │
│ Engine.Generators: serializacja generowana przy kompilacji │
├──────────────────────── C ABI (NativeApi.h) ───────────────┤
│ ServerHost / ClientHost: replikacja, AOI, ACK, RPC  (C++)  │
│ World + ComponentRegistry: komponenty jako surowe bajty    │
│ EventBus: lokalne zdarzenia świata (gameplay, UI, moduły)  │
│ PhysicsWorld (interfejs), Profiler, ProjectSettings        │
│ BitStream: pakowanie bitowe, varinty, kwantyzacja          │
│ ITransport: LoopbackNetwork (edytor/testy)                 │
├──────────────── moduły (modules/, włączane per projekt) ───┤
│ Jolt Physics · ENet (UDP) · .NET · Vulkan · Profiler ·     │
│ Baza danych (SQLite / PostgreSQL / MySQL) · Git (edytor) · │
│ import modeli assimp (edytor) · ...                        │
└────────────────────────────────────────────────────────────┘
```

## Budowanie (Windows, bez IDE)

Wymagania: .NET 8+ SDK, CMake 3.20+ i kompilator MSVC. Wystarczą darmowe „Build Tools for Visual Studio 2022” z komponentem C++. Pełne IDE nie jest potrzebne. `build.bat` sam znajduje MSVC przez `vswhere` i ustawia środowisko.

```bat
build.bat                  :: silnik C# + C++ (Debug): edytor, GameServer, GameClient, testy
build.bat release          :: to samo w Release
build.bat test             :: buduje i uruchamia testy silnika
build.bat editor           :: buduje i uruchamia edytor (opcjonalnie --project D:\Gry\MojaGra)
build.bat clean
```

Pliki wynikowe trafiają do `build\<Config>\bin\` (C++) oraz `bin\managed\` (C#). Edytor można też przebudować z poziomu edytora: **Narzędzia → Przebuduj edytor ze źródeł** (zamyka się, buduje i uruchamia ponownie z tym samym projektem). Skrypty gier i buildy gier robi edytor, `build.bat` ich nie dotyka.

### Linux

`build.sh` to odpowiednik `build.bat` (gcc 13+ albo clang 17+, CMake, Ninja albo make, .NET 8 SDK; dla klienta i edytora także nagłówki X11/Wayland, których potrzebuje SDL3):

```sh
./build.sh                 # Debug: wszystko
./build.sh release server  # tylko serwer dedykowany (bez okna i Vulkana): to, czego potrzeba na serwerze Linux
./build.sh release runtime # serwer + klient gry
./build.sh test
ME_CMAKE_ARGS="-DCMAKE_CXX_COMPILER=clang++" ./build.sh
```

Z edytora na Windows build gry pod Linuksa idzie przez WSL (szczegóły w „Platformy”).

## Projekty gier

Silnik i gra są osobno, jak w Unity/Unreal. Projekt to folder w dowolnym miejscu na dysku (np. obok silnika), zwykle z własnym repozytorium Git:

```
MojaGra/
  MojaGra.meproject     nazwa, scena startowa
  ProjectSettings/      ustawienia projektu (Player, Network, Physics, ...) i lista pakietów, idzie do gita
  Packages/             pakiety projektu (C# z gita, folderu albo rejestru), każdy z package.json
  MojaGra.sln           skrypty C# (otwórz w VS Code / Rider, jeśli chcesz)
  Assets/               wszystko, czego gra używa: sceny, prefaby, modele, tekstury...
  Scripts/Shared/       komponenty i wiadomości (serwer + klient)  -> Game.Shared.dll
  Scripts/Server/       systemy serwera (+ komponenty tylko serwera) -> Game.Server.dll
  Scripts/Client/       systemy klienta                             -> Game.Client.dll
  Library/              generowane: skompilowane skrypty, zaimportowane modele (nie idzie do gita)
  Builds/               buildy gry z edytora: serwer + klient (nie idzie do gita)
  Saved/                zapisywane przez tryb gry: baza SQLite i Prefs (nie idzie do gita; usunięcie = start od zera)
```

Projekt nie zawiera ścieżki do silnika. Edytor przy otwarciu zapisuje ją w `Library/Engine.props`. Bez edytora (np. na serwerze CI) wystarczy zmienna środowiskowa `MULTI_ENGINE_DIR`.

Każdy plik w `Assets/` dostaje plik `.meta` ze stałym id (jak w Unity). Komponenty odwołują się do modeli i prefabów przez to id (`AssetRef` w C#), więc zmiana nazwy albo przeniesienie pliku nic nie psuje. Nowy projekt tworzysz w edytorze (Plik → Nowy projekt...), z szablonu w `templates/`.

## Edytor

```bat
build.bat editor
```

Pierwsze budowanie pobiera i kompiluje zależności (SDL3, Vulkan, volk, VMA, Dear ImGui, ImGuizmo, assimp, Slang, ENet, Jolt Physics). Trwa to kilka minut, kolejne budowania są przyrostowe. Język zmienisz w Edycja → Ustawienia... → Język (nazwy języków są pisane w nich samych, a etykiety w bieżącym języku).

**Menu** jest ułożone jak w Unity:

| Menu | Zawartość |
|---|---|
| **Plik** | Sceny (nowa, otwórz, zapisz, zapisz jako, ustaw jako startową), projekty (nowy, otwórz, sklonuj, ostatnie, zamknij → hub), Ustawienia buildu (Ctrl+Shift+B), Zbuduj i uruchom (Ctrl+B / F7), Wyjście |
| **Edycja** | Cofnij/Ponów, Duplikuj, Usuń, Pokaż zaznaczoną, Zmień nazwę, Graj/Pauza/Krok, **Ustawienia projektu...**, **Ustawienia...** (edytora) |
| **Zasoby** | Utwórz (folder, scena, prefab, skrypty C#), Pokaż w Eksploratorze, Otwórz, Usuń, Importuj nowy zasób, Odśwież (Ctrl+R, razem z kompilacją skryptów), Importuj wszystko ponownie, Otwórz projekt C# |
| **Encja** | Utwórz pustą (Ctrl+Shift+N), Obiekt 3D, Światło (słońce, ambient, punktowe, reflektor, powierzchniowe), znacznik serwera, Przenieś do widoku (Ctrl+Alt+F), Utwórz prefab z encji |
| **Komponent** | Dodaj komponent do zaznaczonej encji (pogrupowane: Silnik, przestrzenie nazw gry), Nowy komponent C#... |
| **Okno** | Ogólne (Scena, Inspektor, Hierarchia, Projekt, Konsola), Multiplayer (Ustawienia gry, Sieć), Menedżer pakietów, Ustawienia buildu, Ustawienia projektu, Analiza (Zdarzenia, Ctrl+8; Prefs; okna modułów: Profiler, Debugger klatki), Baza danych (Ctrl+9), Kontrola wersji, Przywróć układ okien |
| **Narzędzia** | Menedżer pakietów, Zbuduj skrypty (Ctrl+R), Otwórz projekt C#, Przebuduj edytor ze źródeł, pozycje modułów |
| **Pomoc** | Dokumentacja, dokumentacja API C#, przewodnik po skryptach, przewodnik po silniku (ten plik), O programie, folder silnika, logi i raporty awarii |

Moduły dokładają własne pozycje do tych menu (np. Gizmo → „Pokazuj wszystkie kształty kolizji” robi moduł fizyki).

**Hub projektów.** Edytor startuje od listy projektów (jak Unity Hub): otwórz, utwórz nowy z szablonu, dodaj istniejący folder albo sklonuj repozytorium z gita. Plik → Zamknij projekt (hub) wraca do huba. W ustawieniach huba można włączyć otwieranie ostatniego projektu od razu.

**Tryb edycji.** Scena to lista encji z komponentami. Nie ma klas obiektów jak w Unity: przeciwnik z respawnem to encja z komponentami `ServerOnly` + `Spawner` (prefab, ile naraz, co ile sekund), a zachowanie robią systemy C#, które takie encje czytają.

| Panel | Co robi |
|---|---|
| **Hierarchia** | Encje sceny. + Utwórz: pusta encja, obiekt 3D, znacznik serwera (spawner, punkt startu). PPM: zmień nazwę, duplikuj (Ctrl+D), usuń (Del), utwórz prefab. Przeciągnięcie encji na folder w Projekcie robi z niej prefab. |
| **Inspektor** | Komponenty encji, generowane z ich opisu w C#. Dodaj komponent (lista komponentów silnika i gry), X usuwa komponent. Pola: liczby, wektory, kąty w stopniach, kolor, tekst. Pole typu asset (model, prefab) przyjmuje plik przeciągnięty z Projektu albo wybór z listy. Literka przy polu: U/R/O = wysyłane do klientów, S = tylko serwer. Dla zaznaczonego pliku pokazuje jego ustawienia: skala importu modelu, edycja prefabu, podgląd skryptu. |
| **Scena** | Widok 3D (Vulkan). PPM + WASD/QE: lot. LPM: wybór. W/E/R: przesuń/obróć/skaluj (gizmo), Świat/Lokalnie, Przyciągaj (PPM: kroki). F: pokaż zaznaczoną. Modele i prefaby z Projektu przeciągasz prosto na ziemię. |
| **Projekt** | Pliki projektu: Assets i Scripts. Tworzenie (folder, scena, prefab, komponent C#, system serwera/klienta, wiadomość RPC, zdarzenie), zmiana nazwy (F2), duplikowanie, usuwanie (do kosza), przenoszenie przeciąganiem, wyszukiwanie. Pliki przeciągnięte z Eksploratora do okna edytora są kopiowane do bieżącego folderu. Dwuklik: scena się otwiera, skrypt otwiera się w edytorze kodu. Modele, materiały, shader graphy, prefaby i tekstury mają miniatury zamiast ikon (renderowane w tle po kilka na klatkę, odświeżane, gdy zmienią się ich pliki). |
| **Ustawienia gry** | Liczba klientów i symulowana sieć: opóźnienie, jitter, utrata pakietów (na żywo). Port, tickrate i zasięg widzenia są w Ustawieniach projektu. Kompilacja skryptów. |
| **Konsola** | Logi silnika, C# i kompilacji. Dwuklik na błędzie kompilacji otwiera plik w tej linii. |
| **Sieć** | W trybie gry: kB/s, widoczne encje i snapshoty per klient. |
| **Kontrola wersji** | Git projektu: zmiany (zaznacz pliki, opis, Zatwierdź / Zatwierdź i wypchnij), historia z grafem gałęzi, gałęzie (nowa, przełącz, scal), zdalne repo (adres origin albo „Opublikuj na GitHub” przez GitHub CLI), Pobierz / Ściągnij / Wypchnij. Projekt bez gita można jednym kliknięciem zainicjować. Pliki zmienione od ostatniego commita są oznaczone w panelu Projekt, a gałąź widać na pasku u góry. Logowanie do GitHuba obsługuje sam git (Git Credential Manager). |
| **Ustawienia buildu** | Platforma (Windows, Linux, macOS) ze stanem narzędzi, „tylko serwer dedykowany”, Zbuduj: skrypty + gotowe foldery `Builds/<Platforma>/<Gra>Server` i `Builds/<Platforma>/<Gra>`. Zbuduj i uruchom (Ctrl+B / F7): build, potem serwer i ustawiona liczba klientów, każdy w osobnym procesie, przez prawdziwy UDP. Można też uruchomić sam serwer, dodać klienta albo zatrzymać wszystko. |
| **Menedżer pakietów** | Moduły silnika (włącz / wyłącz dla projektu) i pakiety projektu (dodaj z gita, folderu albo rejestru, aktualizuj, usuń). Opis niżej. |
| **Ustawienia projektu** | Player, Network, Prediction, Rendering, Packages i strony modułów (Physics). Opis niżej. |
| **Zdarzenia** | Okno → Analiza → Zdarzenia (Ctrl+8). W trybie gry: zdarzenia każdego świata na żywo, kto je wysłał, kto odebrał, pauza przy wybranym zdarzeniu, ręczne wysłanie. Opis w „Zdarzenia (Event Bus)”. |
| **Profiler / Debugger klatki** | Okno → Analiza. Opis niżej. |
| **Baza danych** | Okno → Baza danych (Ctrl+9): tabele, wiersze, edycja rekordów, konsola SQL. Opis w „Zapis danych”. |
| **Prefs** | Okno → Analiza → Prefs: lokalne ustawienia serwera i każdego klienta trybu gry (klucz / wartość), z edycją. |

**Skrypty C#.** Nowy skrypt powstaje z szablonu i otwiera się we wbudowanym edytorze kodu (opis niżej; w Ustawieniach można zamiast niego wybrać VS Code, Cursor, Ridera albo domyślną aplikację). Po zapisaniu pliku edytor sam kompiluje projekt (`dotnet build`) i przeładowuje kod: nowy komponent od razu jest na liście „Dodaj komponent”. Jeśli usuniesz albo zepsujesz skrypt, jego komponenty zostają w scenie jako „brak skryptu” z zachowanymi danymi.

**Modele.** FBX, glTF/GLB, OBJ, DAE, 3DS, PLY i STL importuje assimp (tylko w edytorze) do własnego formatu `.mesh` w `Library/Imported`. Gra i serwer nigdy nie wczytują FBX. Kolory materiałów są na razie wypalane w wierzchołki; tekstury będą w kolejnym kroku.

**Prefaby** to pliki z jedną encją. Spawner tworzy przeciwników z prefabu (`World.Instantiate(prefab, pozycja, obrót)` w C#), a zmiana prefabu w inspektorze działa przy następnym respawnie. Encje postawione na scenie są kopiami (bez zagnieżdżonych prefabów na razie).

**Tryb gry** (F5) zapisuje scenę do pamięci, uruchamia serwer z tą sceną i N klientów. Edytowana scena się nie zmienia: po Stop wraca wszystko jak było. Hierarchia przełącza się między światami (Serwer, Klient N), więc widać, co naprawdę dotarło do każdego klienta. W trakcie gry zmiana kodu systemów przeładowuje się na żywo, zmiana komponentów działa po Stop.

**Build gry.** Serwer (`<Gra>Server.exe`, bez okna) dostaje `Game.Shared` i `Game.Server`, klient (`<Gra>.exe`) dostaje `Game.Shared` i `Game.Client`. Kod serwera nigdy nie trafia do folderu klienta. Oba foldery mają silnik, zawartość gry i działają bez edytora:

```
SampleGameServer.exe --port 7777 [--bind 0.0.0.0] [--scene Assets/Scenes/X.scene] [--db "<connection string>"] [--db-provider postgres]
SampleGame.exe --connect 192.168.1.10:7777 [--user-data D:\Gracz2]
```

W kliencie (SampleGame): WASD ruch, Spacja skok, LPM albo F atak, PPM obrót kamery, kółko zoom, F1 pomoc. Do uruchomienia potrzebny jest .NET 8+ (runtime).

Skróty (jak w Unity, stare zostały tam, gdzie nie kolidują): Ctrl+P albo F5 graj/stop, Ctrl+Shift+P albo F6 pauza, Ctrl+Alt+P krok, Ctrl+S / Ctrl+Shift+S zapisz / zapisz jako, Ctrl+N nowa scena, Ctrl+O otwórz scenę, Ctrl+Shift+N nowa encja, Ctrl+Alt+F przenieś do widoku, Ctrl+Z / Ctrl+Y cofnij / ponów, Ctrl+D duplikuj, F2 zmień nazwę, F fokus, Ctrl+R zbuduj skrypty, Ctrl+B albo F7 zbuduj i uruchom, Ctrl+Shift+B ustawienia buildu, Ctrl+1/3/4/5 Scena/Inspektor/Hierarchia/Projekt, Ctrl+Shift+C konsola, Ctrl+7 profiler, Ctrl+8 zdarzenia, Ctrl+9 baza danych, Ctrl+0 kontrola wersji. Ustawienia edytora (język, ostatnie projekty) i układ okien są w `%APPDATA%\MultiEngine\Editor`, nie w silniku ani w projekcie.

### Edytor kodu, podpowiedzi i linter

Okno → Ogólne → **Edytor kodu** (Ctrl+2) to wbudowany edytor C#. Otwiera pliki `.cs` po dwukliku w panelu Projekt, z konsoli (dwuklik na błędzie kompilacji) i po utworzeniu skryptu. Ma karty, szukanie i zamianę (Ctrl+F / Ctrl+H), idź do linii (Ctrl+G), cofanie, typowe skróty zaznaczania i edycji (Ctrl+D, Alt+↑/↓, Ctrl+/, Tab / Shift+Tab), domykanie nawiasów i automatyczne wcięcia. Pełna lista skrótów jest w dokumentacji (Pomoc → Dokumentacja → Edytor kodu). Do większej pracy przycisk **Otwórz w zewnętrznym edytorze** przenosi plik do VS Code (albo innego edytora z Ustawień).

Podpowiedzi i analizę robi **serwer językowy silnika** (`managed/Engine.Tools`, polecenie `lsp`), który edytor uruchamia w tle przy otwarciu projektu, więc przy pierwszym otwartym pliku projekt jest już wczytany. To Roslyn z zainstalowanego .NET SDK (ten sam kompilator, który buduje skrypty, nic nie trzeba pobierać). Projekty `Game.*` wczytuje tak, jak widzi je `dotnet build` (pakiety NuGet, `.editorconfig`), a zmiana w `Game.Shared` jest od razu widoczna w `Game.Server` i `Game.Client`, bez kompilacji:

- podpowiedzi całego projektu i szablony silnika (`component`, `serversystem`, `clientsystem`, `serverrpc`, `clientrpc`, `event`, `handler`, `query`, `emit`), `override` + spacja,
- opis pod myszą: sygnatura, dokumentacja, parametry, przykład i to, czym rzecz jest dla silnika (komponent i które pola są replikowane, wiadomość i jej kierunek, system i gdzie działa),
- podpowiedź parametrów, kolory semantyczne (typy, metody, pola, zmienne),
- błędy na żywo: kompilator, reguły silnika i analizatory .NET (F8: następny problem), szybkie poprawki (Ctrl+.: brakujące `using`, literówka w nazwie, `partial`),
- F12 / Ctrl+klik: definicja (także w źródłach silnika), Shift+F12: użycia, F2: zmiana nazwy w całym projekcie, Ctrl+Shift+F: formatowanie, **F1: strona dokumentacji** nazwy pod kursorem.

**Linter silnika** to analizator w `Engine.Generators.dll`, który każdy projekt gry ma podpięty (tak jak generator), więc działa w edytorze, w `dotnet build`, w VS Code, Riderze i Visual Studio. Reguły ME1xx łapią kod, który się kompiluje, ale zawiódłby w grze: zły kształt `[Handler]`, wiadomość obsługiwana albo wysyłana w złą stronę, system bez konstruktora bez parametrów, `World` / `Net` użyte w konstruktorze, stan gry w polach systemu, `[Sync]` poza komponentem, `async` w systemach. Ważność każdej reguły ustawisz w `.editorconfig` projektu (`dotnet_diagnostic.ME107.severity = none`). Te same błędy dla całego projektu, np. w CI: `dotnet bin/tools/Engine.Tools.dll lint <folder gry>`.

Serwer mówi standardowym LSP, więc można go podłączyć do innych edytorów (`dotnet <silnik>/bin/tools/Engine.Tools.dll lsp`, katalog główny = folder gry). Wyłączysz go w Edycja → Ustawienia → Skrypty.

### Dokumentacja

`build.bat` przy każdym budowaniu generuje stronę dokumentacji w `bin/docs` (po polsku i po angielsku): podręcznik (`docs/manual/<język>/*.md`), ten README, listę reguł analizatora i **dokumentację całego API C#**. API powstaje z komentarzy `///` w `Engine.Managed` (przez `Engine.Managed.xml`), więc zawsze odpowiada kodowi: brak komentarza przy publicznym typie albo składowej jest błędem kompilacji. Strony działają prosto z dysku (wyszukiwarka: Ctrl+K), otwiera je Pomoc → Dokumentacja albo F1 w edytorze kodu. Ręcznie: `dotnet bin/tools/Engine.Tools.dll docs [--out <folder>]`.

W podręczniku link `[World.Get](api:World.Get)` prowadzi do strony API, a `[tekst](plik.md)` do innej strony podręcznika.

### Renderer (`modules/render.vulkan`)

- **Vulkan 1.3 bez SDK.** volk ładuje sterownik w czasie działania. Używane są tylko nowoczesne mechanizmy: dynamic rendering (bez render passów i framebufferów) oraz synchronization2. Oba odpowiadają 1:1 pojęciom z D3D12 i Metal, więc kolejne backendy będą proste.
- **Klatki w locie.** Kilka klatek jest nagrywanych równolegle z pracą GPU. Zasoby usuwane są przez `defer()` dopiero wtedy, gdy GPU na pewno z nich nie korzysta.
- **Shadery w Slangu** (`modules/render.vulkan/shaders`). Kompilują się do SPIR-V podczas budowania, a później z tego samego źródła można generować kod dla Metal i D3D12.
- **Materiały.** Każdy obiekt rysuje skompilowany shader (shader graph albo domyślny materiał silnika) + blok wartości właściwości + do 16 tekstur. Wszystkie shadery dzielą te same bindingi: dane klatki (kamera, macierze, czas, ekran, słońce, ambient), blok materiału i tekstury. Nieprzezroczyste obiekty są grupowane po materiale i siatce (instancing), przezroczyste rysowane od tyłu do przodu.
- **Światło jest w ECS.** Komponenty: `DirectionalLight` (słońce: kolor, natężenie; kierunek z obrotu `Transform`), `AmbientLight` (niebo / horyzont / ziemia), `PointLight` (kolor, natężenie, zasięg), `SpotLight` (+ kąt wewnętrzny i zewnętrzny stożka) i `AreaLight` (prostokąt albo dysk o podanym rozmiarze, jedno- lub dwustronne: miękkie odblaski jak od okna czy ekranu). Światła świecą wzdłuż osi „do przodu” encji (-Z), więc kierunek ustawia się obrotem. Pierwsze `DirectionalLight` to główne światło (słońce), kolejne działają jak dodatkowe. Słońce i ambient trafiają do każdego klienta niezależnie od odległości, pozostałe światła jak zwykłe encje (zasięg widzenia, interpolacja). Encja → Światło dodaje je w edytorze; zaznaczone światło pokazuje zasięg, stożek albo powierzchnię.
- **Ścieżka renderowania: clustered forward.** Widok jest dzielony na siatkę klastrów 16 × 9 kafelków × 24 warstwy głębokości (wykładniczo: blisko cienkie, daleko grube). W każdej klatce CPU przypisuje każde światło do klastrów, do których sięga jego zasięg (prostokąt na ekranie + zakres warstw, potem test kula–AABB klastra), a piksel liczy tylko światła swojego klastra. Dzięki temu tysiące świateł nie spowalniają każdego piksela, a przezroczyste materiały i każdy shader graph działają bez zmian (to nadal forward). Ścieżkę wybiera się w Ustawieniach projektu → Rendering (`RenderPath`): dziś jest jedna, a kolejne (zwykły forward, deferred) dochodzą w `SceneRenderer` jako nowa wartość tego wyboru. Tam też jest limit świateł w widoku (najbliższe wygrywają). Kod: `src/ClusteredForward.cpp` (CPU) i `shaders/lib/me_lighting.slang` (shader).
- **Cienie** (Ustawienia projektu → Rendering → Cienie). Przed widokiem kamery każda klatka rysuje mapy cieni zaplanowane przez `ShadowPlanner` (`src/Shadows.cpp`, sam CPU, z testami w `render_tests`):
  - **Główne światło: kaskady (CSM).** Widok do zasięgu cieni jest dzielony na 1–4 wycinki (mieszanka podziału równego i logarytmicznego), każdy ma warstwę tablicy tekstur głębi. Kaskada to kula opisana na wycinku, więc jej rozmiar nie zmienia się przy obrocie kamery, a środek jest przyciągany do pełnych texeli: krawędzie cieni nie migoczą przy ruchu. Obiekty przed bliską płaszczyzną światła zostają dzięki depth clamp. Cienie wygasają przy końcu zasięgu.
  - **Światła punktowe, reflektory i powierzchniowe: atlas.** Reflektor dostaje jeden kwadratowy kafelek, światło punktowe i powierzchniowe sześć (ściany sześcianu wokół światła). Rozmiar kafelka zależy od tego, ile ekranu zajmuje zasięg światła; kafelki są przydzielane jako bloki o boku potęgi dwójki. Cień dostaje najwyżej „Maks. świateł z cieniem” najbardziej widocznych świateł z `castShadows`.
  - **Pamięć cieni.** Kafelek jest rysowany ponownie tylko wtedy, gdy zmieniło się to, co widzi (hash siatek, materiałów i transformów obiektów w zasięgu i we frustum, osobno dla każdej ściany sześcianu). Statyczna ulica z lampami kosztuje zero przebiegów cieni na klatkę. Materiały przesuwające wierzchołki (wiatr, fale) są zawsze rysowane od nowa.
  - **Filtrowanie** zawsze przez sprzętowe porównanie głębi (sampler porównujący, 2×2 texele na próbkę): *Sprzętowe PCF* z jądrem 1 próbka / 3×3 / 5×5 / 7×7 (4 / 9 / 16 próbek, „optimized PCF” z The Witness) albo *PCSS* dla słońca (wyszukiwanie blokerów, potem PCF o szerokości zależnej od odległości do obiektu: ostre przy kontakcie, miękkie dalej; rozmiar słońca w stopniach). Światła lokalne zawsze używają PCF.
  - **Bias** w texelach mapy, więc te same wartości działają dla każdej kaskady i kafelka: bias głębi odsuwa obiekty od światła w przebiegu cieni, bias normalnej przesuwa odczyt cienia wzdłuż normalnej powierzchni.
  - **Przebieg cieni używa vertex shadera materiału** (z innymi danymi klatki: kamerą jest światło), więc animacja wierzchołków z shader graphu rzuca poprawny cień. Pipeline jest tylko głębi; grafy z alpha clipping mają dodatkowe wejście `psShadow`, które tnie mapę cieni tak samo jak obraz. Przezroczyste materiały cieni nie rzucają.
  - **W ECS:** `DirectionalLight` / `PointLight` / `SpotLight` / `AreaLight` mają pola `castShadows` (słońce domyślnie tak, światła lokalne domyślnie nie: światło punktowe z cieniem to 6 widoków) i `shadowStrength`; `Model` ma w inspektorze „Rzucaj cienie” (bit `kModelNoShadowCasting` w `flags`, w C# `Model.FlagNoShadowCasting`). Cień rzuca tylko pierwsze `DirectionalLight` (główne światło). W Shader Graph cień słońca daje wyjście Shadow node'a Main Light i wejście silnika „Main Light Shadow”.
  - **Czego (jeszcze) nie ma i dlaczego:** VSM/EVSM wymagają map momentów (kolor RG32F/RGBA32F, rozmycie, 2–4× pamięci) i cierpią na przebijanie światła, więc nie pasują do przebiegu tylko głębi; `ShadowFilter` ma na nie miejsce. Bindless nic nie daje przy dwóch teksturach cieni (sens ma dopiero dla tekstur materiałów). Nagrywanie cieni w secondary command buffers z wielu wątków nie opłaca się przy instancjonowanych rysowaniach; większy zysk da culling na GPU + multi-draw indirect, a widoki cieni są już planowane niezależnie od siebie.
  - **Test na GPU:** `render_tests --gpu build\Debug\shadowtest [--validation]` rysuje scenę testową w ukrytym oknie, zapisuje obrazy `.ppm` i sprawdza piksele (cień ciemniejszy od światła, brak acne, PCSS miększy z dala od obiektu, pamięć kafelków).
- **Kilka renderów na klatkę.** Dane każdego `render()` (klatka, materiały, światła, klastry, instancje) są dopisywane do bufora pierścieniowego klatki i dostają własny zestaw deskryptorów, więc jedna klatka może narysować scenę, podglądy i miniatury. Miniatury i podglądy nie mają cieni (ich renderery nie dostają ustawień cieni).
- **Kontrakt na przyszłość:** świat → lista instancji → `SceneRenderer::render`. Potem dojdą culling na GPU i frame graph, a ten podział zostaje.

## Shadery i materiały (Shader Graph)

Moduł `me.shadergraph` (tylko edytor). Shadery układa się z bloków jak w Unity / Unreal, a gra dostaje gotowy SPIR-V: nie kompiluje niczego w trakcie działania.

```
Assets/Woda.shadergraph   graf (JSON)        -> Library/Imported/<id>.shader  (SPIR-V + lista właściwości)
Assets/Woda.mat           graf + wartości    (np. inny kolor, inna tekstura)
Assets/Fale.png           tekstura            -> Library/Imported/<id>.tex     (RGBA8 + mipmapy)
Assets/MojeNody.slang     własne node'y       (funkcje oznaczone // @node)
```

**Tworzenie i użycie.** Projekt → Utwórz → Shader → Shader Graph (Lit / Unlit), potem Utwórz → Materiał (albo PPM na grafie → Utwórz materiał). Materiał przypisujesz w komponencie `Model` (pole `material`) albo przeciągając go z panelu Projekt na model w widoku sceny. `Model.material` może też wskazywać bezpośrednio graf (wtedy z wartościami domyślnymi). Brak materiału = domyślny materiał silnika (kolory wierzchołków × tint).

**Okno Shader Graph** (dwuklik na `.shadergraph`):

| Część | Co robi |
|---|---|
| **Płótno** | PPM albo Spacja: dodaj node (wyszukiwarka, kategorie). Przeciągnięcie z pinu: połączenie; upuszczenie w pustym miejscu otwiera wyszukiwarkę z node'ami pasującymi typem i od razu je łączy. Przeciągnięcie podłączonego wejścia odpina link. Alt+klik na linku: usuń. Środkowy / prawy przycisk: przesuwanie, kółko: zoom, F: pokaż zaznaczone. Ctrl+C/V/X/D, Delete, Ctrl+Z/Y, Ctrl+S. Niepodłączone wejścia mają pola wartości na node'ach. |
| **Vertex / Fragment** | Węzły wyjściowe. Vertex mówi tylko, gdzie jest wierzchołek w przestrzeni obiektu (domyślnie bez zmian): przekształcenie obiekt → świat → ekran silnik robi sam. Fragment: Base Color, Normal, Metallic, Smoothness, Emission, Ambient Occlusion, Alpha, Alpha Clip (Lit), a w Unlit kolor końcowy. |
| **Blackboard** | Właściwości materiału (kolor, tekstura, float, wektory, int, bool). Przeciągnij na płótno, żeby użyć. Nazwa referencyjna (`_BaseColor`) jest kluczem w plikach `.mat`. |
| **Wejścia silnika** | Pod Blackboardem: wartości, które silnik daje każdemu shaderowi, pogrupowane (Kamera, Główne światło, Światła, Otoczenie, Czas, Ekran, Obiekt, Macierze). Przeciągnij na płótno (albo dwuklik), a powstanie mały node z jednym wyjściem, np. „Main Light Direction” czy „Camera Position”. Są też w wyszukiwarce node'ów. |
| **Inspektor grafu** | Graf: Lit/Unlit, nieprzezroczysty/przezroczysty, tryb mieszania, rysowane strony (przód / tył / obie), zapis i test głębi, alpha clipping, przestrzeń normalnej, kolejka. Node: jego ustawienia (np. kod Custom Function). Właściwość: typ, wartość domyślna, suwak, HDR, filtrowanie i zawijanie tekstur. |
| **Podgląd** | Kula / sześcian / płaszczyzna z aktualnym grafem, kompilowanym w tle przy każdej zmianie struktury (obrót: przeciąganie, zoom: kółko). Zmiana samej wartości (pole na node'ie, wartość domyślna właściwości, tekstura) nie kompiluje niczego: podgląd kompiluje się z tymi wartościami jako ukrytymi parametrami materiału, więc reaguje na żywo w trakcie przeciągania. Zapisany shader ma je jako stałe. „Podgląd zaznaczonego node'a" pokazuje wynik jednego node'a. Błędy są przypisane do node'ów (czerwona ramka + opis). „Pokaż wygenerowany kod" pokazuje Slang. |

**Node'y** (ok. 160): Input (stałe, kolor, czas, pozycja / normalna / tangent / kierunek widoku w różnych przestrzeniach, UV, kolor wierzchołka, pozycja na ekranie, ID instancji, przód/tył), **Input > Scene: wartości silnika** (Camera, Main Light = słońce, Ambient, Screen, Object = Transform i tint encji, Transformation Matrix: model / widok / projekcja i odwrotności, Object To Clip), tekstury (Sample Texture 2D / LOD, Triplanar, Texel Size, Texture Asset), Math (basic, advanced, range, round, trygonometria, wektory z Transform między przestrzeniami, Fresnel, Rotate About Axis, interpolacja, pochodne, macierze, fale), Artistic (kontrast, hue, nasycenie, white balance, channel mixer, 22 tryby Blend, maski, normal mapy: blend / strength / from height / from texture / unpack), Procedural (gradient / simple / simplex / fractal noise, Voronoi, elipsa, prostokąt, wielokąt, szachownica), UV (Tiling And Offset, Rotate, Twirl, Spherize, Radial Shear, Polar, Flipbook, Parallax), Channel (Split, Combine, Swizzle, Flip), Logic (Branch, Comparison, And/Or/Not, ...), Lighting (Lit Shading, Main Light Diffuse / Specular, Additional Lights: światła punktowe / reflektory / powierzchniowe z klastra piksela; własne oświetlenie w grafach Unlit, np. toon). Lit Shading i master Lit uwzględniają wszystkie światła.

**Własne node'y**, dwa sposoby:

1. **Custom Function** w grafie: wejścia i wyjścia jako lista typów (`float3 Color, float Amount`), a kod w Slangu wpisany w inspektorze albo funkcja z pliku `.slang`.
2. **Biblioteka node'ów**: dowolny plik `.slang` w Assets (Utwórz → Shader → Biblioteka node'ów Slang daje przykład). Każda funkcja oznaczona komentarzem pojawia się w menu node'ów w kategorii Custom, parametry są wejściami, `out` i wartość zwracana wyjściami:

```hlsl
#include "me_nodes.slang"   // pomocnicze funkcje silnika (szum, blend, kolory); me_core.slang: kamera, słońce, macierze

// @node Effects/Dissolve: Wypala powierzchnię wzdłuż szumu.
float4 Dissolve(float4 Color, float Noise, float Amount /*= 0.5*/, out float Alpha)
{
    Alpha = step(Amount, Noise);
    return Color;
}
```

**Materiały i tekstury w inspektorze.** `.mat`: wybór grafu, wartości jego widocznych właściwości (zmiany widać w scenie i w podglądzie już w trakcie przeciągania, plik zapisuje się po puszczeniu), „reset" wraca do wartości z grafu, podgląd na kuli. Tekstury: typ (kolor sRGB / normal map / dane liniowe), mipmapy, maksymalny rozmiar, podgląd.

**Jak to działa.** Graf jest zamieniany na kod Slang (`CodeGen.cpp`), który definiuje tylko `sgVertex()` i `sgSurface()` i dołącza `shaders/lib/me_graph_main.slang`: tam są punkty wejścia, przekształcenia i oświetlenie (PBR: GGX + Lambert, słońce + ambient + światła z klastra), wspólne z domyślnym materiałem. Po zmianie biblioteki shaderów silnika grafy kompilują się ponownie przy otwarciu projektu. `slangc` (pobierany przy budowaniu silnika) kompiluje go do SPIR-V. Biblioteka shaderów silnika: `modules/render.vulkan/shaders/lib` (`me_core.slang`, `me_lighting.slang`, `me_shadows.slang`, `me_nodes.slang`, `me_graph_main.slang`). Test `shadergraph_tests` kompiluje każdy node we wszystkich wejściach (`vsMain`, `psMain` i `psShadow` dla map cieni).

## Jak dodać nową funkcję

Przykład: leczenie. Cała „sieciowa” robota to deklaracje i jeden handler.

Skrypty tworzysz w edytorze (Projekt → Utwórz) albo zwykłym plikiem w odpowiednim folderze `Scripts/`.

**1. `Scripts/Shared`: dane i wiadomości** (widzą je obie strony)

```csharp
[Component]
public partial struct Mana : IComponent
{
    [Sync(SyncMode.Reliable)] public int Current;   // trafia do wszystkich, którzy widzą encję
    [Sync(SyncMode.OwnerOnly)] public int Regen;    // tylko do właściciela
}

[ServerRpc] public partial record CastHeal(EntityId Target);              // klient -> serwer
[ClientRpc] public partial record Healed(EntityId Target, int Amount);    // serwer -> klienci
```

**2. `Scripts/Server`: logika** (autorytatywna, waliduje wszystko)

```csharp
public sealed class HealSystem : ServerSystem
{
    [Handler]
    void OnCastHeal(Player player, CastHeal msg)
    {
        var self = Net.ViewerOf(player);
        ref var mana = ref World.Get<Mana>(self);
        if (mana.Current < 10 || !World.Has<Health>(msg.Target)) return;
        mana.Current -= 10;                          // zmiana pola = automatyczna replikacja
        World.Get<Health>(msg.Target).Current += 25;
        Net.SendNearby(msg.Target, new Healed(msg.Target, 25));
    }
}
```

**3. `Scripts/Client`: prezentacja i input**

```csharp
public sealed class HealFx : ClientSystem
{
    [Handler] void OnHealed(Healed msg) => /* efekt, liczba nad głową */;
}
// gdzieś w obsłudze inputu:  Net.Send(new CastHeal(target));
```

Nie piszesz serializacji, ID pakietów ani rejestracji. Robi to generator (`Engine.Generators`) i odkrywanie typów przy starcie. Systemy są tworzone automatycznie dla każdej klasy dziedziczącej po `ServerSystem` lub `ClientSystem`.

## Zdarzenia (Event Bus)

Komponent to **stan** (trwa, jest zapisywany w scenie, replikowany), RPC to **wiadomość między serwerem a klientem**. Zdarzenie to trzecia rzecz: jednorazowa informacja „to się stało” dla wszystkich zainteresowanych **w tym samym świecie** (serwer albo jeden klient): inne systemy, UI, dźwięk, questy, statystyki. Bez dodawania na chwilę komponentów do encji tylko po to, żeby przekazać dane.

| Potrzebujesz | Użyj |
|---|---|
| dane, które trwają i mają być widoczne w edytorze / u klientów (HP, ekwipunek) | komponent |
| powiedzieć coś drugiej stronie (klient → serwer, serwer → klienci) | RPC |
| powiedzieć coś reszcie tej samej strony (gracz podniósł przedmiot, przeciwnik zginął, kliknięto przycisk w UI) | zdarzenie |

Typowa interakcja w świecie łączy oba: klient wysyła RPC („otwieram skrzynię”), handler na serwerze sprawdza i emituje zdarzenie `ChestOpened`, a łup, questy i logi reagują na nie każdy u siebie, nie wiedząc o sobie nawzajem.

```csharp
// Scripts/Shared (albo Server / Client, jeśli używa go tylko jedna strona). Projekt → Utwórz → Zdarzenie C#
[Event]
public partial struct ItemPicked : IEvent
{
    public EntityId Player;
    public AssetRef Item;
    public int Count;
}

// emitowanie: w systemie albo w dowolnym kodzie, który ma World
Events.Emit(new ItemPicked { Player = self, Item = item, Count = 1 });

// push: metoda w dowolnym systemie tej strony
[Handler] void OnItemPicked(in ItemPicked e) { ... }

// pull: każdy system ma własny kursor i widzi każde zdarzenie dokładnie raz
foreach (ref readonly var e in Events.Read<ItemPicked>()) { ... }

// obiekt spoza systemów (np. okno UI)
var sub = World.Events.Subscribe<ItemPicked>(OnPicked, "InventoryWindow");
sub.Dispose();  // koniec subskrypcji
```

Dlaczego tak, a nie klasyczny event bus z natychmiastowymi callbackami:

- **Odroczone.** `Emit` tylko kopiuje zdarzenie do kolejki. Handlery uruchamiają się zaraz po tym, jak system, który je wyemitował, skończy swoje wywołanie (i na końcu klatki), w kolejności emisji. Handler może więc tworzyć i usuwać encje, a `ref` do komponentu, który emitujący kod jeszcze trzyma, nadal jest ważny. Zdarzenia wyemitowane w handlerze dochodzą w tym samym przebiegu, po już czekających. Pętla A → B → A jest przerywana po 65 536 zdarzeniach z ostrzeżeniem.
- **Dane jak komponenty.** Struktura bez referencji (liczby, `Vector3`, `EntityId`, `AssetRef`, `FixedString64` na krótki tekst), opisana przez generator. Bez alokacji, czytane w miejscu (`ref readonly`), a edytor pokazuje pola każdego zdarzenia bez dodatkowego kodu.
- **Push i pull.** `[Handler]` do reakcji, `Read<T>()` do przetwarzania partiami w `OnTick` (np. wszystkie trafienia w tej klatce). Zdarzenie można czytać w klatce, w której powstało, i w następnej, potem znika. Dzięki temu czytelnik widzi je niezależnie od tego, czy działa przed czy po emitującym systemie.
- **Lokalne.** Każdy świat ma własną szynę (`World.Events`), nic nie idzie przez sieć i nic nie trafia do hasha schematu. Zmiana struktury zdarzenia działa przy hot reloadzie bez zatrzymywania gry. Subskrypcje z `[Handler]` są podpinane od nowa automatycznie, a te z `Subscribe` zrób ponownie w `OnReload`.

C++ (moduły silnika, np. przyszłe wyzwalacze fizyki) używa tej samej szyny: `world.events().registerType<T>("Nazwa", {ME_FIELD(...)})`, `emit(T{...}, "Moduł")`, `subscribe<T>(fn, "nazwa")`. Odpowiednik w C# to `[Event]` o tej samej nazwie i układzie pól.

**Podgląd w edytorze:** Okno → Analiza → **Zdarzenia** (Ctrl+8), w trybie gry:

- wybór świata (serwer, każdy klient, domyślnie ten w widoku sceny),
- lista typów: ile było w ostatniej klatce, ilu handlerów i czytelników (`R`) ma każdy typ; kliknięcie pokazuje tylko ten typ, jego handlery (liczba wywołań, średni czas) i czytelników,
- dziennik na żywo: klatka, zdarzenie, **kto je wysłał** (`System.Metoda`, moduł albo „Editor”), do ilu handlerów dotarło (pomarańczowe 0 to zdarzenie, którego nikt nie obsłużył), wartości pól; filtr tekstowy, ukrywanie typów, szczegóły zaznaczonego zdarzenia,
- **Pauza** przy typie zatrzymuje tryb gry, gdy takie zdarzenie zostanie wyemitowane w dowolnym świecie, i zaznacza je w dzienniku,
- **Wyślij**: wpisz wartości i wyemituj zdarzenie ręcznie (albo „Emituj ponownie” zaznaczone), np. żeby sprawdzić UI bez grania.

Nagrywanie działa tylko wtedy, gdy okno jest otwarte (albo jest ustawiona pauza na typie). Bez tego zdarzenia kosztują tylko kopię do kolejki. Profiler pokazuje liczniki `Server events` / `Client events` i osobne strefy handlerów.

## Zapis danych: baza danych i Prefs

Komponenty żyją tak długo jak świat. To, co ma przetrwać restart, zapisują dwa mechanizmy (pełny opis z przykładami: podręcznik, rozdział „Zapis danych”):

| Potrzebujesz | Użyj | Gdzie |
|---|---|---|
| dane gry między sesjami serwera: konta, postacie, ekwipunek, gildie, stan świata | `Db` w [ServerSystem](managed/Engine.Managed/Systems/Systems.cs) (moduł `me.database`) | serwer |
| lokalne ustawienia: głośność, klawisze, ostatni serwer | `Prefs` w każdym systemie | klient (i serwer) |

**Baza danych bez SQL.** Rekord to zwykła klasa C# z kluczem. Silnik sam tworzy tabele, kolumny i zapytania:

```csharp
[Persistent("players")]
public sealed class PlayerSave
{
    [Key] public string Account = "";
    [Indexed] public string Name = "";      // własna kolumna z indeksem: szybkie wyszukiwanie
    public int Level = 1;
    public List<string> Items = new();      // listy, zagnieżdżone klasy, Vector3, enumy
}

Db.Save(save);                                                   // nie blokuje ticka
var save = await Db.LoadOrCreateAsync<PlayerSave>(account);      // kod po await: następny tick, wątek serwera
var top = await Db.Query<PlayerSave>().Where(p => p.Level > 10).OrderByDescending(p => p.Level).Take(10).ToListAsync();
Db.Set("world.day", 12);                                         // pojedyncze wartości
```

- **Rekord to JSON** (kolumna `_data`) plus kolumny klucza i pól `[Indexed]`. Dodanie albo usunięcie pola nie wymaga migracji (brakujące pola dostają wartości domyślne klasy), a nowe `[Indexed]` jest wypełniane z zapisanych rekordów. `Where` / `OrderBy` w C# są tłumaczone na SQL dla każdej bazy. Pola indeksowane czyta z kolumny, pozostałe z JSON-a.
- **Zapis w tle.** `Save` robi kopię rekordu i od razu wraca. Jeden wątek zapisuje zebrane zmiany paczkami, w transakcji, co *flush interval* (domyślnie 0,5 s). Odczyt widzi zapisy, które jeszcze czekają, a zapytanie najpierw czeka na zapis. Przy zatrzymaniu serwera wszystko jest dopisywane.
- **Awarie.** Gdy baza nie odpowiada, zapisy czekają i są ponawiane. Jeśli serwer kończy pracę, a baza nadal nie działa, zostają w `Saved/Database/unsaved-*.json` i są zapisywane przy następnym starcie. Zapis odrzucony przez bazę (np. powtórzona wartość `[Indexed(Unique = true)]`) nie blokuje innych i trafia do `Saved/Database/rejected.jsonl`.
- **`await` w systemach.** Każdy świat ma własny `SynchronizationContext`: kod po `await` wraca na wątek świata na początku następnego ticka (serwer) albo klatki (klient). Po zatrzymaniu świata albo hot reloadzie oczekujący kod jest porzucany, więc nie trzyma starego kodu gry w pamięci. Reguła analizatora ME109 ostrzega tylko przed `ConfigureAwait(false)`.

**Gdzie są dane** (Ustawienia projektu → Database, plik `ProjectSettings/Database.json`): osobny profil dla trybu gry i dla serwera z buildu. Domyślnie **SQLite**, czyli jeden plik bez instalowania czegokolwiek (`Saved/Database/editor.db` w projekcie, `Saved/game.db` obok serwera). Na produkcję **PostgreSQL** albo **MySQL / MariaDB**: na tej samej maszynie co serwer gry (np. Docker) albo jako hostowana baza. Kod gry się nie zmienia. `${NAZWA}` w connection stringu to zmienna środowiskowa (hasła poza gitem), a `--db` / `--db-provider` serwera i `ME_DB_CONNECTION` / `ME_DB_PROVIDER` nadpisują profil buildu. Gracze nigdy nie łączą się z bazą, tylko serwer.

Kod bazy jest w C# (`managed/Engine.Managed/Database`, przez ADO.NET). Sterowniki (Microsoft.Data.Sqlite, Npgsql, MySqlConnector) buduje `managed/Engine.DatabaseDrivers` do `bin/managed/Database/`. Są ładowane dopiero przy pierwszym użyciu `Db`, a build gry kopiuje je tylko do serwera (z natywnym SQLite dla platformy buildu). Klient nigdy ich nie dostaje. `managed/Engine.Managed.Tests` testuje całość (`build.bat test`): SQLite zawsze, PostgreSQL i MySQL / MariaDB, gdy `ME_TEST_POSTGRES` / `ME_TEST_MYSQL` zawierają connection stringi.

**Prefs** to zamiennik `PlayerPrefs` z Unity z typami: `Prefs.Get("volume", 0.8f)`, `Prefs.Set("volume", 0.5f)`, `Prefs.Section<GraphicsSettings>()` (cała klasa ustawień, zapisywana sama). Wartością może być wszystko, co da się zapisać jako JSON. Zapis jest automatyczny (sekundę po zmianie i przy zamykaniu) i atomowy, z kopią `.bak`, więc awaria nie psuje pliku. Klient trzyma Prefs w folderze użytkownika (`%APPDATA%\Firma\Gra\prefs.json`), a nie w folderze gry, który bywa tylko do odczytu i jest czyszczony przy aktualizacjach. Ustawienia projektu → Player → *Prefs in the game folder* przełącza na `Saved/prefs.json` obok gry (gry przenośne), a `--user-data <folder>` wybiera dowolny folder. W trybie gry serwer i każdy klient mają osobny plik w `Saved/Prefs/` projektu. Okno → Analiza → Prefs pokazuje je i edytuje, także w trakcie gry.

## Jak działa sieć

| Mechanizm | Jak |
|---|---|
| **Tickrate** | Serwer liczy symulację w stałym kroku (domyślnie 20 Hz, Ustawienia projektu → Network) i co tick wysyła zmiany. Klient aktualizuje się co klatkę. |
| **Delta** | Serwer trzyma per klient i per encja „cień”, czyli to, co klient już potwierdził. Wysyła tylko pola, które się od niego różnią. |
| **Pola `Unreliable`** (pozycja) | Kanał zawodny. Pole jest wysyłane, dopóki klient nie potwierdzi (ACK: najnowszy tick + maska bitowa 32 poprzednich). Zgubiony pakiet nic nie psuje, nie ma retransmisji całych pakietów. |
| **Pola `Reliable` / `OwnerOnly`** (HP, złoto) | Kanał niezawodny i uporządkowany, wysyłane tylko przy zmianie. |
| **AOI (interest management)** | Siatka 2D. Klient dostaje tylko encje w promieniu `interestRadius` od swojego „viewera”, z histerezą przy wychodzeniu. Spawn i despawn są automatyczne. |
| **Budżet pasma** | Snapshot ma ok. 1200 B na klienta na tick. Encje, które się nie zmieściły, dostają wyższy priorytet w następnym ticku. |
| **Kwantyzacja** | `[Quantize(min, max, bits)]`: pozycja zajmuje 24 bity na oś zamiast 32, kąt 12 bitów. |
| **Interpolacja** | Klient renderuje ok. 100 ms w przeszłości i interpoluje między stanami (`ClientNet.TryGetInterpolated`). |
| **RPC** | Typowane wiadomości. ID to hash FNV-1a nazwy, liczony tak samo w C++ i C#. Serwer odrzuca nieznane ID i wiadomości w złym kierunku. |
| **Zgodność wersji** | Przy połączeniu klient i serwer porównują hash schematu (komponenty i wiadomości). Niezgodny klient jest odrzucany. |

Komponenty bez pól `[Sync]` nigdy nie opuszczają serwera. Mogą istnieć tylko w `Game.Server.dll`, której nie dajesz graczom.

`tests/engine_tests.cpp` sprawdza najważniejszą gwarancję: przy 15% utracie pakietów, jitterze, małym budżecie pasma, dodawaniu i usuwaniu komponentów oraz późnym dołączeniu klienta każdy klient dochodzi dokładnie do stanu serwera, który wolno mu widzieć. Sprawdza też, że pola `OwnerOnly` nie wyciekają do innych graczy.

## Fizyka (Jolt Physics)

Fizyka to moduł `me.physics` (`modules/physics.jolt`), który można wyłączyć w projekcie bez fizyki. Fizykę liczy [Jolt Physics](https://github.com/jrouwe/JoltPhysics) 5.6: wielowątkowy, deterministyczny, używany w Horizon Forbidden West i domyślny w Godot 4.6. Komponenty ECS są źródłem prawdy, a Jolt tylko wykonuje obliczenia. Silnik co tick tworzy, zmienia i usuwa ciała tak, żeby zgadzały się z komponentami, a wyniki zapisuje z powrotem do `Transform`. Kod gry nigdy nie widzi typów Jolt.

| Komponent | Co robi |
|---|---|
| `Collider` | Kształt: prostopadłościan, kula albo kapsuła (rozmiar razy `Transform.Scale`, przesunięcie `Center`). Bez `RigidBody` to obiekt statyczny: ściana, drzewo, podłoga. Encja z kolizją, ale bez modelu, jest w grze niewidoczna (sam obszar kolizji). W edytorze jest pokazana konturem. |
| `RigidBody` | Ruch: `Static`, `Kinematic` (przesuwa go kod gry przez `Transform`, np. drzwi czy platformy, i pcha inne ciała) albo `Dynamic` (symulowany: spada, zderza się, można go pchać). Masa, tarcie, sprężystość, tłumienie, grawitacja, blokada obrotu. `Velocity` można zapisać, żeby rzucić ciałem. |
| `CharacterController` | Postać chodząca (Jolt CharacterVirtual): zbocza (`MaxSlope`), schody (`StepHeight`), grawitacja, skok, kontrola w powietrzu, pchanie skrzynek. Gracze sterują nią przez wejście z predykcją (niżej). NPC idą tam, gdzie kod serwera ustawi `Move`. Zapis `Velocity` na serwerze to odrzut. |
| `AlwaysRelevant` | Encja trafia do każdego klienta niezależnie od odległości (podłoga, teren, duże kolizje). |

Z kodu gry (`Physics` w każdym systemie): `Physics.Raycast(origin, direction, maxDistance, out hit)` na serwerze i kliencie oraz `Physics.AddImpulse(entity, impulse)` na serwerze. Serwer symuluje wszystko. Klient niczego nie symuluje: ma te same kształty kolizji (są replikowane) i liczy tylko ruch własnej postaci.

W edytorze kolizje dodajesz jak każdy komponent. Zaznaczona encja pokazuje kształt w widoku sceny: zielony statyczny, niebieski dynamiczny, pomarańczowy kinematyczny, turkusowa postać. Gizmo (pasek widoku sceny) → „Pokazuj wszystkie kształty kolizji” pokazuje wszystkie, a przycisk „Dopasuj do modelu” ustawia rozmiar według modelu.

## Predykcja ruchu gracza

Bez predykcji klient wysyła „chcę iść w prawo”, serwer przesuwa postać przy najbliższym ticku, a klient widzi to dopiero w kolejnym snapshocie. Przy 20 Hz i interpolacji daje to opóźnienie rzędu 100–200 ms plus ping. Z predykcją postać rusza się w tej samej klatce, w której gracz nacisnął klawisz:

1. Kod klienta co klatkę mówi, czego chce gracz: `Net.SetMoveIntent(kierunek, jump)`.
2. Silnik zamienia to na komendy w stałym rytmie (60/s, niezależnie od FPS i tickrate serwera), od razu liczy ruch tym samym kodem fizyki co serwer i wysyła komendy. Każda leci w kilku kolejnych pakietach, więc zgubiony pakiet nic nie kosztuje.
3. Serwer wykonuje te same komendy (maksymalnie tyle, ile pozwala czas, więc przyspieszony klient nic nie zyska) i co tick odsyła stan postaci po ostatniej komendzie.
4. Klient porównuje ten stan ze swoją predykcją dla tej komendy. Jeśli różnica przekracza 2 cm (zablokował go inny gracz, popchnęło coś, serwer go teleportował), wraca do stanu serwera i powtarza komendy, których serwer jeszcze nie widział. Widoczny skok jest wygładzany (Ustawienia projektu → Prediction), a duże różnice (teleport) przeskakują od razu.

Inni gracze i NPC są nadal interpolowani ze snapshotów, bez predykcji, więc nie ma ryzyka ich „przewidzenia” w złym miejscu. Panel Sieć w edytorze pokazuje dla każdego klienta liczbę korekt i niepotwierdzonych komend. Test `character prediction and correction` sprawdza całość przy 80 ms lagu, jitterze i 5% utraty pakietów. Postać rusza się od razu, po zatrzymaniu zgadza się z serwerem z dokładnością do 1 cm, nie ma ani jednej korekty, a teleport z serwera jest poprawiony.

## Moduły i pakiety

Silnik składa się z małego rdzenia (`engine/`: świat, replikacja, sieć w pamięci, zasoby, interfejsy) i **modułów** w `modules/`. Każdy moduł to folder z `module.json` i `CMakeLists.txt`. CMake znajduje je sam, a każdy plik wykonywalny dostaje tylko moduły swojego kontekstu: serwer dedykowany nie ma renderera, a części edytorowe są tylko w edytorze.

| Moduł | Id | Gdzie | Co daje |
|---|---|---|---|
| `physics.jolt` | `me.physics` | serwer, klient, edytor | Jolt Physics: `Collider`, `RigidBody`, `CharacterController`, raycast, predykcja ruchu. W edytorze: kontury kolizji, „Dopasuj do modelu”, strona Physics w Ustawieniach projektu. |
| `net.enet` | `me.net.enet` (wymagany) | serwer, klient | Transport UDP (ENet) dla buildów gry. |
| `scripting.dotnet` | `me.scripting.dotnet` (wymagany) | wszędzie | Hosting .NET i ABI z C# (`NativeApi.h`). |
| `render.vulkan` | `me.render.vulkan` (wymagany) | klient, edytor | Renderer Vulkan 1.3, okno, statystyki rysowania, czas GPU. |
| `profiler` | `me.profiler` | wszędzie | Nagrywanie klatek, okno Profiler, Debugger klatki. |
| `versioncontrol.git` | `me.versioncontrol.git` | edytor | Okno Kontrola wersji, znaczniki zmienionych plików, gałąź na pasku. |
| `modelimport.assimp` | `me.modelimport.assimp` | edytor | Import FBX/glTF/OBJ/... do `.mesh` i jego ustawienia w inspektorze. |
| `shadergraph` | `me.shadergraph` | edytor | Shader Graph (node'y, własne node'y w Slangu), materiały `.mat`, import tekstur do `.tex`. Gry dostają skompilowane shadery i tekstury. |
| `database` | `me.database` | serwer, edytor | Baza danych dla `Db` w C# (SQLite, PostgreSQL, MySQL / MariaDB), strona Database w Ustawieniach projektu, okno Baza danych. Logika i sterowniki są w C# (`managed/`). Serwer, który nie używa `Db`, niczego nie ładuje. |

```jsonc
// modules/<folder>/module.json
{
  "id": "me.profiler", "name": "Profiler", "version": "0.3.0", "category": "Tools",
  "description": "...", "author": "...", "url": "...",
  "dependencies": [],                        // id innych modułów (włączane razem z tym)
  "contexts": ["server", "client", "editor"],
  "required": false,                         // true = nie da się wyłączyć
  "enabledByDefault": true
}
```

```cmake
# modules/<folder>/CMakeLists.txt
add_library(me_moj_modul STATIC src/MojModul.cpp)           # część runtime (serwer/klient)
target_link_libraries(me_moj_modul PUBLIC me_engine)
add_library(me_moj_modul_editor STATIC editor/MojModulEditor.cpp)  # opcjonalna część edytora
target_link_libraries(me_moj_modul_editor PRIVATE me_editor_api me_moj_modul)
me_register_module(RUNTIME_TARGET me_moj_modul RUNTIME_FACTORY createMojModul
                   EDITOR_TARGET me_moj_modul_editor EDITOR_FACTORY createMojModulEditor)
```

Część runtime dziedziczy po `me::RuntimeModule` (`engine/include/me/modules/Module.h`): `configure(ProjectSettings)`, `registerComponents`, `onServerCreated/Destroyed`, `onClientCreated/Destroyed`. Część edytora dziedziczy po `me::editor::EditorModule` (`editor/include/me/editor/EditorModule.h`) i przez `EditorContext` dokłada pozycje menu, okna, strony Ustawień projektu, widżety pól w inspektorze, rysunki w widoku sceny, znaczniki plików, importery zasobów i tekst na pasku stanu. Najprostszy przykład to `modules/versioncontrol.git`, pełny to `modules/physics.jolt`.

**Menedżer pakietów** (Okno → Menedżer pakietów, jak w Unity) ma dwie części:

- **Moduły silnika** włączasz i wyłączasz per projekt. Wybór jest zapisany w `ProjectSettings/Packages.json`, wymagane moduły są zablokowane, a zależności włączają się same. Zmiana działa od razu (bez przebudowy). Komponenty wyłączonego modułu zostają w scenie z danymi, oznaczone „?”, i wracają po ponownym włączeniu. Build gry dostaje ten sam wybór.
- **Pakiety projektu** to kod C# (i zawartość) w `Packages/<id>/`, kompilowany razem ze skryptami gry (`Packages/<id>/Scripts/Shared|Server|Client`). Dodajesz je z gita (adres, opcjonalnie `#tag` albo gałąź), z folderu na dysku albo z rejestru. Skąd pochodzi pakiet, jest zapisane w `Packages.json`, więc po sklonowaniu projektu „Przywróć” pobiera brakujące pakiety. Jest też Aktualizuj i Usuń (do kosza).

```jsonc
// Packages/<id>/package.json
{ "id": "com.example.inventory", "name": "Inventory", "version": "1.0.0",
  "description": "...", "author": "...", "url": "...", "dependencies": ["me.physics"] }
```

**Rejestr** to jeden plik JSON na dowolnym serwerze WWW (np. GitHub Pages). Jego adres wpisujesz na dole Menedżera pakietów, a pakiety z listy instalujesz jednym kliknięciem. Pakiet z `"engineModule": true` to moduł C++: trafia do `modules/` silnika i działa po przebudowie edytora (Narzędzia → Przebuduj edytor ze źródeł). Tak samo działa + Dodaj → „Moduł silnika (C++) z adresu gita...”.

```jsonc
{ "packages": [
  { "id": "com.example.inventory", "name": "Inventory", "version": "1.0.0", "author": "...",
    "description": "...", "git": "https://github.com/example/inventory.git", "tag": "v1.0.0" },
  { "id": "me.audio", "name": "Audio", "version": "0.1.0", "git": "https://github.com/example/me-audio.git",
    "engineModule": true }
] }
```

## Ustawienia projektu

Edycja → Ustawienia projektu (jak Project Settings w Unity). Każda sekcja to osobny plik w `ProjectSettings/`, więc zmiany dobrze widać w diffie i łatwo je scalić w gicie:

| Plik | Zawartość |
|---|---|
| `Player.json` | nazwa gry dla graczy (tytuł okna, nazwa exe), firma, wersja, rozmiar okna, pełny ekran, vsync, gdzie klient trzyma Prefs (folder użytkownika albo folder gry) |
| `Network.json` | port, tickrate, zasięg widzenia (AOI), maks. klientów, budżet snapshotu, opóźnienie interpolacji |
| `Prediction.json` | predykcja postaci gracza: włączona, próg korekty, wygładzanie, odległość teleportu |
| `Physics.json` | grawitacja, kroki symulacji na sekundę, limit ciał, siła pchania przez postacie (strona dodawana przez moduł fizyki) |
| `Rendering.json` | pole widzenia kamery, kolor tła, ścieżka renderowania (clustered forward), maks. liczba świateł w widoku, cienie (`shadows`: filtr, jądro PCF, precyzja głębi, kaskady, zasięg, atlas, pamięć cieni, bias) |
| `Packages.json` | włączone moduły, pakiety projektu i ich źródła, adres rejestru |
| `Database.json` | baza danych trybu gry i serwera z buildu (rodzaj, connection string), co ile zapisywać, jak długo czekać przy zamykaniu (strona dodawana przez moduł bazy danych) |
| `<Inna>.json` | sekcje modułów (silnik zachowuje je, nawet jeśli nie zna modułu) |

Ustawienia z suwakiem mają obok pole liczbowe: suwak obejmuje typowy zakres, a w polu (przeciągnij albo dwuklik i wpisz) można ustawić każdą wartość w granicach, które silnik naprawdę obsługuje. Wartości są sprawdzane i przycinane do tych granic. Tryb gry w edytorze i buildy używają tych samych ustawień: build dostaje je w `game.json`, więc serwer i klient działają dokładnie z tym, co projekt miał w chwili budowania. Stary blok `server` z `.meproject` jest przenoszony automatycznie przy pierwszym otwarciu.

## Profiler i debugger klatki

Moduł `me.profiler`, okno Okno → Analiza → Profiler (Ctrl+7):

- **Nagrywaj / Stop** zapisuje każdą klatkę edytora, każdy tick serwera i każdą klatkę klientów w trybie gry. Bufor jest pierścieniowy: przy długim nagraniu najstarsze klatki wypadają.
- **Wykres klatek** pokazuje czas każdej klatki dla wybranej ścieżki (Editor, Server, Client N). Kliknięcie wybiera klatkę.
- **Oś czasu** pokazuje strefy zagnieżdżone per wątek. Kółko przybliża, przeciąganie przesuwa, a najechanie pokazuje czas.
- **Hierarchia** zbiera wszystkie strefy wybranej klatki (albo kilku ostatnich klatek do niej) w tabelę: łączny i własny czas, % klatki, liczba wywołań. Systemy C# mają osobne strefy (`Gameplay (server)` → `SpawnerSystem.OnTick`).
- **Liczniki**: encje serwera, klienci, wywołania rysowania, instancje, trójkąty, czas GPU.
- **Zapisz / Otwórz** plik `.meprof`. **Eksportuj dla Perfetto** zapisuje format Chrome trace do otwarcia w [ui.perfetto.dev](https://ui.perfetto.dev) albo `chrome://tracing`.

Okno → Analiza → **Debugger klatki** zatrzymuje obraz na wybranym wywołaniu rysowania i pokazuje listę wywołań klatki (siatka, liczba instancji, trójkąty), więc widać, co i w jakiej kolejności się rysuje. Pokazuje też przebieg cieni: kaskady, światła z cieniem, kafelki narysowane i wzięte z pamięci, wywołania rysowania i jego czas GPU. Czas GPU jest mierzony zapytaniami timestamp.

W buildach gry: klient nagrywa po wciśnięciu **F9** (drugie F9 zapisuje `Profiles/client-<data>.meprof`), serwer z `--profile [sekundy]` zapisuje `Profiles/server-<data>.meprof` po upływie czasu albo przy zamknięciu. Pliki otwierasz w edytorze.

Własne strefy w C++: `ME_PROFILE_SCOPE("Nazwa")`, `ME_PROFILE_COUNTER("Nazwa", wartość)` (`me/core/Profiler.h`). Gdy nic nie nagrywa, makro kosztuje jedno sprawdzenie wskaźnika. W C# systemy są mierzone automatycznie.

## Platformy

| Platforma | Edytor | Build gry |
|---|---|---|
| Windows | tak | tak (MSVC) |
| Linux | kod jest przenośny, `build.sh` buduje wszystko na Linuksie | z edytora na Windows przez **WSL**: Ustawienia buildu → Linux pokazuje, czy jest dystrybucja z `cmake`, `c++` i `ninja`, i co doinstalować. Opcja „tylko serwer dedykowany” nie potrzebuje bibliotek okienkowych, czyli dokładnie to, czego zwykle potrzeba na serwerze Linux. |
| macOS | nie | jeszcze nie: potrzebny Mac z Xcode i MoltenVK. Platforma jest na liście, ale oznaczona jako niewspierana. |

Build pod Linuksa kompiluje silnik w WSL (`./build.sh release server|runtime`) i składa foldery `Builds/Linux/<Gra>Server` i `Builds/Linux/<Gra>`. C# jest przenośny, więc skrypty gry są te same. Na serwerze potrzebny jest .NET 8 runtime.

## Odporność na błędy

Pełny „sandbox” (np. każdy moduł w osobnym procesie) spowolniłby każde wywołanie i bardzo utrudnił pisanie kodu, więc silnik ma lekkie warstwy, które w normalnej pracy nic nie kosztują:

1. **Błędy ImGui** (np. niedomknięte `Push/Pop`, przez które wcześniej wywracał edytor przycisk Przyciągaj) nie zatrzymują programu. Edytor zgłasza je w konsoli i naprawia stos UI.
2. **Kod C# gry**: wyjątek systemu jest łapany na granicy C#/C++, wypisany raz (bez spamowania co tick) z pełnym stosem, a gra działa dalej.
3. **Moduły i tryb gry**: każde wywołanie modułu i aktualizacja sesji gry idzie przez `guard()`. Wyjątek C++ albo błąd sprzętowy (np. zły wskaźnik, na Windows przez SEH) kończy tylko tę część: moduł jest wyłączany do ponownego otwarcia projektu, tryb gry się zatrzymuje, raport z minidumpem trafia do `%APPDATA%\MultiEngine\Editor\CrashReports`, a edytor działa dalej. `try` bez wyjątku nic nie kosztuje, a `guard` jest na granicach (raz na moduł na klatkę), nie w gorących pętlach.
4. **Prawdziwy crash** (poza tymi granicami) zapisuje raport i minidump, kopię otwartej sceny z niezapisanymi zmianami i pokazuje komunikat. Niezależnie od tego co ustawiony czas (Ustawienia → domyślnie 60 s) niezapisana scena jest kopiowana do `Library/Recovery`. Przy następnym otwarciu projektu edytor proponuje jej przywrócenie.

Minidump otwierasz w Visual Studio albo WinDbg obok `editor.pdb`. Pomoc → „Pokaż logi edytora i raporty awarii” otwiera folder z raportami.

## Tłumaczenia

Teksty edytora są pisane po angielsku w kodzie (`tr("Save")`, `trf("{} entities", n)`), a tłumaczenia leżą w plikach JSON:

```
editor/locales/<kod>.json            teksty edytora
modules/<moduł>/locales/<kod>.json   teksty modułu (przychodzą razem z modułem)
```

```json
{ "code": "de", "name": "Deutsch", "englishName": "German",
  "strings": { "Save": "Speichern", "{} entities": "{} Entitäten" } }
```

Nowy język: Edycja → Ustawienia... → „Dodaj lub uzupełnij tłumaczenie”, wpisz kod (np. `de`) i nazwę. Edytor zbiera wszystkie teksty z kodu edytora i modułów i zapisuje `editor/locales/de.json` z pustymi wartościami (istniejące tłumaczenia zostają, więc to samo uzupełnia brakujące teksty po aktualizacji silnika). Po wypełnieniu i ponownym uruchomieniu edytora język jest na liście, bez przebudowy. Brakujący tekst pokazuje się po angielsku. Placeholdery `{}` i `%d` muszą zostać w tłumaczeniu.

## Struktura

```
engine/              rdzeń C++ (biblioteka me_engine, zależy tylko od nlohmann_json)
  include/me/net/          BitStream, ITransport, LoopbackNetwork
  include/me/world/        ComponentRegistry, World, EventBus, Transform/Model/Name/ServerOnly/AlwaysRelevant
  include/me/replication/  ServerHost, ClientHost (+ predykcja), Protocol, SpatialGrid, RpcRegistry
  include/me/physics/      PhysicsWorld (interfejs) i komponenty fizyki; implementacja w module
  include/me/assets/       AssetDatabase (.meta + id), Scene/prefab (JSON), Mesh (.mesh)
  include/me/runtime/      IGameModule, PlaySession (= przycisk Play), Project, ProjectSettings
  include/me/modules/      RuntimeModule, ModuleCatalog, ModuleSet (moduły włączone w projekcie)
  include/me/core/         Log, Hash, Input, Profiler (makra ME_PROFILE_*)
modules/             moduły silnika (każdy: module.json, CMakeLists.txt, src/, editor/, locales/)
  physics.jolt/            Jolt Physics + narzędzia fizyki w edytorze
  net.enet/                transport UDP (ENet)
  scripting.dotnet/        DotNetHost (hostfxr), ManagedModule, NativeApi.h (ABI z C#)
  render.vulkan/           renderer Vulkan 1.3, okno, shadery Slang (edytor i klient; serwer go nie ma)
  profiler/                nagrywanie, okna Profiler i Debugger klatki
  versioncontrol.git/      okno Kontrola wersji (tylko edytor)
  modelimport.assimp/      import modeli (tylko edytor)
  shadergraph/             Shader Graph, materiały, import tekstur (tylko edytor) + testy wszystkich node'ów
  database/                Ustawienia projektu → Database i okno Baza danych (logika bazy jest w C#)
cmake/Modules.cmake  wykrywanie i rejestracja modułów (me_register_module, me_link_modules)
runtime/common/      GameRuntime: wczytanie gry z buildu (game.json, ustawienia, moduły)
runtime/server/      GameServer: serwer dedykowany (w buildzie gry jako <Gra>Server.exe)
runtime/client/      GameClient: klient gry z oknem (w buildzie gry jako <Gra>.exe)
editor/              edytor: hub, menu, scena, inspektor, projekt, menedżer pakietów, ustawienia projektu,
                     build & run, obsługa awarii
  src/code/                edytor kodu: dokument, podświetlanie składni, klient LSP
  include/me/editor/       API dla części edytorowych modułów (EditorModule, EditorContext, I18n, Git)
  locales/                 tłumaczenia edytora (<kod>.json)
managed/             C#: Engine.Managed (API dla gry, w tym Db i Prefs), Engine.Generators (generator kodu i reguły lintera),
                     Engine.Tools (serwer językowy, generator dokumentacji, lint), Engine.DatabaseDrivers (sterowniki baz
                     danych → bin/managed/Database), Engine.Managed.Tests (testy bazy danych, Prefs i await bez C++)
docs/manual/         podręcznik (pl, en), z którego powstaje dokumentacja w bin/docs
templates/           szablony nowego projektu i skryptów
tests/               testy silnika, w tym gra przez prawdziwy UDP (+ mała gra w C++ tylko do testów)
build.bat / build.sh budowanie na Windows / Linux
```

Przykładowa gra jest osobnym projektem i repozytorium (`SampleGame`, obok silnika): gracze sterowani WASD, goblin spawnery, walka.

## Co dalej

1. **Linux i macOS.** Edytor na Linuksie (kod jest gotowy, brakuje testów i okien dialogowych), build pod macOS przez MoltenVK na Macu, gotowy obraz Dockera z serwerem.
2. **Więcej fizyki.** Kolizje z siatki modelu (teren, budynki), wyzwalacze (strefy wejścia), warstwy kolizji, połączenia (drzwi na zawiasach), kompensacja lagu przy trafieniach.
3. **Grafika.** Culling widoku kamery i cieni na GPU z multi-draw indirect, przypisywanie świateł do klastrów na GPU (compute) przy bardzo wielu światłach, tekstury z plików modeli przy imporcie, podgrafy (subgraph) w Shader Graph, wartości materiału per encja (komponent), animacje szkieletowe, kolizja kamery z otoczeniem.
4. **Edytor, etap 3.** Zagnieżdżone prefaby (zmiana prefabu aktualizuje encje na scenie), wiele zaznaczonych encji, rodzic/dziecko w hierarchii.
5. **Bezpieczeństwo.** Szyfrowanie i uwierzytelnianie połączeń, rate limiting RPC per gracz, limity rozmiaru i licznik błędnych wiadomości z kickiem.
6. **Optymalizacje pod tłum.** Delta wartości liczbowych względem potwierdzonych, priorytety per typ komponentu, częstotliwość wysyłki zależna od odległości.
7. **Pakiety.** Publiczny rejestr pakietów (jedna strona z listą), wersje i zależności między pakietami, moduły C++ jako gotowe biblioteki bez przebudowy edytora.
