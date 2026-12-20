# Multi Engine

Silnik z architekturą klient–serwer do gier wieloosobowych (aż po MMO) i jednoosobowych. Serwer jest autorytatywny, rdzeń jest w C++, a gameplay piszesz w C# po obu stronach. Gra jednoosobowa to klient, który uruchamia serwer we własnym procesie, więc kod gry jest ten sam. To repozytorium to tylko silnik i edytor. Każda gra jest osobnym projektem we własnym folderze i własnym repozytorium Git.

- **Tryb gry w edytorze (F5)**: serwer i N klientów w jednym procesie, sieć w pamięci z symulowanym lagiem i utratą pakietów.
- **Build gry wieloosobowej**: osobny serwer dedykowany (bez okna) i osobny klient z oknem, łączące się przez UDP (ENet).
- **Build gry jednoosobowej**: sam klient z serwerem lokalnym (sieć w pamięci), menu startowym, pauzą i zapisem gry w slotach (opis w „Gry jednoosobowe”).

```
┌────────────────────────────────────────────────────────────┐
│ Gameplay (C#)  Game.Shared / Game.Server / Game.Client     │  ← tu dodajesz funkcje
├────────────────────────────────────────────────────────────┤
│ Engine.Managed (C#): World, Net, systemy, hot reload       │
│ + assembly pakietów: MultiEngine.Physics / .Rendering /    │
│   .Rendering.Universal / .Database / .Audio / .UI          │
├──────────── pakiety (packages/, biblioteki .dll) ──────────┤
│ me.netcode: replikacja, AOI, RPC, predykcja, tryb Play     │
│ me.net.enet (UDP) · me.scripting.dotnet (.NET, NativeApi)  │
│ me.physics (Jolt) · me.rendering (dane) · me.graphics      │
│ (Vulkan, render graph) · me.render.universal (forward+,    │
│ renderer features) · me.audio (+ Steam Audio) ·            │
│ me.ui (UI gry) · me.navigation (navmesh, agenci) ·         │
│ me.actions · me.interactions · me.projectiles (walka) ·    │
│ me.database · me.profiler ·                                │
│ edytor: me.shadergraph · me.modelimport.assimp · git       │
├────────────── rdzeń (core/, me.core.dll) ──────────────────┤
│ World + ComponentRegistry: komponenty jako surowe bajty    │
│ EventBus, zasoby i sceny, ProjectSettings, Profiler (makra)│
│ system pakietów: katalog, zależności, ładowanie bibliotek  │
└────────────────────────────────────────────────────────────┘
```

Rdzeń jest prawie pusty: wszystko poza nim to **pakiety**, które projekt włącza i wyłącza, a każdy pakiet ma własną dokumentację z przykładem użycia (zob. [Pakiety](#pakiety)).

## Budowanie (Windows, bez IDE)

Wymagania: .NET 8+ SDK, CMake 3.20+ i kompilator MSVC. Wystarczą darmowe „Build Tools for Visual Studio 2026” z komponentem C++ (z Visual Studio 2022 silnik też się zbuduje, ale bez backendu WebGPU: gotowy Dawn wymaga MSVC 14.50+). Pełne IDE nie jest potrzebne. `build.bat` sam znajduje MSVC przez `vswhere` i ustawia środowisko.

```bat
build.bat                  :: silnik C# + C++ (Release): edytor, GameServer, GameClient, testy
build.bat debug            :: to samo w Debug (do debugowania silnika: edytor kilka razy wolniejszy)
build.bat test             :: buduje i uruchamia testy silnika (domyślnie w Debug; build.bat release test: w Release)
build.bat editor           :: buduje i uruchamia edytor (opcjonalnie --project D:\Gry\MojaGra)
build.bat clean
```

Pliki wynikowe trafiają do `build\<Config>\bin\` (C++) oraz `bin\managed\` (C#). Domyślna konfiguracja to Release, żeby edytor używany na co dzień był tym szybkim. Edytor Debug ma `[Debug]` w tytule okna, a konfigurację pokazują też okno „O programie” i narzędzia MCP (`project_info`: `editorBuild`, `editor_state`: `window.build`). `Engine.Tools editor start` uruchamia edytor Release, gdy jest zbudowany (`--config debug` albo `ME_EDITOR_CONFIG=Debug`: Debug). Edytor można też przebudować z poziomu edytora: **Narzędzia → Przebuduj edytor ze źródeł** (zamyka się, buduje w swojej konfiguracji i uruchamia ponownie z tym samym projektem; wynik i błędy kompilatora trafiają do konsoli edytora, który wrócił, a po nieudanym buildzie wraca poprzedni). To samo robi narzędzie MCP `engine_rebuild`, więc asystent AI po zmianie silnika nie musi nikogo prosić o zamknięcie edytora. Skrypty gier i buildy gier robi edytor, `build.bat` ich nie dotyka.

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

### Udostępnianie silnika (deploy.bat)

Żeby ktoś mógł używać silnika bez budowania go ze źródeł:

```bat
deploy.bat                 :: build.bat release + paczka: dist\MultiEngine-<wersja>-<commit>-windows-x64\ i .zip
deploy.bat nobuild         :: bez budowania, pakuje to, co już jest w build\Release
deploy.bat nozip           :: sam folder, bez .zip
```

Paczka to zainstalowany silnik (`cmake --install`, opis w `cmake/Sdk.cmake`): edytor, GameServer i GameClient, biblioteki pakietów, C#, shadery, kompilator shaderów (Slang), szablony, dokumentacja, SDK do pakietów C++ i biblioteki uruchomieniowe MSVC. Źródeł w niej nie ma. Edytor sam rozpoznaje taką kopię (obok `bin\editor.exe` jest `cmake\MultiEngineConfig.cmake`) i bierze wszystko z niej, więc folder można rozpakować gdziekolwiek. Wtedy w menu nie ma „Przebuduj edytor ze źródeł”, a build gry pod Linuksa nie działa (potrzebuje źródeł).

Odbiorca rozpakowuje .zip i uruchamia `MultiEngine.bat`, który sprawdza .NET SDK i startuje edytor. Potrzebuje tylko .NET 8+ SDK i karty z Vulkanem 1.1 lub nowszym (edytor rysuje Vulkanem; poziom Full: Vulkan 1.3 albo 1.2 z rozszerzeniami KHR). Wymagania i pierwsze kroki dla niego są w `PIERWSZE-KROKI.txt` w paczce (źródło: `scripts/deploy/`).

## Projekty gier

Silnik i gra są osobno. Projekt to folder w dowolnym miejscu na dysku (np. obok silnika), zwykle z własnym repozytorium Git:

```
MojaGra/
  MojaGra.meproject     nazwa, wersja silnika
  ProjectSettings/      ustawienia projektu (Player, Network, Physics, ...) i lista pakietów, idzie do gita
  Packages/             pakiety projektu (C# z gita, folderu albo rejestru), każdy z package.json
  MojaGra.sln           skrypty C# (otwórz w VS Code / Rider, jeśli chcesz)
  Assets/               wszystko, czego gra używa: mapy (.map), sceny, prefaby, modele, tekstury...
  Scripts/Shared/       komponenty i wiadomości (serwer + klient)  -> Game.Shared.dll
  Scripts/Server/       systemy serwera (+ komponenty tylko serwera) -> Game.Server.dll
  Scripts/Client/       systemy klienta                             -> Game.Client.dll
  Library/              generowane: skompilowane skrypty, zaimportowane modele (nie idzie do gita)
  Builds/               buildy gry z edytora: serwer + klient (nie idzie do gita)
  Saved/                zapisywane przez tryb gry: baza SQLite i Prefs (nie idzie do gita; usunięcie = start od zera)
```

Projekt nie zawiera ścieżki do silnika. Edytor przy otwarciu zapisuje ją w `Library/Engine.props`. Bez edytora (np. na serwerze CI) wystarczy zmienna środowiskowa `MULTI_ENGINE_DIR`.

Każdy plik w `Assets/` dostaje plik `.meta` ze stałym id. Komponenty odwołują się do modeli i prefabów przez to id (`AssetRef` w C#), więc zmiana nazwy albo przeniesienie pliku nic nie psuje. Nowy projekt tworzysz w edytorze (Plik → Nowy projekt...), z szablonu w `templates/`.

## Edytor

```bat
build.bat editor
```

Pierwsze budowanie pobiera i kompiluje zależności (SDL3, Vulkan, volk, VMA, Dear ImGui, ImGuizmo, assimp, Slang, ENet, Jolt Physics). Trwa to kilka minut, kolejne budowania są przyrostowe. Język zmienisz w Edycja → Ustawienia... → Język (nazwy języków są pisane w nich samych, a etykiety w bieżącym języku).

**Menu** główne:

| Menu | Zawartość |
|---|---|
| **Plik** | Sceny (nowa, otwórz, zapisz, zapisz jako, ustaw jako startową), projekty (nowy, otwórz, sklonuj, ostatnie, zamknij → hub), Ustawienia buildu (Ctrl+Shift+B), Zbuduj i uruchom (Ctrl+B / F7), Wyjście |
| **Edycja** | Cofnij/Ponów, Duplikuj, Usuń, Pokaż zaznaczoną, Zmień nazwę, Graj/Pauza/Krok, **Ustawienia projektu...**, **Ustawienia...** (edytora) |
| **Zasoby** | Utwórz (folder, scena, prefab, skrypty C#), Pokaż w Eksploratorze, Otwórz, Usuń, Importuj nowy zasób, Odśwież (Ctrl+R, razem z kompilacją skryptów), Importuj wszystko ponownie, Otwórz projekt C# |
| **Encja** | Utwórz pustą (Ctrl+Shift+N), Obiekt 3D, Światło (słońce, ambient, punktowe, reflektor, powierzchniowe), Kamera, znacznik serwera, Przenieś do widoku (Ctrl+Alt+F), Utwórz prefab z encji |
| **Komponent** | Dodaj komponent do zaznaczonej encji (pogrupowane: Silnik, przestrzenie nazw gry), Nowy komponent C#... |
| **Okno** | Ogólne (Scena, Gra, Inspektor, Hierarchia, Projekt, Konsola, Akcje wejścia), Multiplayer (Ustawienia gry, Sieć), Menedżer pakietów, Ustawienia buildu, Ustawienia projektu, Analiza (Zdarzenia, Ctrl+8; Prefs; okna pakietów: Profiler, Debugger klatki), Baza danych (Ctrl+9), Kontrola wersji, Przywróć układ okien |
| **Narzędzia** | Menedżer pakietów, Zbuduj skrypty (Ctrl+R), Otwórz projekt C#, Narzędzia budowania (kompilator na tym komputerze, przebudowa silnika z restartem w Release albo Debug, C++ pakietów projektu), Przebuduj edytor ze źródeł, pozycje pakietów |
| **Okno → Asystenci AI (MCP)** | Serwer MCP edytora: jak podłączyć Claude Code / Claude Desktop / Cursor / VS Code, podłączeni klienci, włączanie i wyłączanie narzędzi, tryb tylko do odczytu, historia wywołań (opis w „Asystenci AI (MCP)”) |
| **Pomoc** | Dokumentacja, tutoriale (pierwsze kroki), dokumentacja API C#, przewodnik po skryptach, przewodnik po silniku (ten plik), O programie, folder silnika, logi i raporty awarii |

Pakiety dokładają własne pozycje do tych menu (np. Gizmo → „Pokazuj wszystkie kształty kolizji” robi pakiet fizyki).

**Modeler (graybox).** Pakiet `me.modeler` dokłada do widoku sceny tryby Obiekt / Wierzchołek / Krawędź / Ściana i okno **Modeler** obok Inspektora. Poziom układa się z brył rysowanych prosto w scenie (prostopadłościan, walec, schody, rampa, łuk, ściana z otworem, rzut dowolnego kształtu) z przyciąganiem do siatki i do narożników, a potem edytuje: wyciąganie (Shift+przeciągnięcie gizma), wstawianie, fazowanie, cięcie pętlą, nóż, mostki, scalanie, odejmowanie brył, lustro, malowanie kolorami graybox. Każda bryła ma kolizję `Mesh`, więc od razu da się po niej chodzić w trybie gry. Zaimportowany model (FBX, glTF, ...) modeler zamienia na edytowalną kopię: łączy rozcięte punkty i składa trójkąty w czworokąty. Wszystko cofa Ctrl+Z, a bryły można wyeksportować do OBJ i dopracować w Blenderze. Szczegóły są na stronie pakietu w dokumentacji.

**Hub projektów.** Edytor startuje od listy projektów: otwórz, utwórz nowy z szablonu, dodaj istniejący folder albo sklonuj repozytorium z gita. Plik → Zamknij projekt (hub) wraca do huba. W ustawieniach huba można włączyć otwieranie ostatniego projektu od razu.

**Tryb edycji.** Scena to lista encji z komponentami. Nie ma klas obiektów z własną logiką: przeciwnik z respawnem to encja z komponentami `ServerOnly` + `Spawner` (prefab, ile naraz, co ile sekund), a zachowanie robią systemy C#, które takie encje czytają.

| Panel | Co robi |
|---|---|
| **Hierarchia** | Encje sceny. + Utwórz: pusta encja, obiekt 3D, znacznik serwera (spawner, punkt startu). PPM: zmień nazwę, duplikuj (Ctrl+D), usuń (Del), utwórz prefab. Przeciągnięcie encji na folder w Projekcie robi z niej prefab. |
| **Inspektor** | Komponenty encji, generowane z ich opisu w C#. Dodaj komponent (lista komponentów silnika i gry), X usuwa komponent. Pola: liczby, wektory, kąty w stopniach, kolor, tekst. Pole typu asset (model, prefab) przyjmuje plik przeciągnięty z Projektu albo wybór z listy. Literka przy polu: U/R/O = wysyłane do klientów, S = tylko serwer. Dla zaznaczonego pliku pokazuje jego ustawienia: skala importu modelu, edycja prefabu, podgląd skryptu. |
| **Scena** | Widok 3D (Vulkan) z kamerą edytora, także w trybie gry. PPM + WASD/QE: lot. LPM: wybór. W/E/R: przesuń/obróć/skaluj (gizmo), Świat/Lokalnie, Przyciągaj (PPM: kroki). F: pokaż zaznaczoną. Modele i prefaby z Projektu przeciągasz prosto na ziemię. Światła i kamery mają ikony, a zaznaczona kamera pokazuje, co widzi (frustum). |
| **Gra** | To, co widzi gracz: kamera ze sceny (tryb edycji) albo kamera klienta (tryb gry; przy kilku klientach wybór na pasku okna), bez siatki i nakładek edytora, w wybranych proporcjach (dowolne, 16:9, 16:10, 4:3, 21:9). W trybie gry to okno gracza: kliknięcie w nie daje klawiaturę, mysz i pada temu klientowi, Esc oddaje zablokowaną mysz. Bez kamery: „No cameras rendering”. Zakładka obok Sceny (Ctrl+6); przeciągnięta obok niej pozwala grać i zaznaczać naraz. |
| **Akcje wejścia** | Okno → Ogólne → Akcje wejścia: mapy akcji, akcje i ich bindingi (klawiatura, mysz, pad, „Nasłuchuj”), kompozyty (góra/dół/lewo/prawo, ujemny/dodatni, z modyfikatorem), interakcje (wciśnięcie, puszczenie, przytrzymanie, stuknięcie, wielokrotne stuknięcie), skala. Opis w „Wejście i kamery”. |
| **Projekt** | Pliki projektu: Assets i Scripts. Tworzenie (folder, scena, prefab, komponent C#, system serwera/klienta, wiadomość RPC, zdarzenie), zmiana nazwy (F2), duplikowanie, usuwanie (do kosza), przenoszenie przeciąganiem, wyszukiwanie. Pliki przeciągnięte z Eksploratora do okna edytora są kopiowane do bieżącego folderu. Dwuklik: scena się otwiera, skrypt otwiera się w edytorze kodu. Modele, materiały, shader graphy, prefaby i tekstury mają miniatury zamiast ikon (renderowane w tle po kilka na klatkę, odświeżane, gdy zmienią się ich pliki). |
| **Ustawienia gry** | Liczba klientów i symulowana sieć: opóźnienie, jitter, utrata pakietów (na żywo). Port, tickrate i zasięg widzenia są w Ustawieniach projektu. Kompilacja skryptów. |
| **Konsola** | Logi silnika, C# i kompilacji. Dwuklik na błędzie kompilacji otwiera plik w tej linii. |
| **Sieć** | W trybie gry: kB/s, widoczne encje i snapshoty per klient. |
| **Kontrola wersji** | Git projektu: zmiany (zaznacz pliki, opis, Zatwierdź / Zatwierdź i wypchnij), historia z grafem gałęzi, gałęzie (nowa, przełącz, scal), zdalne repo (adres origin albo „Opublikuj na GitHub” przez GitHub CLI), Pobierz / Ściągnij / Wypchnij. Projekt bez gita można jednym kliknięciem zainicjować. Pliki zmienione od ostatniego commita są oznaczone w panelu Projekt, a gałąź widać na pasku u góry. Logowanie do GitHuba obsługuje sam git (Git Credential Manager). |
| **Ustawienia buildu** | Platforma (Windows, Linux, macOS) ze stanem narzędzi, „tylko serwer dedykowany”, Zbuduj: skrypty + gotowe foldery `Builds/<Platforma>/<Gra>Server` i `Builds/<Platforma>/<Gra>`. Zbuduj i uruchom (Ctrl+B / F7): build, potem serwer i ustawiona liczba klientów, każdy w osobnym procesie, przez prawdziwy UDP. Można też uruchomić sam serwer, dodać klienta albo zatrzymać wszystko. |
| **Menedżer pakietów** | Pakiety silnika (włącz / wyłącz dla projektu) i pakiety projektu (dodaj z gita, folderu albo rejestru, aktualizuj, usuń, zbuduj C++, importuj przykłady). Opis niżej. |
| **Ustawienia projektu** | Player, Network, Prediction, Rendering, Packages i strony pakietów (Physics, Database). Opis niżej. |
| **Zdarzenia** | Okno → Analiza → Zdarzenia (Ctrl+8). W trybie gry: zdarzenia każdego świata na żywo, kto je wysłał, kto odebrał, pauza przy wybranym zdarzeniu, ręczne wysłanie. Opis w „Zdarzenia (Event Bus)”. |
| **Profiler / Debugger klatki** | Okno → Analiza. Opis niżej. |
| **Baza danych** | Okno → Baza danych (Ctrl+9): tabele, wiersze, edycja rekordów, konsola SQL. Opis w „Zapis danych”. |
| **Prefs** | Okno → Analiza → Prefs: lokalne ustawienia serwera i każdego klienta trybu gry (klucz / wartość), z edycją. |

**Skrypty C#.** Nowy skrypt powstaje z szablonu i otwiera się we wbudowanym edytorze kodu (opis niżej; w Ustawieniach można zamiast niego wybrać VS Code, Cursor, Ridera albo domyślną aplikację). Po zapisaniu pliku edytor sam kompiluje projekt (`dotnet build`) i przeładowuje kod: nowy komponent od razu jest na liście „Dodaj komponent”. Jeśli usuniesz albo zepsujesz skrypt, jego komponenty zostają w scenie jako „brak skryptu” z zachowanymi danymi.

**Modele.** FBX, glTF/GLB, OBJ, DAE, 3DS, PLY i STL importuje assimp (tylko w edytorze) do własnego formatu `.mesh` w `Library/Imported`. Gra i serwer nigdy nie wczytują FBX. Modele z kośćmi albo animacją dostają też szkielet (`.skel`) i klipy (`.anim`), a inspektor modelu pokazuje ich listę (opis w „Animacja szkieletowa”). Modele z teksturami (osadzonymi w FBX albo obok pliku) dostają materiały `.mat` z teksturami w folderze `<model> Materials`; modele bez tekstur mają kolory materiałów wypalone w wierzchołki.

**Prefaby** to małe sceny: pierwsza encja jest główna, a pozostałe są zwykle do niej przyczepione (`Attachment`: broń w ręce, koła pojazdu, części budynku). Spawner tworzy przeciwników z prefabu (`World.Instantiate(prefab, pozycja, obrót)` w C# tworzy wszystkie encje prefabu i zwraca główną), a zmiana prefabu w inspektorze działa przy następnym respawnie. Encje postawione na scenie są kopiami (bez zagnieżdżonych prefabów na razie).

**Przyczepianie encji** (`Attachment`: rodzic, przesunięcie, obrót, opcjonalnie kość). Silnik nie ma hierarchii transformów: po symulacji serwer liczy transform przyczepionej encji z transformu rodzica, a klienci rysują ją z interpolowanego transformu rodzica albo jego kości (pakiet `me.animation`), więc obie poruszają się jak jedna. W edytorze przeciągnięcie encji na inną w Hierarchii przyczepia ją w miejscu, w którym stoi, a Hierarchia pokazuje ją pod rodzicem.

**Tryb gry** (F5) zapisuje scenę do pamięci, uruchamia serwer z tą sceną i N klientów, a okno Gra pokazuje (i steruje) pierwszego klienta. Edytowana scena się nie zmienia: po Stop wraca wszystko jak było. Hierarchia i Scena przełączają się między światami (Serwer, Klient N), więc widać, co naprawdę dotarło do każdego klienta, a encje można zaznaczać i przesuwać także w trakcie gry (zmiany znikają po Stop). W trakcie gry zmiana kodu systemów przeładowuje się na żywo, zmiana komponentów działa po Stop.

**Build gry.** Serwer (`<Gra>Server.exe`, bez okna) dostaje `Game.Shared` i `Game.Server`, klient (`<Gra>.exe`) dostaje `Game.Shared` i `Game.Client`. Kod serwera nigdy nie trafia do folderu klienta. Oba foldery mają silnik, zawartość gry i działają bez edytora:

```
SampleGameServer.exe --port 7777 [--bind 0.0.0.0] [--scene Assets/Scenes/X.scene] [--db "<connection string>"] [--db-provider postgres]
SampleGame.exe --connect 192.168.1.10:7777 [--user-data D:\Gracz2]
```

To samo bez linii poleceń: `server.json` obok serwera (`{"port": 7777, "bind": "0.0.0.0"}`) i `client.json` obok klienta (`{"server": "192.168.1.10:7777"}`). Build zapisuje je z portem projektu i nie nadpisuje ich przy kolejnym buildzie; linia poleceń ma pierwszeństwo.

Sterowanie i kamera należą do gry (akcje wejścia z Ustawień projektu, kamera jako encja sceny), więc klient nie ma własnych skrótów poza F9 (nagrywanie profilera). Do uruchomienia potrzebny jest .NET 8+ (runtime).

Skróty: Ctrl+P albo F5 graj/stop, Ctrl+Shift+P albo F6 pauza, Ctrl+Alt+P krok, Ctrl+S / Ctrl+Shift+S zapisz / zapisz jako, Ctrl+N nowa scena, Ctrl+O otwórz scenę, Ctrl+Shift+N nowa encja, Ctrl+Alt+F przenieś do widoku, Ctrl+Z / Ctrl+Y cofnij / ponów, Ctrl+D duplikuj, F2 zmień nazwę, F fokus, Ctrl+R zbuduj skrypty, Ctrl+B albo F7 zbuduj i uruchom, Ctrl+Shift+B ustawienia buildu, Ctrl+1/3/4/5/6 Scena/Inspektor/Hierarchia/Projekt/Gra, Ctrl+Shift+C konsola, Ctrl+7 profiler, Ctrl+8 zdarzenia, Ctrl+9 baza danych, Ctrl+0 kontrola wersji. Ustawienia edytora (język, ostatnie projekty) i układ okien są w `%APPDATA%\MultiEngine\Editor`, nie w silniku ani w projekcie.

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

`build.bat` przy każdym budowaniu generuje stronę dokumentacji w `bin/docs` (po polsku i po angielsku), podzieloną na:

- **tutoriale** (`docs/tutorials/<język>/*.md`): pierwsza gra sieciowa krok po kroku, od pustego projektu do builda, dla osób, które pierwszy raz widzą silnik (Pomoc → Tutoriale albo przycisk **Tutoriale** w hubie); strony mają linki „wstecz / dalej”;
- **podręcznik** rdzenia (`docs/manual/<język>/*.md`): skrypty C#, edytor kodu, zapis danych, pakiety, ten README;
- **strona każdego pakietu** (`packages/<id>/Documentation~/<język>/*.md`): do czego służy, **przykład użycia**, a do tego - dopisane automatycznie z `package.json` i kodu - czego wymaga, kto go wymaga, gdzie działa, jakie ma biblioteki, przykłady do zaimportowania (`Samples~`), jego API C# i nagłówki C++;
- **API C#** z komentarzy `///` w `Engine.Managed` i w assembly pakietów (brak komentarza przy publicznym typie albo składowej jest błędem kompilacji), pogrupowane na rdzeń i pakiety;
- listę reguł analizatora.

Strony działają prosto z dysku (wyszukiwarka: Ctrl+K), otwiera je Pomoc → Dokumentacja, przycisk Dokumentacja w Menedżerze pakietów albo F1 w edytorze kodu. Ręcznie: `dotnet bin/tools/Engine.Tools.dll docs [--out <folder>]`.

W plikach `.md` link `[World.Get](api:World.Get)` prowadzi do strony API, `[Fizyka](package:me.physics)` do strony pakietu, a `[tekst](plik.md)` do innej strony tego samego pakietu albo podręcznika.

### Renderer (`packages/me.graphics`, `packages/me.render.universal`)

- **Vulkan bez SDK, dwa poziomy.** volk ładuje sterownik w czasie działania. Poziom Full (Vulkan 1.3 albo 1.2 z rozszerzeniami KHR) używa dynamic rendering i synchronization2; poziom Compat (Vulkan 1.1+) rysuje te same sceny przez render passy i klasyczne bariery robione w backendzie, z uproszczonymi drogimi efektami (`docs/design/rhi.md`). Renderer pisze do warstwy RHI, nie do Vulkana.
- **Wymagania gier.** Klient gry: karta z Vulkanem 1.1+ (Full: 1.3 albo 1.2 z rozszerzeniami KHR). Z pakietem `me.graphics.webgpu` także Windows bez Vulkana: WebGPU przez Dawn na Direct3D 12 albo Direct3D 11 (poziom funkcji 11), poziom Compat; klient przechodzi na nie sam, gdy Vulkan nie działa, i mówi dlaczego (`client.log`, F3). Wybór, ustawienia i testowanie: podręcznik „Obsługiwany sprzęt i poziomy grafiki” (`docs/manual/pl/10-graphics-hardware.md`). Przeglądarka i mobile: próba renderera w przeglądarce i plan w `docs/design/rhi.md` §13.
- **Klatki w locie.** Kilka klatek jest nagrywanych równolegle z pracą GPU. Zasoby usuwane są przez `defer()` dopiero wtedy, gdy GPU na pewno z nich nie korzysta.
- **Shadery w Slangu** (`packages/me.render.universal/shaders`). Kompilują się do SPIR-V podczas budowania, a później z tego samego źródła można generować kod dla Metal i D3D12.
- **Rozgrzewanie shaderów i trwała pamięć podręczna pipeline'ów.** Sterownik kompiluje pipeline (shader + formaty + stan) dla karty gracza przy pierwszym użyciu, co na nowej karcie albo po aktualizacji sterownika daje przycinki. Silnik tworzy pipeline'y wcześniej (przy pierwszym uruchomieniu, pod ekranem ładowania mapy albo w tle, na kilku wątkach) i trzyma wynik (`VkPipelineCache`) na dysku gracza, więc następny start tylko go wczytuje. Ustawienia projektu → Rendering → Shader Warmup, C# `ShaderWarmup`, projekt i pomiary: `docs/design/pipeline-cache.md`.
- **Materiały.** Każdy obiekt rysuje skompilowany shader (shader graph albo domyślny materiał silnika) + blok wartości właściwości + do 16 tekstur. Wszystkie shadery dzielą te same bindingi: dane klatki (kamera, macierze, czas, ekran, słońce, ambient), blok materiału i tekstury. Nieprzezroczyste obiekty są grupowane po materiale i siatce (instancing), przezroczyste rysowane od tyłu do przodu.
- **Światło jest w ECS.** Komponenty: `DirectionalLight` (słońce: kolor, natężenie; kierunek z obrotu `Transform`), `AmbientLight` (niebo / horyzont / ziemia), `PointLight` (kolor, natężenie, zasięg), `SpotLight` (+ kąt wewnętrzny i zewnętrzny stożka) i `AreaLight` (prostokąt albo dysk o podanym rozmiarze, jedno- lub dwustronne: miękkie odblaski jak od okna czy ekranu). Światła świecą wzdłuż osi „do przodu” encji (-Z), więc kierunek ustawia się obrotem. Pierwsze `DirectionalLight` to główne światło (słońce), kolejne działają jak dodatkowe. Słońce i ambient trafiają do każdego klienta niezależnie od odległości, pozostałe światła jak zwykłe encje (zasięg widzenia, interpolacja). Encja → Światło dodaje je w edytorze; zaznaczone światło pokazuje zasięg, stożek albo powierzchnię.
- **Ścieżka renderowania: clustered forward.** Widok jest dzielony na siatkę klastrów 16 × 9 kafelków × 24 warstwy głębokości (wykładniczo: blisko cienkie, daleko grube). W każdej klatce CPU przypisuje każde światło do klastrów, do których sięga jego zasięg (prostokąt na ekranie + zakres warstw, potem test kula–AABB klastra), a piksel liczy tylko światła swojego klastra. Dzięki temu tysiące świateł nie spowalniają każdego piksela, a przezroczyste materiały i każdy shader graph działają bez zmian (to nadal forward). Ścieżkę wybiera się w Ustawieniach projektu → Rendering (`RenderPath`): dziś jest jedna, a kolejne (zwykły forward, deferred) dochodzą w `SceneRenderer` jako nowa wartość tego wyboru. Tam też jest limit świateł w widoku (najbliższe wygrywają). Kod: `src/ClusteredForward.cpp` (CPU) i `shaders/lib/me_lighting.slang` (shader).
- **Cienie** (Ustawienia projektu → Rendering → Cienie). Przed widokiem kamery każda klatka rysuje mapy cieni zaplanowane przez `ShadowPlanner` (`src/Shadows.cpp`, sam CPU, z testami w `render_tests`):
  - **Główne światło: kaskady (CSM).** Widok do zasięgu cieni jest dzielony na 1–4 wycinki, każdy ma warstwę tablicy tekstur głębi. Domyślnie wycinki są **dopasowane do widocznej głębi**: GPU mierzy zakres i histogram głębi pikseli (pass Depth Range, odczyt 2 klatki później), a planer dzieli kaskady tam, gdzie są piksele (we wnętrzu z oknem texel bliskiej kaskady jest ~3× mniejszy); bez pomiaru: mieszanka podziału równego i logarytmicznego. Kaskada to kula opisana na wycinku z promieniem kwantyzowanym do kroków (z histerezą), więc jej rozmiar nie zmienia się przy obrocie kamery, a środek jest przyciągany do pełnych texeli: krawędzie cieni nie migoczą przy ruchu. *Staggered* rysuje dalsze kaskady po kolei (jedna na klatkę), *Sun direction step* zmienia kierunek słońca cieni krokami (cykl dnia). Obiekty przed bliską płaszczyzną światła zostają dzięki depth clamp. Cienie wygasają przy końcu zasięgu.
  - **Contact shadows** (opcjonalne): krótki promień w stronę słońca po buforze głębi (prepass) domyka cienie tam, gdzie kaskady są za grube; kroki na poziom jakości. Widoki debug w widoku sceny (*Draw mode*): kaskady, gęstość texeli, aktualizacje, maska contact shadows. Podręcznik: „Cienie i oświetlenie globalne” (`docs/manual/pl/12-shadows-and-gi.md`).
  - **Światła punktowe, reflektory i powierzchniowe: atlas.** Reflektor dostaje jeden kwadratowy kafelek, światło punktowe i powierzchniowe sześć (ściany sześcianu wokół światła). Rozmiar kafelka zależy od tego, ile ekranu zajmuje zasięg światła; kafelki są przydzielane jako bloki o boku potęgi dwójki. Cień dostaje najwyżej „Maks. świateł z cieniem” najbardziej widocznych świateł z `castShadows`.
  - **Pamięć cieni.** Kafelek jest rysowany ponownie tylko wtedy, gdy zmieniło się to, co widzi (hash siatek, materiałów i transformów obiektów w zasięgu i we frustum, osobno dla każdej ściany sześcianu). Statyczna ulica z lampami kosztuje zero przebiegów cieni na klatkę. Materiały przesuwające wierzchołki (wiatr, fale) są zawsze rysowane od nowa.
  - **Filtrowanie** zawsze przez sprzętowe porównanie głębi (sampler porównujący, 2×2 texele na próbkę): *Sprzętowe PCF* z jądrem 1 próbka / 3×3 / 5×5 / 7×7 (4 / 9 / 16 próbek, „optimized PCF” z The Witness) albo *PCSS* dla słońca (wyszukiwanie blokerów, potem PCF o szerokości zależnej od odległości do obiektu: ostre przy kontakcie, miękkie dalej; rozmiar słońca w stopniach). Światła lokalne zawsze używają PCF.
  - **Bias** w texelach mapy, więc te same wartości działają dla każdej kaskady i kafelka: bias głębi odsuwa obiekty od światła w przebiegu cieni, bias normalnej przesuwa odczyt cienia wzdłuż normalnej powierzchni.
  - **Przebieg cieni używa vertex shadera materiału** (z innymi danymi klatki: kamerą jest światło), więc animacja wierzchołków z shader graphu rzuca poprawny cień. Pipeline jest tylko głębi; grafy z alpha clipping mają dodatkowe wejście `psShadow`, które tnie mapę cieni tak samo jak obraz. Przezroczyste materiały cieni nie rzucają.
  - **W ECS:** `DirectionalLight` / `PointLight` / `SpotLight` / `AreaLight` mają pola `castShadows` (słońce domyślnie tak, światła lokalne domyślnie nie: światło punktowe z cieniem to 6 widoków) i `shadowStrength`; `Model` ma w inspektorze „Rzucaj cienie” (bit `kModelNoShadowCasting` w `flags`, w C# `Model.FlagNoShadowCasting`). Cień rzuca tylko pierwsze `DirectionalLight` (główne światło). W Shader Graph cień słońca daje wyjście Shadow node'a Main Light i wejście silnika „Main Light Shadow”.
  - **Czego (jeszcze) nie ma i dlaczego:** VSM/EVSM wymagają map momentów (kolor RG32F/RGBA32F, rozmycie, 2–4× pamięci) i cierpią na przebijanie światła, więc nie pasują do przebiegu tylko głębi; `ShadowFilter` ma na nie miejsce. Bindless nic nie daje przy dwóch teksturach cieni (sens ma dopiero dla tekstur materiałów). Nagrywanie cieni w secondary command buffers z wielu wątków nie opłaca się przy instancjonowanych rysowaniach; większy zysk da culling na GPU + multi-draw indirect, a widoki cieni są już planowane niezależnie od siebie.
  - **Test na GPU:** `render_tests --gpu build\Debug\shadowtest [--validation]` rysuje scenę testową w ukrytym oknie, zapisuje obrazy `.ppm` i sprawdza piksele (cień ciemniejszy od światła, brak acne, PCSS miększy z dala od obiektu, pamięć kafelków).
- **Oświetlenie pośrednie w przestrzeni ekranu (SSGI)** (efekt środowiska *Screen Space GI*, jakość Off / Low / Medium / High na poziom jakości, gracz: `GraphicsSettings.ScreenSpaceGI`). Światło odbite od tego, co widać na ekranie, liczone co klatkę w ½ albo ¼ rozdzielczości: horyzonty z maską widoczności (32 sektory na kierunek, stała grubość — światło przechodzi za cienkimi obiektami), światło zasłaniaczy z historii koloru poprzedniej klatki (przed mgłą i przezroczystymi; kolejne odbicia z czasem), niebo / `AmbientLight` w otwartych kierunkach, akumulacja w czasie z wektorami ruchu i filtr bilateralny à-trous. Wynik to harmoniki sferyczne (luminancja L1 + chrominancja L0), które materiał liczy dla własnej normalnej (z normal mapą) w `meIndirectDiffuse`; zastępuje GTAO. Bez wypiekania, z ruchomym słońcem; Full, Compat i WebGPU (Compat / WebGPU najwyżej Medium). Wspólna z SSR infrastruktura ekranowa: piramida głębi, historia koloru z mipami, reprojekcja, upsampling bilateralny (`shaders/lib/me_screen.slang`). Kod: `src/ScreenSpaceGI.cpp`, `shaders/ssgi.slang`; projekt `docs/design/ssgi.md`, podręcznik „Cienie i oświetlenie globalne”.
- **Skinning na GPU.** Encja z meshem ze szkieletem, którą coś pozuje (pakiet `me.animation`), dostaje w `DrawItem` paletę macierzy kości i granice pozy. Pass compute „Skinning” (pierwszy w grafie) deformuje taki mesh raz na klatkę do bufora wierzchołków tej klatki, a wszystkie późniejsze passy (kamera, kaskady, atlas, renderer features) rysują go jak zwykły mesh. Shader graphy widzą więc pozycję po skinningu w przestrzeni obiektu, a pozę sprzed skinningu dają node'y Bind Pose Position / Bind Pose Normal (osobny strumień wierzchołków; dla statycznych meshy to ten sam bufor). Renderer nie zależy od animacji: pyta `me::skinPoseSource()` (`me/rendering/SkinnedPose.h`).
- **Kilka renderów na klatkę.** Dane każdego `render()` (klatka, materiały, światła, klastry, instancje) są dopisywane do bufora pierścieniowego klatki i dostają własny zestaw deskryptorów, więc jedna klatka może narysować scenę, podglądy i miniatury. Miniatury i podglądy nie mają cieni (ich renderery nie dostają ustawień cieni).
- **Render graph** (`me/render/RenderGraph.h`, pakiet `me.graphics`). Każda klatka jest opisana jako passy (Raster, Compute, Transfer, Custom) i zasoby, których używają. Graf sam wstawia bariery i zmiany layoutów, zaczyna i kończy dynamic rendering, odrzuca passy, których wyniku nikt nie czyta, bierze tymczasowe tekstury z puli (tekstury o nienakładających się czasach życia dzielą pamięć) i mierzy czas GPU każdego passa. Budowa grafu to mikrosekundy, więc jest budowany od nowa co klatkę. Frame Debugger przechwytuje z niego całą klatkę krok po kroku.
- **Renderer features**. Między passami pipeline'u (Shadows, Opaque, Grid, Transparent, Final) jest 10 punktów wstrzyknięcia (BeforeRendering … AfterRendering), w których dowolne features dokładają własne passy. Lista jest w Ustawieniach projektu → Rendering → Renderer Features (dodawanie, kolejność, włączanie, pola). Wbudowane: **Full Screen Pass** (efekt wbudowany albo Shader Graph typu Full Screen z node'ami Blit Source i Scene Depth) i **Render Objects** (ponowne rysowanie obiektów z kolejki i warstw renderowania `Model.Layers`, z innym materiałem i testem głębi: obrysy, x-ray). Własne features pisze się **w C#** (klasa `RendererFeature` w skryptach gry, pola publiczne = ustawienia) albo w C++ w pakiecie. Feature tylko opisuje passy (kilka wywołań na klatkę), a całe rysowanie dzieje się w C++, więc feature w C# jest tak samo wydajny jak w C++.
- **Rozszerzenia renderera** (`me/render/RendererExtension.h`). Renderer nie zna terenu, wody ani efektów: pakiety rejestrują w `RendererExtensionRegistry` swoje rozszerzenia, kiedy są włączone, a każdy `SceneRenderer` tworzy ich instancje (i odtwarza je, gdy rejestr się zmieni). Rozszerzenie zbiera dane widoku ze świata, przygotowuje je (upload, culling), dokłada passy compute i rysuje w prepassie, passie nieprzezroczystym, kaskadach słońca i po niebie (powierzchnie wody, widok spod wody). Teren (`me.terrain/render`, `shaders/terrain.slang`) i woda (`me.water/render`, `shaders/water*.slang`) mają kod i shadery w swoich pakietach; efekty (`me.vfx`) przekazują rendererowi efekty do zagrania, a cząsteczki liczy jeszcze renderer (dzielą klastry świateł, sortowanie przezroczystych i pipeline'y shader graphów). Każdy z tych trzech pakietów można wyłączyć w Menedżerze pakietów.
- **Kontrakt na przyszłość:** świat → lista instancji → `SceneRenderer::render` → render graph. Culling na GPU dojdzie jako kolejne passy grafu.

## Shadery i materiały (Shader Graph)

Pakiet `me.shadergraph` (tylko edytor). Shadery układa się z bloków (node'ów), a gra dostaje gotowy SPIR-V: nie kompiluje niczego w trakcie działania.

```
Assets/Woda.shadergraph   graf (JSON)        -> Library/Imported/<id>.shader  (SPIR-V + lista właściwości)
Assets/Woda.mat           graf + wartości    (np. inny kolor, inna tekstura)
Assets/Fale.png           tekstura            -> Library/Imported/<id>.tex     (RGBA8 + mipmapy)
Assets/MojeNody.slang     własne node'y       (funkcje oznaczone // @node)
```

**Tworzenie i użycie.** Projekt → Utwórz → Shader Graph (Lit / Unlit / Full Screen), potem Utwórz → Materiał (albo PPM na grafie → Utwórz materiał). Materiał przypisujesz w komponencie `Model` (pole `material`) albo przeciągając go z panelu Projekt na model w widoku sceny. `Model.material` może też wskazywać bezpośrednio graf (wtedy z wartościami domyślnymi). Brak materiału = domyślny materiał silnika (kolory wierzchołków × tint).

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

**Jak to działa.** Graf jest zamieniany na kod Slang (`CodeGen.cpp`), który definiuje tylko `sgVertex()` i `sgSurface()` i dołącza `shaders/lib/me_graph_main.slang`: tam są punkty wejścia, przekształcenia i oświetlenie (PBR: GGX + Lambert, słońce + ambient + światła z klastra), wspólne z domyślnym materiałem. Po zmianie biblioteki shaderów silnika grafy kompilują się ponownie przy otwarciu projektu. `slangc` (pobierany przy budowaniu silnika) kompiluje go do SPIR-V. Biblioteka shaderów silnika: `packages/me.render.universal/shaders/lib` (`me_core.slang`, `me_lighting.slang`, `me_shadows.slang`, `me_nodes.slang`, `me_graph_main.slang`). Test `shadergraph_tests` kompiluje każdy node we wszystkich wejściach (`vsMain`, `psMain` i `psShadow` dla map cieni).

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

C++ (pakiety silnika, np. strefy fizyki: `TriggerEntered`) używa tej samej szyny: `world.events().registerType<T>("Nazwa", {ME_FIELD(...)})`, `emit(T{...}, "Pakiet")`, `subscribe<T>(fn, "nazwa")`. Odpowiednik w C# to `[Event]` o tej samej nazwie i układzie pól.

**Podgląd w edytorze:** Okno → Analiza → **Zdarzenia** (Ctrl+8), w trybie gry:

- wybór świata (serwer, każdy klient, domyślnie ten w widoku sceny),
- lista typów: ile było w ostatniej klatce, ilu handlerów i czytelników (`R`) ma każdy typ; kliknięcie pokazuje tylko ten typ, jego handlery (liczba wywołań, średni czas) i czytelników,
- dziennik na żywo: klatka, zdarzenie, **kto je wysłał** (`System.Metoda`, pakiet albo „Editor”), do ilu handlerów dotarło (pomarańczowe 0 to zdarzenie, którego nikt nie obsłużył), wartości pól; filtr tekstowy, ukrywanie typów, szczegóły zaznaczonego zdarzenia,
- **Pauza** przy typie zatrzymuje tryb gry, gdy takie zdarzenie zostanie wyemitowane w dowolnym świecie, i zaznacza je w dzienniku,
- **Wyślij**: wpisz wartości i wyemituj zdarzenie ręcznie (albo „Emituj ponownie” zaznaczone), np. żeby sprawdzić UI bez grania.

Nagrywanie działa tylko wtedy, gdy okno jest otwarte (albo jest ustawiona pauza na typie). Bez tego zdarzenia kosztują tylko kopię do kolejki. Profiler pokazuje liczniki `Server events` / `Client events` i osobne strefy handlerów.

## Wejście i kamery

Silnik nie ma wbudowanego sterowania ani kamery gracza. Daje **akcje wejścia** i **kamery jako encje**, a gra łączy je w systemach klienta (pełny opis: Pomoc → Dokumentacja → Wejście i kamery).

**Akcje wejścia** (`ProjectSettings/Input.json`, okno Okno → Ogólne → Akcje wejścia). Akcja to czynność gracza (`Jump`, `Move`, `Look`) typu `Button`, `Axis` albo `Vector2`, z bindingami: klawisz, przycisk myszy, ruch myszy, kółko, gałka, spust, przycisk pada (`Keyboard/Space`, `Mouse/Delta`, `Gamepad/LeftStick`, ...). Kompozyty: `2DVector` (WASD jako wektor), `1DAxis` (dwa klawisze jako oś) i `Modifier` (binding działa tylko z przytrzymanym modyfikatorem, np. PPM + ruch myszy). Interakcje przycisków: wciśnięcie, puszczenie, przytrzymanie (`HoldProgress`), stuknięcie, wielokrotne stuknięcie. Binding może mieć skalę (ujemna odwraca oś), gałki mają martwą strefę.

```csharp
Vector2 move = Input.Action("Move").Vector;
if (Input.Action("Jump").Triggered) ...
if (Input.PressedControl is { } c) Input.Action("Jump").SetBinding(0, c);   // klawisze gracza, zapisywane w Prefs
```

Jest jeden sposób użycia: system klienta czyta stan akcji w `OnTick`. Silnik liczy wszystkie akcje raz na klatkę, zanim ruszy pierwszy system, więc każdy system widzi te same wartości, bez callbacków i bez alokacji. Zdarzenia nie pasują do wartości ciągłych (ruch, rozglądanie się), a przyciski i tak mają pola „w tej klatce” (`Triggered`, `WasPressed`, `WasReleased`). C# liczy akcje z `InputState` (`core/include/me/core/Input.h`: klawisze, mysz, pad z SDL3), który wypełnia okno klienta albo okno Gra w edytorze (`me.graphics`: `InputCollector`). Dla rzeczy, które nie są akcjami, zostaje dostęp do urządzeń (`Input.MousePosition`, `Input.IsDown(Key.F3)`), a `Input.CursorMode` ustawia kursor: wolny, zablokowany do obracania kamerą (`Input.CursorLocked`) albo ograniczony do widoku.

**Kamery** (`Camera` w `me.rendering`): encja z `Camera` (perspektywa / ortograficzna, pole widzenia, zakres, priorytet, kolor tła) i `Transform`. Klient rysuje kamerę o najwyższym priorytecie, patrzącą wzdłuż -Z encji. Kamera jest po stronie klienta: w scenie ma komponent **`ClientOnly`** (`me.netcode`), więc serwer jej nie tworzy, a każdy klient tworzy własną kopię z lokalnym id, zanim wystartuje kod gry (tryb gry: `PlaySession`, build: klient czyta sceny mapy domyślnej). Systemy klienta przesuwają ją dowolnie (`Camera.FindActive(World)`, `Transform.LookAt`, `Camera.ScreenPointToRay`). Bez kamery klient pokazuje „No camera”. Renderer rysuje kilka widoków jednym zestawem zasobów (`SceneRenderer::createTarget` / `setTarget`): tak edytor ma okna Scena i Gra, a później kamery będą mogły rysować do tekstur.

## Zapis danych: baza danych i Prefs

Komponenty żyją tak długo jak świat. To, co ma przetrwać restart, zapisują dwa mechanizmy (pełny opis z przykładami: strona pakietu Baza danych i rozdział „Zapis danych” podręcznika):

| Potrzebujesz | Użyj | Gdzie |
|---|---|---|
| dane gry między sesjami serwera: konta, postacie, ekwipunek, gildie, stan świata | `Db` (pakiet `me.database`) | serwer |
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

**Prefs** to lokalne, typowane ustawienia, które przetrwają restart: `Prefs.Get("volume", 0.8f)`, `Prefs.Set("volume", 0.5f)`, `Prefs.Section<GraphicsSettings>()` (cała klasa ustawień, zapisywana sama). Wartością może być wszystko, co da się zapisać jako JSON. Zapis jest automatyczny (sekundę po zmianie i przy zamykaniu) i atomowy, z kopią `.bak`, więc awaria nie psuje pliku. Klient trzyma Prefs w folderze użytkownika (`%APPDATA%\Firma\Gra\prefs.json`), a nie w folderze gry, który bywa tylko do odczytu i jest czyszczony przy aktualizacjach. Ustawienia projektu → Player → *Prefs in the game folder* przełącza na `Saved/prefs.json` obok gry (gry przenośne), a `--user-data <folder>` wybiera dowolny folder. W trybie gry serwer i każdy klient mają osobny plik w `Saved/Prefs/` projektu. Okno → Analiza → Prefs pokazuje je i edytuje, także w trakcie gry.

## Jak działa sieć

| Mechanizm | Jak |
|---|---|
| **Tickrate** | Serwer liczy symulację w stałym kroku (domyślnie 20 Hz, Ustawienia projektu → Network) i co tick wysyła zmiany. Klient aktualizuje się co klatkę. |
| **Delta** | Serwer trzyma per klient i per encja „cień”, czyli to, co klient już potwierdził. Wysyła tylko pola, które się od niego różnią. |
| **Pola `Unreliable`** (pozycja) | Kanał zawodny. Pole jest wysyłane, dopóki klient nie potwierdzi (ACK: najnowszy tick + maska bitowa 32 poprzednich). Zgubiony pakiet nic nie psuje, nie ma retransmisji całych pakietów. |
| **Pola `Reliable` / `OwnerOnly`** (HP, złoto) | Kanał niezawodny i uporządkowany, wysyłane tylko przy zmianie. |
| **AOI (interest management)** | Siatka 2D. Klient dostaje tylko encje w promieniu `interestRadius` od swojego „viewera”, z histerezą przy wychodzeniu. Spawn i despawn są automatyczne. |
| **Budżet pasma** | Snapshot ma ok. 1200 B na klienta na tick. Encje, które się nie zmieściły, dostają wyższy priorytet w następnym ticku. |
| **Kwantyzacja** | `[Quantize(min, max, bits)]`: pozycja zajmuje 24 bity na oś zamiast 32. Obrót (`Transform.Rotation`, kwaternion, i każde pole `Quaternion`) idzie jako „smallest three”: 2 bity + 3 × 10 bitów, błąd poniżej 0,2°. `[Angle]` zawija kąt do zakresu (zamiast obcinać), więc rosnący bez końca kąt na serwerze dociera do klientów poprawnie. |
| **Interpolacja** | Klient renderuje ok. 100 ms w przeszłości i interpoluje między stanami: pozycję liniowo, obrót przez slerp, oba z tej samej chwili (`ClientNet.TryGetInterpolated`). |
| **RPC** | Typowane wiadomości. ID to hash FNV-1a nazwy, liczony tak samo w C++ i C#. Serwer odrzuca nieznane ID i wiadomości w złym kierunku. |
| **Zgodność wersji** | Przy połączeniu klient i serwer porównują hash schematu (komponenty i wiadomości). Niezgodny klient jest odrzucany. |

Komponenty bez pól `[Sync]` nigdy nie opuszczają serwera. Mogą istnieć tylko w `Game.Server.dll`, której w grze wieloosobowej nie dajesz graczom (gra jednoosobowa ma ją w kliencie, bo uruchamia serwer lokalny).

`tests/engine_tests.cpp` sprawdza najważniejszą gwarancję: przy 15% utracie pakietów, jitterze, małym budżecie pasma, dodawaniu i usuwaniu komponentów oraz późnym dołączeniu klienta każdy klient dochodzi dokładnie do stanu serwera, który wolno mu widzieć. Sprawdza też, że pola `OwnerOnly` nie wyciekają do innych graczy.

## Gry jednoosobowe

Gra jednoosobowa to klient, który uruchamia serwer we własnym procesie (**serwer lokalny**, `LocalServer` w `me.netcode`) i łączy się z nim przez sieć w pamięci. To ten sam `ServerHost` co na serwerze dedykowanym, więc mapy, pakiety, replikacja i kod gry (`Scripts/Shared | Server | Client`) się nie zmieniają. Klient tickuje serwer na swoim wątku przed własną klatką. Tryb gry w edytorze działa tak od zawsze.

| | |
|---|---|
| **Typ gry** | Ustawienia projektu → Player → Typ gry: `multiplayer` (domyślnie: serwer dedykowany + klient), `singleplayer` (sam klient z serwerem lokalnym), `both` (oba). Tryb startu: `auto` (gra lokalna albo połączenie od razu) albo `menu` (decyduje kod gry). |
| **Sesja** | `Session.StartLocal(new LocalGame { Map, Save })`, `Session.Connect(address)`, `Session.Leave()`, `Session.Mode` (None / Local / Remote), zdarzenie `SessionChanged`. Na serwerze `Net.IsLocal`. |
| **Pauza** | `Simulation.Paused` i `Simulation.TimeScale` (serwer), `Session.RequestPause(bool)` i `Net.ServerPaused` (klient). W pauzie serwer nie tickuje, a interpolacja klienta stoi razem z nim. |
| **Zapis gry** | `SaveGames.SaveAsync(slot)` / `LoadAsync` / `List` / `Latest` / `Delete`: wszystkie instancje map, świat globalny, postacie i właściciele graczy, czas symulacji. `[Transient]` pomija stan chwilowy. Pliki `Saves/<slot>.mesave` obok Prefs, zapis atomowy z `.bak`. |
| **Sieć lokalna** | Network → Gra lokalna: 60 Hz, interpolacja 1,5 ticka, bez budżetu snapshotu. Predykcja zostaje. Gracz bez `me.auth` ma konto `local`. |
| **Build** | `singleplayer`: sam folder klienta z `Game.Server.dll` i serwerowymi częściami pakietów. `both`: taki klient + serwer dedykowany. Okno buildu ostrzega, że kod serwera trafia do graczy. |

Opis: podręcznik [Gry jedno- i wieloosobowe](docs/manual/pl/09-single-and-multiplayer.md), tutorial [6. Gra jednoosobowa](docs/tutorials/pl/07-singleplayer.md), projekt: [docs/design/singleplayer.md](docs/design/singleplayer.md).

## Fizyka (Jolt Physics)

Fizyka to pakiet `me.physics` (`packages/me.physics`), który można wyłączyć w projekcie bez fizyki. Fizykę liczy [Jolt Physics](https://github.com/jrouwe/JoltPhysics) 5.6: wielowątkowy, deterministyczny, używany m.in. w Horizon Forbidden West. Komponenty ECS są źródłem prawdy, a Jolt tylko wykonuje obliczenia. Silnik co tick tworzy, zmienia i usuwa ciała tak, żeby zgadzały się z komponentami, a wyniki zapisuje z powrotem do `Transform`. Kod gry nigdy nie widzi typów Jolt.

| Komponent | Co robi |
|---|---|
| `Collider` | Kształt: prostopadłościan, kula, kapsuła albo siatka (`Mesh`: trójkąty modelu z `Library/Imported/<id>.col`, dokładne dla schodów, ramp i geometrii poziomu; ciała dynamiczne zderzają się z jej otoczką wypukłą). Rozmiar razy `Transform.Scale`, przesunięcie `Center`. Bez `RigidBody` to obiekt statyczny: ściana, drzewo, podłoga. Encja z kolizją, ale bez modelu, jest w grze niewidoczna (sam obszar kolizji). W edytorze jest pokazana konturem. |
| `RigidBody` | Ruch: `Static`, `Kinematic` (przesuwa go kod gry przez `Transform`, np. drzwi czy platformy, i pcha inne ciała) albo `Dynamic` (symulowany: spada, zderza się, można go pchać). Masa, tarcie, sprężystość, tłumienie, grawitacja, blokada obrotu. `Velocity` można zapisać, żeby rzucić ciałem. |
| `CharacterController` | Postać chodząca (Jolt CharacterVirtual): zbocza (`MaxSlope`), schody (`StepHeight`), grawitacja, skok, kontrola w powietrzu, pchanie skrzynek. Gracze sterują nią przez wejście z predykcją (niżej). NPC idą tam, gdzie kod serwera ustawi `Move`. Zapis `Velocity` na serwerze to odrzut. |
| `AlwaysRelevant` | Encja trafia do każdego klienta niezależnie od odległości (podłoga, teren, duże kolizje). |
| `Collider` ze strefą (`Trigger`) | Strefa: nic się z nią nie zderza, a wejście i wyjście ciał i postaci to zdarzenia `TriggerEntered` / `TriggerExited` na EventBus (serwer: per instancja mapy, w deterministycznej kolejności, także gdy encja zniknie w strefie albo zmieni mapę; klient: to samo dla tego, co widzi, do efektów). |

Z kodu gry (statyczna klasa `Physics` z assembly `MultiEngine.Physics`, działa na świecie, którego kod się wykonuje): `Physics.Raycast`, `Physics.SphereCast` (np. kamera z kolizją), `Physics.OverlapSphere` / `OverlapBox` (wynik do `Span<EntityId>`, bez alokacji, w kolejności encji) na serwerze i kliencie oraz `Physics.AddImpulse(entity, impulse)` na serwerze; zapytania biorą `ignore` i maskę warstw. **Warstwy kolizji** (`Collider.Layer`, `CharacterController.Layer`, 0..31) mają nazwy i macierz „kto z kim koliduje” w Ustawieniach projektu → Physics; C# dostaje je jako `PhysicsLayers.<Nazwa>` (generowane jak `InputActions`), a zapytania biorą `LayerMask`. Serwer symuluje wszystko. Klient niczego nie symuluje: ma te same kształty kolizji (są replikowane) i liczy tylko ruch własnej postaci.

W edytorze kolizje dodajesz jak każdy komponent. Zaznaczona encja pokazuje kształt w widoku sceny: zielony statyczny, niebieski dynamiczny, pomarańczowy kinematyczny, różowa strefa, turkusowa postać. Gizmo (pasek widoku sceny) → „Pokazuj wszystkie kształty kolizji” pokazuje wszystkie, a przycisk „Dopasuj do modelu” ustawia rozmiar według modelu.

## Nawigacja (navmesh i agenci)

Pakiet `me.navigation` (`packages/me.navigation`): navmesh wypiekany w edytorze z geometrii poziomu (encje **Static** z `Collider`, tereny, wody, bryły `NavModifier`, połączenia `NavLink`) przez [Recast](https://github.com/recastnavigation/recastnavigation), kaflami, w tle i przyrostowo; pliki leżą obok mapy (`Assets/Maps/<Mapa>.navmesh/`). Serwer wczytuje navmesh mapy raz na proces i dzieli go między jej instancje. Agenci to komponenty: `NavAgent` (prędkość, typ agenta, obszary, ruch `Direct` albo przez `CharacterController`), `NavDestination` (cel) i `NavAgentState` (status, prędkość, ile zostało). Kod gry tylko ustawia cele (`Navigation.SetDestination`), a system nawigacji serwera — dane w tablicach, praca rozłożona na wątki instancji, deterministycznie — szuka ścieżek w stałym budżecie węzłów A* na tick, prowadzi agentów korytarzami, omija innych (ORCA) i usypia agentów w uśpionych komórkach. Długie trasy idą po grafie kafli, a tłum do jednego miejsca dzieli jedno pole przepływu; przeszkody `NavObstacle` z wycinaniem przebudowują kafle navmesha tylko w swojej instancji.

Zapytania C# (`Navigation.SamplePosition`, `Raycast`, `Linecast`, `FindPath`, `RandomPointInRadius`, `IsReachable`) działają na serwerze, a na kliencie po włączeniu „Navmesh na klientach” (Ustawienia projektu → Navigation; na mapach streamingowych klient trzyma tylko kafle komórek wokół kamery). W edytorze: okno **Nawigacja** (bake, statystyki, nakładka), w trybie gry agenci w widoku sceny (zaznaczony: ścieżka, rogi, prędkości, status) i ich koszt w oknie Instancje; narzędzia MCP `bake_navmesh`, `navmesh_status`, `find_path`. Przykłady w Menedżerze pakietów: „Patrol and Chase” i „Crowd”.

Opis: dokumentacja pakietu (Pomoc → pakiet Navigation), tutorial [7. Pierwszy NPC chodzący po navmeshu](docs/tutorials/pl/08-first-npc.md), podręcznik [Od kliknięcia do punktu w świecie](docs/manual/pl/11-click-to-world.md), projekt i pomiary: [docs/design/navigation.md](docs/design/navigation.md), [navigation-benchmark.md](docs/design/navigation-benchmark.md).

## Animacja szkieletowa

Pakiet `me.animation` ([dokumentacja](packages/me.animation/Documentation~/pl/index.md)). ECS i animacja się nie gryzą, jeśli rozdzieli się trzy rodzaje danych:

| Dane | Gdzie | Przykład |
|---|---|---|
| **asset** (niezmienny, wspólny) | pliki w `Library/Imported` | szkielet `.skel`, klipy `.anim` (próbkowane 30/s, ścieżki przypięte do kości po nazwie) |
| **stan** (mały, stałego rozmiaru, replikowany) | komponent | `AnimationPlayer`: klip, plik z klipami, prędkość, cross-fade, flagi, licznik startów |
| **dane robocze** (zmiennego rozmiaru, liczone co klatkę) | system pakietu, po `EntityId` | poza lokalna, macierze kości, paleta skinningu, granice pozy |

Kości nie są encjami, a pozy nie są komponentami i nie lecą przez sieć: serwer replikuje tylko to, który klip gra, a każdy klient liczy pozę sam (`AnimationSystem`, `me::HostSystem` dodawany do `ClientHost`). Serwer nie liczy póz, ale zna długości klipów z ich metadanych (`Animation.ClipLength`). Granice pozy pochodzą z prostopadłościanów kości wyliczonych przy imporcie (koszt zależy od liczby kości, a nie wierzchołków), więc cienie i culling widzą animowany model. Deformację robi GPU (opis w „Renderer”).

**Blend trees** (`.blendtree`: 1D po jednym parametrze albo 2D po dwóch, np. chód / bieg / kroki w bok) miksują klipy według parametrów z komponentu `AnimationParameters` (`Animation.SetFloat`); progi i pozycje można wziąć z prędkości korzenia klipów zapisanej przy imporcie. **Materiały z plików:** model z teksturami dostaje folder `<model> Materials` z teksturami i `.mat` na shader graphie `Standard Lit`, a `.mesh` ma części (submeshe) z własnymi materiałami.

Z C#: `Animation.Play(entity, "Run", fade, speed, loop)`, `Animation.Play(entity, blendTree)`, `Animation.SetFloat(entity, "Speed", v)`, `Animation.Stop`, `Animation.SetPaused`, `Animation.TryGetBone(entity, "Hand", out pos, out rot)` (klient: przypinanie przedmiotów do kości), `Animation.ClipLength(model, "Attack")`, `Animation.ClipVelocity(model, "Walk")` (z jaką prędkością klip przesuwał postać, zanim import zrobił go „w miejscu”: do dobrania prędkości odtwarzania bez ślizgania stóp). Import zamienia jednostki pliku na metry (FBX z Mixamo jest w centymetrach) i ma obrót Y (postacie z Mixamo i glTF patrzą w +Z, a przód w silniku to -Z: 180°). Przykład pakietu **Waving Tentacles** ma gotowy model glTF.

**Kontroler animacji** (`.animator`, okno Animator: stany z klipami albo blend trees, przejścia z warunkami na parametrach `float` / `bool` / `trigger`, exit time i przenikaniem, Any State, eventy stanów) to maszyna stanów jako asset. Serwer liczy ją bez póz (zna tylko długości klipów), więc to on wie, w jakim stanie jest encja i kiedy pada event rozgrywki (`AnimationEvent` na EventBus, np. „Hit” w 40% ataku). Klienci dostają w komponencie `Animator` tylko hash stanu i licznik wejść, przenikają do niego sami i sami emitują eventy kosmetyczne (kroki). Z C#: `Animation.UseController`, `SetBool`, `SetTrigger`, `IsInState`, `StateTime`.

**Własne klipy** (`.clip`, okno **Animation**): klucze kości i dowolnych pól komponentów (obrót drzwi, jasność lampy, pola komponentów C# gry), krzywe, eventy i markery, nagrywanie zmian z Inspektora i gizmo, podgląd na encji bez zmiany sceny. Klip animuje też części drzewa encji (`Attachment`), które rozpoznaje po komponencie `AnimationTarget`, więc ten sam klip gra na każdej kopii prefabu. Klip gra od ticku startu zapisanego przez serwer, a pola replikowane, które liczą obie strony, nie są wysyłane w trakcie ruchu (drzwi: jedna wiadomość startu zamiast strumienia `Transform`). W tym samym oknie: pozowanie kości (IK, piny, lustro, biblioteka póz, onion skin, trajektorie), **warstwy poprawek** animacji z plików (poprawki przeżywają ponowny import FBX), redukcja kluczy, wygładzanie, naprawa pętli, kontakty stóp. **Retargeting** (okno Retarget, offline do plików `.clip`): po nazwach kości, humanoid (Mixamo, UE, Rigify, VRM, CMU) albo łańcuchy kości dowolnych stworzeń; pliki BVH (motion capture) importują się jak modele. **Warstwy Animatora**: do trzech maszyn stanów nad bazową, nadpisujące (z maską kości) albo addytywne, z wagą (`Animation.SetLayerWeight`); serwer liczy wszystkie warstwy i ich eventy rozgrywki. Kod edytora w C# ma `AnimationClips` i `Retargeting`, a asystenci AI narzędzia `animation_clip`, `animation_pose`, `animation_retarget`. Opis decyzji i pomiarów: `docs/design/animation-editing.md`.

Dalej: pakiet IK w czasie gry (two-bone, look-at, FABRIK, dopasowanie stóp do podłoża przez raycasty; solvery już są w `IkSolvers.h`), kapsuły trafień na kościach liczone na serwerze na żądanie, LOD aktualizacji póz i kompresja klipów.

## Dźwięk

Pakiety `me.audio` ([dokumentacja](packages/me.audio/Documentation~/pl/index.md)) i `me.audio.steamaudio` ([dokumentacja](packages/me.audio.steamaudio/Documentation~/pl/index.md)). Projekt dźwiękowy jest częścią projektu gry: osobny folder **`Audio/`** obok `Assets/` (`Sources/` z plikami wav / ogg / flac / mp3, `Events/` z eventami `.audioevent`, `Mixer.json` z szynami i snapshotami, `audio.project.json` z ustawieniami i parametrami globalnymi). Kod gry odtwarza eventy, nie pliki. Event to oś czasu: ścieżki z instrumentami, parametry, automatyka, warunki i region pętli, edytowane w oknie **Audio Designer**.

| Dane | Gdzie | Przykład |
|---|---|---|
| projekt dźwiękowy (pliki, eventy, szyny, snapshoty) | `Audio/`, tylko klient w buildzie | `Footsteps.audioevent`: 4 kroki losowo, ±1 półton, max 30 m |
| co gra na encji i z jakimi parametrami | komponenty `AudioEmitter`, `AudioParameters` (replikowane) | serwer: `Audio.Play(door, AudioEvents.Doors.Open)` |
| jednorazowy dźwięk z serwera | RPC do graczy w zasięgu | serwer: `Audio.PlayOneShot(AudioEvents.Explosion, position)` |
| odtwarzanie, miks, 3D | klient: `AudioEngine` (miniaudio) + spatializer (Steam Audio) | `Audio.Start(AudioEvents.Car.Engine, car).SetParameter("Rpm", rpm)` |

ECS wchodzi w to naturalnie: serwer nic nie gra, tylko ustawia dane (`AudioEmitter`). Każdy klient ma własny system audio, który co klatkę bierze słuchacza (`AudioListener` albo kamerę), uruchamia i przesuwa dźwięki emiterów, a dźwięki znikających encji wycisza. Steam Audio podpina się do `me.audio` przez interfejs spatializera (`me/audio/Spatializer.h`), więc można go wyłączyć albo zastąpić innym. Ściany i przeszkody to encje z komponentem `AcousticGeometry` (prostopadłościan z materiałem): Steam Audio liczy z nich okluzję i transmisję dźwięku przez ściany oraz pogłos pomieszczenia, w którym jest słuchacz (symulacja odbić w osobnym wątku). Edytor ma okno Audio Designer, inspektor eventów z podglądem (także 3D), okno Audio Mixer ze snapshotami, stronę Project Settings → Audio i narzędzia MCP `audio_event` / `audio_status`. Klasa `AudioEvents` w C# (generowana z `Audio/Events`) nazywa każdy event.

## UI gry

Pakiet `me.ui` ([dokumentacja](packages/me.ui/Documentation~/pl/index.md)). Menu, HUD-y, ekwipunki i tabliczki nad postaciami. Nie jest to model przeglądarkowy (HTML/CSS z kaskadą). Elementy wiszą na **kotwicach** w rodzicu, a ułożyć coś obok siebie pomagają proste **kontenery** (wiersz, kolumna, siatka, zawijanie). Dokument projektuje się w rozdzielczości referencyjnej i skaluje do ekranu. Style to **klasy bez kaskady selektorów** z **tokenami kolorów** i stanami (hover, pressed, focused, disabled, selected) z płynnymi przejściami. Arkusze stylów (`.meuss`) są wspólne dla wielu dokumentów.

| Dane | Gdzie | Przykład |
|---|---|---|
| ekran, HUD, szablon | `Assets/UI/*.meui` (JSON), okno **Kreator UI** (UI Builder) | `MainMenu.meui`: panel z kolumną przycisków, nawigacja padem |
| co pokazać | komponent `UiDocument` na encji `ClientOnly` (ekran albo świat 3D) | klient: `Ui.Open(UiDocuments.Hud.Asset, flags: UiFlags.SourcePlayer)` |
| gra → UI | **bindingi** do komponentów encji źródłowej, zmienne `$x`, inne elementy `#x` | `HP {Health.current} / {Health.max}`, wartość paska `Health.current / Health.max` |
| UI → gra | zdarzenia na EventBus: `UiClicked`, `UiValueChanged`, `UiSubmitted`, `UiCanceled` + akcje *Send event* z dowolnym zdarzeniem gry | `[Handler] void OnClick(in UiClicked e) { if (e.Element == UiDocuments.MainMenu.Play) ... }` |
| reakcje | zdarzenie gry → akcje (pokaż, ukryj, mrugnij klasą, ustaw tekst) | `Game.DamageTaken` z `Entity = $source` → *Flash* `hit` |

UI dostaje wejście przed kodem gry (`HostSystem::preUpdate`), więc kliknięcie w przycisk nie dochodzi do gry, pisanie w polu tekstowym nie rusza postacią (do tego `InputState` ma teraz tekst z IME i powtórzenia klawiszy), a dokument *Modal* zabiera grze całe wejście. Rysowanie idzie listami rysowania ImGui nad obrazem sceny (interfejs `render::ViewOverlayHooks`) w kliencie, w oknie Gra edytora (także poza trybem gry, jako podgląd) i w kreatorze UI, więc podgląd wygląda jak gra. Kreator UI ma płótno w dowolnej rozdzielczości (presety i przeciąganie rogu ramki), przesuwanie i zmianę rozmiaru myszą, znaczniki kotwic, tryb *Wypróbuj* i inspektor układu, stylu w stanach, bindingów, zdarzeń, reakcji i nawigacji. Zapis od razu przeładowuje dokument wszędzie, także w trwającym trybie gry. Klasa `UiDocuments` w C# (generowana z plików `.meui`) nazywa dokumenty i ich elementy. Narzędzia MCP: `ui_document`, `ui_status`.

## Predykcja ruchu gracza

Bez predykcji klient wysyła „chcę iść w prawo”, serwer przesuwa postać przy najbliższym ticku, a klient widzi to dopiero w kolejnym snapshocie. Przy 20 Hz i interpolacji daje to opóźnienie rzędu 100–200 ms plus ping. Z predykcją postać rusza się w tej samej klatce, w której gracz nacisnął klawisz:

1. Kod klienta co klatkę mówi, czego chce gracz: `Net.SetMoveIntent(kierunek, jump)`.
2. Silnik zamienia to na komendy w stałym rytmie (60/s, niezależnie od FPS i tickrate serwera), od razu liczy ruch tym samym kodem fizyki co serwer i wysyła komendy. Każda leci w kilku kolejnych pakietach, więc zgubiony pakiet nic nie kosztuje.
3. Serwer wykonuje te same komendy (maksymalnie tyle, ile pozwala czas, więc przyspieszony klient nic nie zyska) i co tick odsyła stan postaci po ostatniej komendzie.
4. Klient porównuje ten stan ze swoją predykcją dla tej komendy. Jeśli różnica przekracza 2 cm (zablokował go inny gracz, popchnęło coś, serwer go teleportował), wraca do stanu serwera i powtarza komendy, których serwer jeszcze nie widział. Widoczny skok jest wygładzany (Ustawienia projektu → Prediction), a duże różnice (teleport) przeskakują od razu.

Inni gracze i NPC są nadal interpolowani ze snapshotów, bez predykcji, więc nie ma ryzyka ich „przewidzenia” w złym miejscu. Panel Sieć w edytorze pokazuje dla każdego klienta liczbę korekt i niepotwierdzonych komend. Test `character prediction and correction` sprawdza całość przy 80 ms lagu, jitterze i 5% utraty pakietów. Postać rusza się od razu, po zatrzymaniu zgadza się z serwerem z dokładnością do 1 cm, nie ma ani jednej korekty, a teleport z serwera jest poprawiony.

## Szybkie interakcje w sieci (blok, unik, parowanie, pociski)

Do walki, w której liczą się milisekundy, silnik daje mechanizmy, a nie mechanikę: nie ma w nim parowania, postawy ani zdrowia, jest za to wspólna oś czasu i informacja, kto co widział i kiedy (projekt: `docs/design/realtime-interactions.md`, podręcznik: „Co widzi źródło, cel i widz”, samouczek 10).

- **Czas sieciowy i strumień wejść** (`me.netcode`): `NetTime.Now` w mikrosekundach na serwerze i u klientów, akcje wejścia „Sieć” idą na serwer z chwilą odczytu urządzeń; serwer przycina czasy do zakresu wynikającego ze zmierzonego opóźnienia.
- **Akcje czasowe** (`me.actions`): pliki `.action` z oknami (`Actions.IsInWindow(encja, ActionTags.Guard, czas)` daje tę samą odpowiedź wszędzie), start od chwili wciśnięcia, jedna wiadomość na akcję.
- **Grupy wysokiej wierności** (`NetFidelity`): encje blisko siebie każdy klient pokazuje z jednym, małym opóźnieniem; serwer zna to opóźnienie i trzyma historię ich stanów.
- **Interakcje** (`me.interactions`): `Interactions.Request` w chwili kontaktu, rozstrzygane przez `[InteractionResolver]` gry tak, jak widział cel (`TargetView`), źródło (`SourceView`) albo serwer; klient sędziego zna wynik od razu, widzowie dostają kontakt i zatrzymanie elastyczne.
- **Pociski** (`me.projectiles`): tor liczony z czasu, start wysyłany raz, trafienia oceniane w osi celu.
- **Bezpieczeństwo i telemetria**: limity zdarzeń na kanał, `[InputValidator]`, wykrywanie szybkiego zegara, `NetTelemetry` (eksport JSON, narzędzie MCP `net_telemetry`).

Gra, która tego nie używa, nie płaci nic: bez akcji sieciowych i bez `NetFidelity` nie ma dodatkowych wiadomości ani pracy w ticku.

## Pakiety

Silnik to mały **rdzeń** (`core/`, biblioteka `me.core`: świat i komponenty, zdarzenia, zasoby i sceny, ustawienia projektu, makra profilera i system pakietów) oraz **pakiety** w `packages/<id>/`. Każdy pakiet to folder z `package.json` i bibliotekami współdzielonymi ładowanymi w trakcie działania: `<id>.dll` (runtime: serwer, klient, tryb Play) i `<id>.editor.dll` (edytor), plus opcjonalnie assembly C#. Każdy plik wykonywalny ładuje tylko pakiety swojego kontekstu: serwer dedykowany nie ma renderera, a pakiety edytorowe nie trafiają do buildów.

| Pakiet | Gdzie | Co daje | C# |
|---|---|---|---|
| `me.netcode` | serwer, klient, edytor | replikacja z AOI, RPC, predykcja, sieć w pamięci, sesja Play; czas sieciowy, strumień wejść z dokładnym czasem, predykcja własnych komponentów, grupy wysokiej wierności z historią i poziomami widoku, zatrzymanie elastyczne, limity i walidatory wejść, telemetria graczy | (w rdzeniu C#: `Net`, `[Sync]`, `[ServerRpc]`, `NetTime`, `Inputs`, `NetGroups`, `History`, `NetTelemetry`) |
| `me.net.enet` | serwer, klient | transport UDP (ENet) dla buildów | |
| `me.scripting.dotnet` | wszędzie | hosting .NET, ABI z C# (`NativeApi.h`), assembly pakietów | |
| `me.physics` | wszędzie | Jolt: `Collider`, `RigidBody`, `CharacterController`, strefy (`TriggerEntered` / `TriggerExited`), warstwy kolizji, zapytania (raycast, sphere cast, overlap), predykcja ruchu; narzędzia w edytorze | `MultiEngine.Physics` |
| `me.rendering` | wszędzie | dane wyglądu: `Model`, światła, formaty siatek i materiałów, Ustawienia → Rendering (serwer też, bez GPU) | `MultiEngine.Rendering` |
| `me.graphics` | klient, edytor | RHI z backendem Vulkana (Full: 1.3 albo 1.2 z `VK_KHR_dynamic_rendering` i `VK_KHR_synchronization2`; Compat: 1.1+), okno i wejście (SDL3), ImGui, **render graph** | |
| `me.graphics.webgpu` | klient, edytor | opcjonalny drugi backend: WebGPU przez Dawn (D3D12, D3D11, Vulkan, WARP), poziom Compat; zapas klienta, gdy Vulkan nie działa; build gry ma Dawn (ok. 11 MB) tylko z tym pakietem | |
| `me.render.universal` | klient, edytor | pipeline renderowania: clustered forward, cienie, materiały, **renderer features** | `MultiEngine.Rendering.Universal` |
| `me.terrain` | wszędzie | tereny z mapy wysokości: LOD CDLOD z geomorphingiem, materiał z warstw (reguły wysokości / nachylenia / krzywizny / szumu / masek generatora pod malowaniem, height blend, triplanar), wysokości warstwami (wygenerowane z generatora albo importu RAW / PNG, rzeźbienie na nich, które przeżywa ponowne generowanie), pędzle z erozją, niedestrukcyjne Terrain Volumes (plateau i rampy z chodliwymi nasypami, drogi i rzeki po splajnach, góry, kratery...), kolizja height field (Jolt), `Terrain.Sample` po obu stronach | `MultiEngine.Terrain` |
| `me.water` | wszędzie | powierzchnie wody (ocean, jezioro, rzeka) jako komponenty: deterministyczna symulacja fal wspólna dla serwera i klientów (`Water.Sample`, wyporność ciał), rysowane przez rozszerzenie renderera (fale FFT na GPU, refrakcja, odbicia, widok spod wody) | `MultiEngine.Water` |
| `me.navigation` | wszędzie | navmesh (Recast) wypiekany w tle, kaflami i przyrostowo, oraz agenci (Detour) liczeni przez serwer w systemie danych: tysiące NPC na instancję mapy, ścieżki w stałym budżecie na tick, unikanie (ORCA), ruch `Direct` (tłumy) albo przez `CharacterController`, obszary z kosztami, linki (skoki, drabiny), przeszkody wycinające, uśpione komórki, długie trasy po grafie kafli, pola przepływu, streaming kafli na kliencie; zapytania C# (`SamplePosition`, `Raycast`, `Linecast`, `FindPath`); okno Nawigacja, nakładka i debug agentów w trybie gry | `MultiEngine.Navigation` |
| `me.vfx` | wszędzie | efekty wizualne (VFX Graph): komponent `VisualEffect`, efekty jednorazowe z C#, okno VFX Graph kompilujące grafy do shaderów; cząsteczki liczone i rysowane na GPU przez renderer (światła cząsteczek w klastrach) | `MultiEngine.Vfx` |
| `me.animation` | wszędzie | animacja szkieletowa: szkielety i klipy, `AnimationPlayer`, blend trees, kontroler animacji (maszyna stanów liczona na serwerze, eventy), pozy liczone na klientach (skinning robi `me.render.universal`) | `MultiEngine.Animation` |
| `me.audio` | wszędzie | dźwięk jako projekt dźwiękowy w projekcie gry: folder `Audio/`, eventy dźwiękowe (oś czasu, parametry, automatyka), Audio Designer, mikser ze snapshotami, `AudioEmitter` / `AudioParameters` / `AudioListener`, miniaudio (gra tylko klient) | `MultiEngine.Audio` |
| `me.audio.steamaudio` | klient, edytor | Steam Audio jako spatializer: HRTF (binauralnie), panorama, odległość, pochłanianie przez powietrze, okluzja i transmisja przez `AcousticGeometry`, pogłos pomieszczenia | |
| `me.ui` | klient, edytor | UI gry: dokumenty `.meui` (kotwice, kontenery, skalowanie), style i arkusze `.meuss`, bindingi do komponentów, zdarzenia UI na EventBus, reakcje, nawigacja padem, okno Kreator UI, `UiDocument` (ekran / świat 3D) | `MultiEngine.UI` |
| `me.actions` | wszędzie | akcje czasowe (`.action`): oś czasu z nazwanymi oknami (atak, blok, anulowanie), zdarzenia, root motion, wolumeny; jedna zmiana w sieci na akcję, te same odpowiedzi `IsInWindow` na serwerze i klientach, przewidywany start; okno Akcja | `MultiEngine.Actions` |
| `me.interactions` | wszędzie | rozstrzyganie szybkich interakcji tak, jak widziała je jedna ze stron (`TargetView` / `SourceView` / `ServerTime`), limity kompensacji, resolvery gry (`[InteractionResolver]`), predykcja wyniku u sędziego, kontakt u widzów, Interaction Debugger, przykład Interaction Sandbox | `MultiEngine.Interactions` |
| `me.projectiles` | wszędzie | pociski na znanym torze: start wysyłany raz, zero ruchu w sieci w locie, odcinki (odbicie, przejęcie), trafienia oceniane w osi celu, przewidywany wystrzał | `MultiEngine.Projectiles` |
| `me.database` | serwer, edytor | `Db` (SQLite / PostgreSQL / MySQL), okno Baza danych | `MultiEngine.Database` |
| `me.auth` | wszędzie | konta i logowanie: weryfikacja graczy w handshake, `player.Account`, dostawcy (dev, gość, bilety sesji, własni), bany, reguły wejścia, `Auth.LoginAsync` dla ekranu logowania, bezpieczny magazyn tokenów, Project Settings → Auth | `MultiEngine.Auth` |
| `me.auth.ticket` | wszędzie | własne konta gry: bilety JWT ES256 z usługi kont (`templates/services/AccountService`) | `MultiEngine.Auth.Ticket` |
| `me.auth.oidc` | wszędzie | OpenID Connect / JWT: Supabase, Firebase, Auth0, Keycloak, Cognito, EOS, Google, Apple; PKCE w przeglądarce, device code | `MultiEngine.Auth.Oidc` |
| `me.auth.webhook` | wszędzie | weryfikacja przez własny backend albo PlayFab | `MultiEngine.Auth.Webhook` |
| `me.auth.steam` | wszędzie | konta Steam (bilety Web API; Steamworks SDK podaje twórca) | `MultiEngine.Auth.Steam` |
| `me.profiler` | wszędzie | nagrywanie (strefy, GPU, próbkowanie C++), okna Profiler i Frame Debugger, zdalny profiler | |
| `me.shadergraph` | edytor | Shader Graph, materiały, import tekstur | |
| `me.terrain.graph` | edytor | grafy terenu (`.terraingraph`): szum, kształty, matematyka, filtry, erozja hydrauliczna i termiczna, maski; liczone w przestrzeni świata, wielowątkowo i deterministycznie (sąsiednie tereny bez szwów), podgląd na żywo; wyłączona: tereny zachowują to, co wygenerowano | |
| `me.modelimport.assimp` | edytor | import FBX / glTF / OBJ / ... do `.mesh` (+ szkielet `.skel` i klipy `.anim`) | |
| `me.modeler` | edytor | modelowanie i graybox w edytorze: kształty rysowane w widoku sceny, edycja punktów / krawędzi / ścian, operacje boolowskie, edytowalne kopie zaimportowanych modeli; pliki `.polymesh` kompilowane do `.mesh` i siatek kolizji `.col` | |
| `me.versioncontrol.git` | edytor | okno Kontrola wersji | |

Każdy pakiet ma w dokumentacji własną stronę z przykładem użycia (`packages/<id>/Documentation~`) i, gdzie to ma sens, przykłady do zaimportowania (`Samples~`: Falling Boxes, Zones and Queries, Orbiting Lights, Renderer Features (C#), Visit Counter, Chat, Effect Nodes, Login Screen, Interaction Sandbox).

```jsonc
// packages/<id>/package.json (tak samo w Packages/<id>/ projektu)
{
  "id": "me.physics", "displayName": "Physics (Jolt)", "version": "0.4.0", "engine": "0.4.0",
  "category": "Simulation", "description": "...",
  "dependencies": { "me.netcode": "^0.4.0" },   // zakresy: ^ ~ >= = *
  "contexts": ["server", "client", "editor"],
  "native": ["runtime", "editor"],              // me.physics.dll, me.physics.editor.dll
  "managed": ["MultiEngine.Physics"],           // assembly C# ładowane z silnikiem
  "samples": [ { "displayName": "Falling Boxes", "description": "...", "path": "Samples~/FallingBoxes" } ]
}
```

```cmake
# packages/<id>/CMakeLists.txt (albo Packages/<id>/Native/CMakeLists.txt w projekcie, z find_package(MultiEngine))
me_add_package(
    TARGET physics
    SOURCES src/PhysicsPackage.cpp ...
    EDITOR_SOURCES editor/PhysicsEditor.cpp
    RUNTIME_FACTORY createPhysicsPackage
    EDITOR_FACTORY createPhysicsEditor)   # czyta package.json: nazwy bibliotek, zależności, punkty wejścia
```

Biblioteka runtime udostępnia obiekt dziedziczący po `me::Package` (`core/include/me/packages/Package.h`): `configure(ProjectSettings)`, `registerComponents`. Pakiety rozszerzają się nawzajem przez interfejsy: kto chce wiedzieć o światach serwera i klienta, dziedziczy też po `me::NetcodeHooks` (pakiet me.netcode); renderer features rejestruje się w `RendererFeatureRegistry` (me.render.universal). API pakietu to po prostu jego publiczne nagłówki (`include/`). Biblioteka edytora dziedziczy po `me::editor::EditorPackage` (`editor/include/me/editor/EditorPackage.h`) i przez `EditorContext` dokłada menu, okna, strony Ustawień projektu, widżety inspektora, rysunki w widoku sceny, znaczniki plików, importery zasobów i tekst na pasku stanu. Najprostszy przykład to `packages/me.versioncontrol.git`, pełny to `packages/me.physics`, a najmniejszy pakiet budowany poza silnikiem - `tests/sdk_project/Packages/com.example.hello`.

**Pakiety bez źródeł silnika.** `build.bat` instaluje po każdym budowaniu **SDK** (`build/<Config>/sdk`: nagłówki, biblioteki importu, `MultiEngineConfig.cmake`). Ktoś, kto dostał skompilowany silnik, dodaje pakiet bez przebudowy edytora:

- C#: `Packages/<id>/Scripts/Shared|Server|Client` (kompiluje się z grą) albo gotowe assembly w `Packages/<id>/Plugins/Managed/` wpisane w `"managed"`;
- C++: `Packages/<id>/Native/CMakeLists.txt` z `find_package(MultiEngine)` i `me_add_package` - edytor buduje go sam (Menedżer pakietów → Build, `scripts/build-package.bat`) do `Library/PackageBuilds/<id>` i ładuje; albo gotowe biblioteki w `Packages/<id>/Plugins/windows-x64/`, wtedy nie trzeba nawet kompilatora.

Przy ładowaniu silnik sprawdza wersję ABI pakietu (`kPackageAbiVersion`), więc biblioteka zbudowana dla innej wersji silnika jest odrzucana z komunikatem. `build.bat test` buduje przykładowy pakiet z SDK, poza drzewem silnika, i sprawdza, że silnik go ładuje.

**Menedżer pakietów** (Narzędzia → Menedżer pakietów) ma dwie części:

- **Pakiety silnika** włączasz i wyłączasz per projekt (też w Ustawieniach projektu → Packages). Wybór jest zapisany w `ProjectSettings/Packages.json`, wymagane pakiety są zablokowane, a zależności włączają się same. Zmiana działa od razu (bez przebudowy). Komponenty wyłączonego pakietu zostają w scenie z danymi, oznaczone „?”, i wracają po ponownym włączeniu. Build gry dostaje ten sam wybór (`game.json`) i tylko biblioteki włączonych pakietów.
- **Pakiety projektu** w `Packages/<id>/`: + Dodaj → z gita (adres, opcjonalnie `#tag` albo gałąź) albo z folderu, albo z rejestru. Skąd pochodzi pakiet, jest zapisane w `Packages.json`, więc po sklonowaniu projektu „Przywróć” pobiera brakujące pakiety. Jest też Aktualizuj i Usuń (do kosza). W szczegółach pakietu: dokumentacja, zależności, Build (C++) i **Przykłady → Importuj** (kopia do `Assets/Samples/<pakiet>/<przykład>`, której skrypty kompilują się z grą).

**Rejestr** to jeden plik JSON na dowolnym serwerze WWW (np. GitHub Pages). Jego adres wpisujesz na dole Menedżera pakietów, a pakiety z listy instalujesz jednym kliknięciem.

```jsonc
{ "packages": [
  { "id": "com.example.inventory", "name": "Inventory", "version": "1.0.0", "author": "...",
    "description": "...", "git": "https://github.com/example/inventory.git", "tag": "v1.0.0" }
] }
```

## Asystenci AI (MCP)

Edytor ma wbudowany serwer **MCP** (Model Context Protocol) na `http://127.0.0.1:47100/mcp`, tylko dla tego komputera. Asystent AI (Claude Code, Claude Desktop, Cursor, VS Code) podłączony do edytora korzysta z jego narzędzi. Może przeglądać i zmieniać scenę i komponenty (każda zmiana to krok cofania), pisać skrypty C# i kompilować je z listą błędów, uruchamiać tryb gry, grać za gracza (`play_input`, sekwencja `inputs` w `play_run`) i podglądać świat serwera, robić zrzuty okien Scena i Gra, budować grę i czytać dokumentację oraz API C#. Serwer działa od startu edytora, także w hubie.

```text
claude mcp add --transport http multi-engine http://127.0.0.1:47100/mcp     (Claude Code)
bin\tools\Engine.Tools.exe mcp                                              (Claude Desktop i inne klienty stdio)
```

**Okno → Asystenci AI (MCP)** ma gotowe konfiguracje do skopiowania, listę podłączonych klientów, włączanie i wyłączanie pojedynczych narzędzi, tryb tylko do odczytu i historię wywołań.

**Mniej tokenów i błędów.** Wyniki narzędzi to zwięzły JSON. Asystent zagląda do kodu bez czytania całych plików (`csharp_outline`, `csharp_find`, `files_search`) i zmienia tylko potrzebne fragmenty (`file_edit`). Błędy kompilatora i reguły silnika sprawdza w sekundę bez budowania (`csharp_check`, przez serwer języka C# edytora kodu). Wiele encji tworzy i zmienia jednym wywołaniem (`scene_create_entities`, `scene_update_entities`), a grę testuje jednym `play_run`: tryb gry działa kilka sekund albo do warunku i wraca podsumowanie błędów, logu i zmian w świecie serwera. Nowe projekty mają `AGENTS.md` i `CLAUDE.md` z zasadami silnika i projektu, a serwer udostępnia gotowe prompty z `templates/prompts` (w Claude Code jako komendy `/mcp__multi-engine__new_feature`, `fix_errors`, `review_scene`, `test_play`).

**AGENTS.md i API dla asystentów.** Część `AGENTS.md` między znacznikami `<!-- multi-engine:generated:begin/end -->` pisze edytor (otwarcie projektu, zmiana pakietów, zmiana typu gry): wersja silnika, typ gry, włączone pakiety z opisem i stronami dokumentacji, mapa API i zasada „nie zgaduj API silnika, sprawdź je”. Reszty pliku nie rusza. `api_overview` i `Library/AI/api-overview.md` to mapa API pakietów projektu (jedna linia na typ), a `csharp_api_search` przeszukuje tylko pakiety projektu (reszta na żądanie, oznaczona). Bez edytora to samo daje `Engine.Tools api <nazwa>`, `api-overview`, `docs list` / `docs read <id>` (czytają XML-e dokumentacji z `bin/managed` i Markdown, więc działają też w skompilowanym silniku bez źródeł).

**Narzędzia pakietów.** Serwer MCP jest częścią edytora, a narzędzia dokładają pakiety. Część edytorowa pakietu rejestruje je w `EditorPackage::registerTools` (API: `editor/include/me/editor/EditorTools.h`, niezależne od MCP), a C# gry i pakietów przez atrybut `[EditorTool]` na metodzie statycznej. Pakiety silnika dodają `git_*`, `db_*`, `physics_*`, `profiler_record`, `shadergraph_*` / `material_create`, `model_import` i `modeler_*` (bryły graybox, ich edycja, operacje boolowskie). Wyłączony pakiet zabiera swoje narzędzia, a klienci dostają powiadomienie o zmianie listy. Szczegóły i przykłady są w podręczniku: Pomoc → Dokumentacja → Asystenci AI (MCP).

## Ustawienia projektu

Edycja → Ustawienia projektu. Każda sekcja to osobny plik w `ProjectSettings/`, więc zmiany dobrze widać w diffie i łatwo je scalić w gicie:

| Plik | Zawartość |
|---|---|
| `Player.json` | nazwa gry dla graczy (tytuł okna, nazwa exe), firma, wersja, rozmiar okna, pełny ekran, vsync, gdzie klient trzyma Prefs (folder użytkownika albo folder gry) |
| `Input.json` | akcje wejścia: mapy, akcje, bindingi, kompozyty, interakcje, martwa strefa gałek, próg wciśnięcia (okno Akcje wejścia) |
| `Network.json` | port, tickrate, zasięg widzenia (AOI), maks. klientów, budżet snapshotu, opóźnienie interpolacji |
| `Prediction.json` | predykcja postaci gracza: włączona, próg korekty, wygładzanie, odległość teleportu |
| `Physics.json` | grawitacja, kroki symulacji na sekundę, limit ciał, siła pchania przez postacie, warstwy kolizji i ich macierz (strona dodawana przez pakiet fizyki; C#: `PhysicsLayers`) |
| `Rendering.json` | ścieżka renderowania (clustered forward), maks. liczba świateł w widoku, cienie (`shadows`: filtr, jądro PCF, precyzja głębi, kaskady, zasięg, atlas, pamięć cieni, bias) |
| `Packages.json` | włączone pakiety silnika, pakiety projektu i ich źródła, adres rejestru |
| `Database.json` | baza danych trybu gry i serwera z buildu (rodzaj, connection string), co ile zapisywać, jak długo czekać przy zamykaniu (strona dodawana przez pakiet bazy danych) |
| `<Inna>.json` | sekcje pakietów (silnik zachowuje je, nawet jeśli nie zna pakietu) |

Ustawienia z suwakiem mają obok pole liczbowe: suwak obejmuje typowy zakres, a w polu (przeciągnij albo dwuklik i wpisz) można ustawić każdą wartość w granicach, które silnik naprawdę obsługuje. Wartości są sprawdzane i przycinane do tych granic. Tryb gry w edytorze i buildy używają tych samych ustawień: build dostaje je w `game.json`, więc serwer i klient działają dokładnie z tym, co projekt miał w chwili budowania. Stary blok `server` z `.meproject` jest przenoszony automatycznie przy pierwszym otwarciu.

## Profiler, debugger klatki i wydajność w grze

Pakiet `me.profiler` (okna Okno → Analiza → **Profiler**, Ctrl+7, i **Frame Debugger**) i statystyki wydajności w rdzeniu (`me/core/Performance.h`, C# `MultiEngine.Performance`), które działają zawsze, także bez profilera. Rozdział podręcznika „Szukanie problemów z wydajnością i renderowaniem” opisuje, od czego zacząć; szczegóły i pomiary: [docs/design/profiler-frame-debugger.md](docs/design/profiler-frame-debugger.md), [docs/design/profiler-benchmark.md](docs/design/profiler-benchmark.md).

| Gdzie | Co | Jak |
|---|---|---|
| edytor | **Profiler: oś czasu** | strefy per wątek (z plikiem i linią: Ctrl+klik otwiera źródło, z tekstem / liczbą i pamięcią C# zaalokowaną w strefie), czekanie (GPU, swapchain, present) wyróżnione, tory **GPU** z passami i grupami etykiet (kaskady, kafelki atlasu, systemy VFX) na zegarze CPU (skalibrowane znaczniki czasu Vulkana); klik w strefę GPU otwiera ten pass we Frame Debuggerze |
| edytor | **Profiler: tabele** | Hierarchia (wywołania, total, self, GC Alloc, maks., % klatki), widok odwrócony, wywołujący / wywoływani, wyszukiwanie, próg, „najwolniejsze klatki”, **Porównanie** (dwa zakresy albo dwa pliki) |
| edytor | **Moduły** | liczniki pogrupowane przez pakiety, które je rejestrują (renderowanie, pamięć, sieć, fizyka, nawigacja, audio, animacja, assety, UI, skrypty, własne pakiety), wykresy po klatkach |
| edytor | **Pamięć** | sterty GPU z budżetami, każda tekstura i bufor z nazwą, rozmiarem i miejscem utworzenia, pula grafu, sterta C#, proces; migawki i ich porównanie |
| edytor | **Funkcje (próbki)** | próbkowanie C++ 1 kHz (Windows, nazwy z PDB): każda funkcja z czasem własnym i całkowitym i strefą, w której go spędziła |
| edytor | **Głębokie profilowanie C#** | skrypty gry budowane ze strefą w każdej metodzie (tylko w edytorze, nigdy w buildzie gry) |
| edytor | **Frame Debugger** | przechwycenie klatki widoku Scene / Game: każdy pass grafu, grupy etykiet, każde polecenie (draw, dispatch, kopia, czyszczenie), tekstury przed i po każdym kroku (kanały, zakres, histogram, mipy, warstwy, plastry 3D, głębia, tryby wizualizacji, różnica, eksport PNG / EXR), stan potoku z nazwami z refleksji, bufory jako tabela albo surowo, **odtworzenie do dowolnego polecenia**, podświetlenie tego, co narysował draw, **historia piksela**; przechwycenie w RenderDoc, gdy edytor działa pod nim |
| gra (C#) | **`Performance`** | czas klatki, FPS, CPU, GPU, czekanie, draw calle, encje, pamięć, GC, ping, jitter, utrata pakietów, statystyki serwera; własne metryki (`Performance.Metric("AI", Unit.Milliseconds)`, `Measure()`, `Set`), obserwowane strefy (`Watch`), średnie / percentyle / 1% low i historia bez alokacji, skoki z przyczynami, `Summary()`, CSV |
| gra (UI) | **`Chart`** (me.ui) | linia, obszar, słupki z kolorem według progów, słupki skumulowane, histogram, sparkline; powiązanie ze statystyką po nazwie bez kodu albo dane z C#; **`DebugHud`**: teksty, wartości i wykresy bez dokumentu; próbka **Performance Overlay** pod skrótem |
| buildy | nagrania i benchmarki | klient: **F9** → `Profiles/client-*.meprof`; serwer: `--profile [s]`; oba: `--benchmark <s> <plik.csv>` (CSV klatek i podsumowanie statystyk, potem wyjście), `--remote-profiler [port]` (edytor: Profiler → Zdalnie: nagranie i statystyki działającej gry, tylko localhost, z tokenem), `--debug-hud` |
| AI (MCP) | narzędzia | `profiler_record`, `profiler_start` / `profiler_stop` (strefy, passy GPU, moduły, funkcje), `performance_stats`, `frame_capture`, `frame_debugger_inspect` |
| C++ | strefy | `ME_PROFILE_SCOPE`, `ME_PROFILE_FUNCTION`, `ME_PROFILE_SCOPE_TEXT`, `ME_PROFILE_SCOPE_VALUE`, `ME_PROFILE_WAIT`, metryki `perf::metric` / `perf::Measure` (`me/core/Performance.h`); bez nagrywania strefa kosztuje jedno sprawdzenie wskaźnika |

Nowy pass albo nowa funkcja renderera pojawia się we Frame Debuggerze i na torze GPU sama (struktura klatki pochodzi z render graphu i listy poleceń RHI); test pokrycia (`frame_capture_tests` w `build.bat test`) pilnuje, żeby każdy pass, zasób i potok miał nazwę. Co zrobić, żeby własny pass był czytelny: rozdział podręcznika, sekcja „Dla autorów funkcji renderera”.

## Platformy

| Platforma | Edytor | Build gry |
|---|---|---|
| Windows | tak | tak (MSVC) |
| Linux | kod jest przenośny, `build.sh` buduje wszystko na Linuksie | z edytora na Windows przez **WSL**: Ustawienia buildu → Linux pokazuje, czy jest dystrybucja z `cmake`, `c++` i `ninja`, i co doinstalować. Opcja „tylko serwer dedykowany” nie potrzebuje bibliotek okienkowych, czyli dokładnie to, czego zwykle potrzeba na serwerze Linux. |
| macOS | nie | jeszcze nie: potrzebny Mac z Xcode i MoltenVK. Platforma jest na liście, ale oznaczona jako niewspierana. |

Build pod Linuksa kompiluje silnik w WSL (`./build.sh release server|runtime`) i składa foldery `Builds/Linux/<Gra>Server` i `Builds/Linux/<Gra>`. C# jest przenośny, więc skrypty gry są te same. Na serwerze potrzebny jest .NET 8 runtime.

## Odporność na błędy

Pełny „sandbox” (np. każdy pakiet w osobnym procesie) spowolniłby każde wywołanie i bardzo utrudnił pisanie kodu, więc silnik ma lekkie warstwy, które w normalnej pracy nic nie kosztują:

1. **Błędy ImGui** (np. niedomknięte `Push/Pop`, przez które wcześniej wywracał edytor przycisk Przyciągaj) nie zatrzymują programu. Edytor zgłasza je w konsoli i naprawia stos UI.
2. **Kod C# gry**: wyjątek systemu jest łapany na granicy C#/C++, wypisany raz (bez spamowania co tick) z pełnym stosem, a gra działa dalej.
3. **Pakiety i tryb gry**: każde wywołanie pakietu i aktualizacja sesji gry idzie przez `guard()`. Wyjątek C++ albo błąd sprzętowy (np. zły wskaźnik, na Windows przez SEH) kończy tylko tę część: pakiet jest wyłączany do ponownego otwarcia projektu, tryb gry się zatrzymuje, raport z minidumpem trafia do `%APPDATA%\MultiEngine\Editor\CrashReports`, a edytor działa dalej. `try` bez wyjątku nic nie kosztuje, a `guard` jest na granicach (raz na pakiet na klatkę), nie w gorących pętlach.
4. **Prawdziwy crash** (poza tymi granicami) zapisuje raport i minidump, kopię otwartej sceny z niezapisanymi zmianami i pokazuje komunikat. Niezależnie od tego co ustawiony czas (Ustawienia → domyślnie 60 s) niezapisana scena jest kopiowana do `Library/Recovery`. Przy następnym otwarciu projektu edytor proponuje jej przywrócenie.

Minidump otwierasz w Visual Studio albo WinDbg obok `editor.pdb`. Pomoc → „Pokaż logi edytora i raporty awarii” otwiera folder z raportami.

## Tłumaczenia

Teksty edytora są pisane po angielsku w kodzie (`tr("Save")`, `trf("{} entities", n)`), a tłumaczenia leżą w plikach JSON:

```
editor/locales/<kod>.json              teksty edytora
packages/<id>/locales/<kod>.json       teksty pakietu (przychodzą razem z pakietem)
```

```json
{ "code": "de", "name": "Deutsch", "englishName": "German",
  "strings": { "Save": "Speichern", "{} entities": "{} Entitäten" } }
```

Nowy język: Edycja → Ustawienia... → „Dodaj lub uzupełnij tłumaczenie”, wpisz kod (np. `de`) i nazwę. Edytor zbiera wszystkie teksty z kodu edytora i pakietów i zapisuje `editor/locales/de.json` z pustymi wartościami (istniejące tłumaczenia zostają, więc to samo uzupełnia brakujące teksty po aktualizacji silnika). Po wypełnieniu i ponownym uruchomieniu edytora język jest na liście, bez przebudowy. Brakujący tekst pokazuje się po angielsku. Placeholdery `{}` i `%d` muszą zostać w tłumaczeniu.

## Struktura

```
core/                rdzeń C++ (me.core.dll): świat, komponenty, zdarzenia, zasoby, ustawienia, system pakietów
  include/me/world/        ComponentRegistry, World, EventBus, Transform/Name/ServerOnly
  include/me/assets/       AssetDatabase (.meta + id), Scene/prefab (JSON)
  include/me/runtime/      Project, ProjectSettings
  include/me/packages/     Package, PackageCatalog, PackageSet (pakiety włączone w projekcie), ABI pakietów
  include/me/core/         Log, Hash, Input, Math, Profiler (makra ME_PROFILE_*), Version
packages/            pakiety silnika (każdy: package.json, CMakeLists.txt, include/, src/, editor/, Managed/,
                     Documentation~/, Samples~/, locales/, tests/)
  me.netcode/              BitStream, ITransport, ServerHost (proces), MapInstance (świat mapy), ClientHost (+ predykcja), PlaySession, NetcodeHooks
  me.net.enet/             transport UDP (ENet)
  me.scripting.dotnet/     DotNetHost (hostfxr), ManagedModule, NativeApi.h (ABI z C#)
  me.physics/              Jolt Physics, narzędzia fizyki w edytorze, MultiEngine.Physics (C#)
  me.rendering/            Model, światła, Mesh, Material, RenderingSettings, MultiEngine.Rendering (C#)
  me.animation/            szkielety, klipy, AnimationPlayer, blend trees, Animator (maszyna stanów), pozy na kliencie, MultiEngine.Animation (C#)
  me.audio/                AudioEngine (miniaudio), eventy dźwiękowe (oś czasu), mikser i snapshoty, AudioEmitter /
                           AudioParameters / AudioListener, Audio Designer, inspektor eventów, okno Audio Mixer,
                           MultiEngine.Audio (C#)
  me.audio.steamaudio/     Steam Audio (HRTF, panorama, pochłanianie przez powietrze, okluzja, transmisja, pogłos z
                           geometrii akustycznej) jako spatializer me.audio
  me.ui/                   UI gry: dokumenty .meui i arkusze .meuss, układ, style, wejście, bindingi, zdarzenia,
                           rysowanie ImGui, Kreator UI, MultiEngine.UI (C#: Ui, UiDocument, zdarzenia UI)
  me.graphics/             RHI (me/rhi) + backend Vulkana (VulkanContext), RenderGraph, AppWindow (SDL3 + ImGui),
                           wybór API przy starcie (WindowBackend)
  me.graphics.webgpu/      backend WebGPU (Dawn: D3D12, D3D11, Vulkan, WARP), web/: renderer w przeglądarce (build.bat web)
  me.render.universal/     SceneRenderer, clustered forward, cienie, renderer features, shadery Slang,
                           MultiEngine.Rendering.Universal (C#)
  me.database/             okno Baza danych, MultiEngine.Database (C#: Db, zapytania, sterowniki)
  me.profiler/             nagrywanie, okna Profiler i Debugger klatki
  me.shadergraph/          Shader Graph, materiały, import tekstur (tylko edytor) + testy wszystkich node'ów
  me.modelimport.assimp/   import modeli (tylko edytor)
  me.modeler/              modeler i graybox w edytorze: PolyMesh (.polymesh), kształty, operacje, CSG, widok sceny (tylko edytor)
  me.versioncontrol.git/   okno Kontrola wersji (tylko edytor)
cmake/Packages.cmake me_add_package (biblioteka pakietu z package.json, punkty wejścia, zależności)
cmake/Sdk.cmake      instalacja SDK (build/<Config>/sdk) dla pakietów budowanych poza silnikiem
scripts/             build-package.bat/.sh: budowanie natywnego pakietu projektu z SDK
runtime/common/      GameRuntime: wczytanie gry z buildu (game.json, ustawienia, pakiety)
runtime/server/      GameServer: serwer dedykowany (w buildzie gry jako <Gra>Server.exe)
runtime/client/      GameClient: klient gry z oknem (w buildzie gry jako <Gra>.exe)
editor/              edytor: hub, menu, scena, inspektor, projekt, menedżer pakietów, ustawienia projektu,
                     build & run, obsługa awarii
  src/code/                edytor kodu: dokument, podświetlanie składni, klient LSP
  src/mcp/                 serwer MCP dla asystentów AI (HTTP na localhost, JSON-RPC, powiadomienia SSE)
  src/BuiltinTools*.cpp    narzędzia edytora dla asystentów AI (scena, skrypty, tryb gry, build, zrzuty, dokumentacja)
  include/me/editor/       API dla bibliotek edytorowych pakietów (EditorPackage, EditorContext, EditorTools, I18n, Git)
  locales/                 tłumaczenia edytora (<kod>.json)
managed/             C#: Engine.Managed (API rdzenia dla gry: World, systemy, Net, zdarzenia, Prefs), Engine.Generators
                     (generator kodu i reguły lintera), Engine.Tools (serwer językowy, generator dokumentacji, lint, most MCP stdio),
                     Engine.DatabaseDrivers (sterowniki baz danych → bin/managed/Database), Engine.Managed.Tests
docs/manual/         podręcznik rdzenia (pl, en); strony pakietów są w packages/<id>/Documentation~
templates/           szablony nowego projektu i skryptów, prompty dla asystentów AI (prompts/)
tests/               testy silnika, w tym gra przez prawdziwy UDP, i sdk_project: pakiet budowany z SDK
build.bat / build.sh budowanie na Windows / Linux (+ instalacja SDK)
```

Przykładowa gra jest osobnym projektem i repozytorium (`SampleGame`, obok silnika): gracze sterowani akcjami wejścia (WASD / pad), kamera za postacią jako encja sceny, goblin spawnery, walka.

## Zmiany po przeglądzie silnika

- **Kąty i obroty w sieci.** `Transform.Rotation` to kwaternion (wysyłany razem z pozycją, 32 bity „smallest three”, interpolowany slerpem z tej samej chwili co pozycja); `Yaw` / `Pitch` / `Roll` / `Forward` / `LookAt` działają jak wcześniej. Pola `[Angle]` są zawijane do zakresu zamiast obcinane. Stare sceny i prefaby (wersja 1–2) są konwertowane przy wczytaniu. Postać patrzy tam, dokąd idzie.
- **Tłumaczenia w domenach.** Każdy pakiet tłumaczy swoje teksty swoim plikiem, więc nie zmienia tekstów edytora (np. „Edit” w grafie i menu Edycja).
- **Renderer bez twardych zależności.** Teren, woda i efekty są rozszerzeniami renderera (`RendererExtension`), każdy z tych pakietów można wyłączyć.
- **Przyczepianie encji i prefaby z kilku encji** (`Attachment`, opis w „Prefaby” i w podręczniku edytora).
- **API C#.** `World.Query<A>` / `<A, B>` / `<A, B, C>` bez alokacji (pętla może zmieniać świat), `World.GetSingleton<T>()`, `ClientNet.OwnCharacter`, `ServerNet.CharacterOf`, `Color32` dla kolorów, prawdziwe enumy (`Collider.Shape`, `RigidBody.Motion`, `AreaLight.Shape`), typowane nazwy `InputActions.Player.Jump` i `MapNames.<mapa>`.
- **Edytor.** Menu Okno w kategoriach (także okna pakietów i C#), wspólny dokument assetu w Animatorze i Projektancie dźwięku, Obiekt 3D: sfera, płaszczyzna, walec, kapsuła. Zaznaczanie wielu encji działa (Ctrl / Shift + klik w Hierarchii).
- **Tutoriale sprawdzane przy budowaniu.** `build.bat test` kompiluje kod z tutoriali jako projekt gry z generatorem i analizatorem (`tests/TutorialSnippets`).

## Co dalej

1. **Host co-op, stage 2.** The first version is in (`Session.OpenToNetwork`: the local server gets a second ENet transport next to the in-memory network). Next: stable accounts for friends, co-op in single-player games, NAT traversal, the local server on its own thread and a server tick right after the player's commands in action games (see "Gry jednoosobowe na silniku sieciowym", section 8).
2. **Linux i macOS.** Edytor na Linuksie (kod jest gotowy, brakuje testów i okien dialogowych), build pod macOS przez MoltenVK na Macu, gotowy obraz Dockera z serwerem.
3. **Więcej fizyki.** Połączenia (drzwi na zawiasach), kompensacja lagu przy trafieniach.
4. **Grafika.** Culling widoku kamery i cieni na GPU z multi-draw indirect, przypisywanie świateł do klastrów na GPU (compute) przy bardzo wielu światłach, tekstury z plików modeli przy imporcie, podgrafy (subgraph) w Shader Graph, wartości materiału per encja (komponent).
5. **Kamery i wejście, etap 2.** Kamery rysujące do tekstur (lustra, monitory, minimapy) i obszary ekranu (split screen), wejście dotykowe i kilka padów na jednym kliencie.
6. **Animacja, etap 3.** Warstwy z maskami kości, pakiet IK, humanoid i retargeting, kapsuły trafień na kościach (opis w „Animacja szkieletowa”).
7. **Edytor, etap 3.** Zagnieżdżone prefaby (zmiana prefabu aktualizuje encje na scenie). Wspólny dokument assetu (`AssetDocument`: cofanie, Ctrl+S, pytanie przy zamykaniu) mają Animator i Projektant dźwięku; Shader Graph, Terrain Graph, VFX Graph i Kreator UI mają jeszcze własne. Animator na wspólnym płótnie `NodeCanvas` i te same skróty w VFX Graph, jedna paleta narzędzi widoku sceny (rzeźbienie terenu, modeler, splajny). Cząsteczki VFX jako pełne rozszerzenie renderera (dziś liczy je renderer).
8. **Bezpieczeństwo.** Szyfrowanie połączeń (uwierzytelnianie graczy już jest: pakiet `me.auth`), rate limiting RPC per gracz, limity rozmiaru i licznik błędnych wiadomości z kickiem.
9. **Optymalizacje pod tłum.** Delta wartości liczbowych względem potwierdzonych, priorytety per typ komponentu, częstotliwość wysyłki zależna od odległości.
10. **Pakiety.** Publiczny rejestr pakietów (jedna strona z listą), podpisywanie bibliotek pakietów, kolejne pipeline'y renderowania jako osobne pakiety (np. deferred).
11. **Dźwięk, etap 3.** Geometria akustyczna z siatek modeli, bake'owane sondy i pathing Steam Audio, pogłos splotowy, efekty na ścieżkach eventów (filtry, pogłos), instrumenty zagnieżdżone, banki w buildzie gry.
12. **UI, etap 2.** Animacje (klatki kluczowe właściwości, przejścia pokazywania i ukrywania), wirtualizowane długie listy, tekst wieloliniowy i zaznaczanie w polach tekstowych, schowek, lokalizacja tekstów kluczami (PL / EN), rich text (kolory i ikony w tekście), UI rysowane do tekstur w świecie (ekrany w grze), maski o dowolnym kształcie.
