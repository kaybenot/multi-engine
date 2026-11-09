# Multi Engine

Silnik pod grę sieciową (docelowo MMO). Serwer jest autorytatywny, rdzeń jest w C++, a gameplay piszesz w C# po obu stronach. To repozytorium to tylko silnik i edytor. Każda gra jest osobnym projektem we własnym folderze i własnym repozytorium Git, jak w Unity.

- **Tryb gry w edytorze (F5)**: serwer i N klientów w jednym procesie, sieć w pamięci z symulowanym lagiem i utratą pakietów.
- **Build gry**: osobny serwer dedykowany (bez okna) i osobny klient z oknem, łączące się przez UDP (ENet).

```
┌────────────────────────────────────────────────────────────┐
│ Gameplay (C#)  Game.Shared / Game.Server / Game.Client     │  ← tu dodajesz funkcje
├────────────────────────────────────────────────────────────┤
│ Engine.Managed (C#): World, Net, systemy, hot reload       │
│ Engine.Generators: generuje serializację w czasie kompilacji│
├──────────────────────── C ABI (NativeApi.h) ───────────────┤
│ ServerHost / ClientHost: replikacja, AOI, ACK, RPC  (C++)  │
│ World + ComponentRegistry: komponenty jako surowe bajty    │
│ PhysicsWorld (Jolt): kolizje, ciała, postacie, predykcja   │
│ BitStream: pakowanie bitowe, varinty, kwantyzacja          │
│ ITransport: LoopbackNetwork (edytor/testy) | ENet (UDP)    │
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

Pliki wynikowe trafiają do `build\<Config>\bin\` (C++) oraz `bin\managed\` (C#). Edytor można też przebudować z poziomu edytora: **Silnik → Przebuduj edytor ze źródeł** (zamyka się, buduje i uruchamia ponownie z tym samym projektem). Skrypty gier i buildy gier robi edytor, `build.bat` ich nie dotyka.

## Projekty gier

Silnik i gra są osobno, jak w Unity/Unreal. Projekt to folder w dowolnym miejscu na dysku (np. obok silnika), zwykle z własnym repozytorium Git:

```
MojaGra/
  MojaGra.meproject     nazwa, scena startowa
  MojaGra.sln           skrypty C# (otwórz w VS Code / Rider, jeśli chcesz)
  Assets/               wszystko, czego gra używa: sceny, prefaby, modele, tekstury...
  Scripts/Shared/       komponenty i wiadomości (serwer + klient)  -> Game.Shared.dll
  Scripts/Server/       systemy serwera (+ komponenty tylko serwera) -> Game.Server.dll
  Scripts/Client/       systemy klienta                             -> Game.Client.dll
  Library/              generowane: skompilowane skrypty, zaimportowane modele (nie idzie do gita)
  Builds/               buildy gry z edytora: serwer + klient (nie idzie do gita)
```

Projekt nie zawiera ścieżki do silnika. Edytor przy otwarciu zapisuje ją w `Library/Engine.props`. Bez edytora (np. na serwerze CI) wystarczy zmienna środowiskowa `MULTI_ENGINE_DIR`.

Każdy plik w `Assets/` dostaje plik `.meta` ze stałym id (jak w Unity). Komponenty odwołują się do modeli i prefabów przez to id (`AssetRef` w C#), więc zmiana nazwy albo przeniesienie pliku nic nie psuje. Nowy projekt tworzysz w edytorze (Plik → Nowy projekt), z szablonu w `templates/`.

## Edytor

```bat
build.bat editor
```

Pierwsze budowanie pobiera i kompiluje zależności (SDL3, Vulkan, volk, VMA, Dear ImGui, ImGuizmo, assimp, Slang, ENet, Jolt Physics). Trwa to kilka minut, kolejne budowania są przyrostowe. Język zmienisz w Edycja → Language / Język (English, Polski).

**Hub projektów.** Edytor startuje od listy projektów (jak Unity Hub): otwórz, utwórz nowy z szablonu, dodaj istniejący folder albo sklonuj repozytorium z gita. Plik → Projekty wraca do huba. W ustawieniach huba można włączyć otwieranie ostatniego projektu od razu.

**Tryb edycji.** Scena to lista encji z komponentami. Nie ma klas obiektów jak w Unity: przeciwnik z respawnem to encja z komponentami `ServerOnly` + `Spawner` (prefab, ile naraz, co ile sekund), a zachowanie robią systemy C#, które takie encje czytają.

| Panel | Co robi |
|---|---|
| **Hierarchia** | Encje sceny. + Utwórz: pusta encja, obiekt 3D, znacznik serwera (spawner, punkt startu). PPM: zmień nazwę, duplikuj (Ctrl+D), usuń (Del), utwórz prefab. Przeciągnięcie encji na folder w Projekcie robi z niej prefab. |
| **Inspektor** | Komponenty encji, generowane z ich opisu w C#. Dodaj komponent (lista komponentów silnika i gry), X usuwa komponent. Pola: liczby, wektory, kąty w stopniach, kolor, tekst. Pole typu asset (model, prefab) przyjmuje plik przeciągnięty z Projektu albo wybór z listy. Literka przy polu: U/R/O = wysyłane do klientów, S = tylko serwer. Dla zaznaczonego pliku pokazuje jego ustawienia: skala importu modelu, edycja prefabu, podgląd skryptu. |
| **Scena** | Widok 3D (Vulkan). PPM + WASD/QE: lot. LPM: wybór. W/E/R: przesuń/obróć/skaluj (gizmo), Świat/Lokalnie, Przyciągaj (PPM: kroki). F: pokaż zaznaczoną. Modele i prefaby z Projektu przeciągasz prosto na ziemię. |
| **Projekt** | Pliki projektu: Assets i Scripts. Tworzenie (folder, scena, prefab, komponent C#, system serwera/klienta, wiadomość RPC), zmiana nazwy (F2), duplikowanie, usuwanie (do kosza), przenoszenie przeciąganiem, wyszukiwanie. Pliki przeciągnięte z Eksploratora do okna edytora są kopiowane do bieżącego folderu. Dwuklik: scena się otwiera, skrypt otwiera się w edytorze kodu. |
| **Ustawienia gry** | Liczba klientów, tickrate, zasięg widzenia; opóźnienie, jitter, utrata pakietów (na żywo). Kompilacja skryptów. |
| **Konsola** | Logi silnika, C# i kompilacji. Dwuklik na błędzie kompilacji otwiera plik w tej linii. |
| **Sieć** | W trybie gry: kB/s, widoczne encje i snapshoty per klient. |
| **Kontrola wersji** | Git projektu: zmiany (zaznacz pliki, opis, Zatwierdź / Zatwierdź i wypchnij), historia z grafem gałęzi, gałęzie (nowa, przełącz, scal), zdalne repo (adres origin albo „Opublikuj na GitHub” przez GitHub CLI), Pobierz / Ściągnij / Wypchnij. Projekt bez gita można jednym kliknięciem zainicjować. Pliki zmienione od ostatniego commita są oznaczone w panelu Projekt, a gałąź widać na pasku u góry. Logowanie do GitHuba obsługuje sam git (Git Credential Manager). |
| **Budowanie i uruchamianie** | Zbuduj grę (Ctrl+Shift+B): skrypty + gotowe foldery `Builds/<Platforma>/<Gra>Server` i `Builds/<Platforma>/<Gra>`. Zbuduj i uruchom (F7): build, potem serwer i ustawiona liczba klientów, każdy w osobnym procesie, przez prawdziwy UDP. Można też uruchomić sam serwer, dodać klienta albo zatrzymać wszystko. |

**Skrypty C#.** Nowy skrypt powstaje z szablonu i otwiera się w edytorze kodu (Ustawienia: VS Code, Cursor, Rider albo domyślna aplikacja). Po zapisaniu pliku edytor sam kompiluje projekt (`dotnet build`) i przeładowuje kod: nowy komponent od razu jest na liście „Dodaj komponent”. Jeśli usuniesz albo zepsujesz skrypt, jego komponenty zostają w scenie jako „brak skryptu” z zachowanymi danymi.

**Modele.** FBX, glTF/GLB, OBJ, DAE, 3DS, PLY i STL importuje assimp (tylko w edytorze) do własnego formatu `.mesh` w `Library/Imported`. Gra i serwer nigdy nie wczytują FBX. Kolory materiałów są na razie wypalane w wierzchołki; tekstury będą w kolejnym kroku.

**Prefaby** to pliki z jedną encją. Spawner tworzy przeciwników z prefabu (`World.Instantiate(prefab, pozycja, obrót)` w C#), a zmiana prefabu w inspektorze działa przy następnym respawnie. Encje postawione na scenie są kopiami (bez zagnieżdżonych prefabów na razie).

**Tryb gry** (F5) zapisuje scenę do pamięci, uruchamia serwer z tą sceną i N klientów. Edytowana scena się nie zmienia: po Stop wraca wszystko jak było. Hierarchia przełącza się między światami (Serwer, Klient N), więc widać, co naprawdę dotarło do każdego klienta. W trakcie gry zmiana kodu systemów przeładowuje się na żywo, zmiana komponentów działa po Stop.

**Build gry.** Serwer (`<Gra>Server.exe`, bez okna) dostaje `Game.Shared` i `Game.Server`, klient (`<Gra>.exe`) dostaje `Game.Shared` i `Game.Client`. Kod serwera nigdy nie trafia do folderu klienta. Oba foldery mają silnik, zawartość gry i działają bez edytora:

```
SampleGameServer.exe --port 7777 [--bind 0.0.0.0] [--scene Assets/Scenes/X.scene]
SampleGame.exe --connect 192.168.1.10:7777
```

W kliencie (SampleGame): WASD ruch, Spacja skok, LPM albo F atak, PPM obrót kamery, kółko zoom, F1 pomoc. Do uruchomienia potrzebny jest .NET 8+ (runtime).

Skróty: Ctrl+S zapis sceny, Ctrl+Z / Ctrl+Y cofnij / ponów, Ctrl+N nowa scena, Ctrl+B kompilacja skryptów, Ctrl+Shift+B build gry, F7 zbuduj i uruchom, F5 graj/stop, F6 pauza. Ustawienia edytora (język, ostatnie projekty) i układ okien są w `%APPDATA%\MultiEngine\Editor`, nie w silniku ani w projekcie.

### Renderer (`engine/render`)

- **Vulkan 1.3 bez SDK.** volk ładuje sterownik w czasie działania. Używane są tylko nowoczesne mechanizmy: dynamic rendering (bez render passów i framebufferów) oraz synchronization2. Oba odpowiadają 1:1 pojęciom z D3D12 i Metal, więc kolejne backendy będą proste.
- **Klatki w locie.** Kilka klatek jest nagrywanych równolegle z pracą GPU. Zasoby usuwane są przez `defer()` dopiero wtedy, gdy GPU na pewno z nich nie korzysta.
- **Shadery w Slangu** (`engine/render/shaders`). Kompilują się do SPIR-V podczas budowania, a później z tego samego źródła można generować kod dla Metal i D3D12.
- **Kontrakt na przyszłość:** świat → lista instancji → `SceneRenderer::render`. Kostki zostaną zastąpione siatkami i materiałami, potem dojdą culling na GPU i frame graph, a ten podział zostaje.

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

## Jak działa sieć

| Mechanizm | Jak |
|---|---|
| **Tickrate** | Serwer liczy symulację w stałym kroku (domyślnie 20 Hz, `ServerSettings.tickRate`) i co tick wysyła zmiany. Klient aktualizuje się co klatkę. |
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

Fizykę liczy [Jolt Physics](https://github.com/jrouwe/JoltPhysics) 5.6: wielowątkowy, deterministyczny, używany w Horizon Forbidden West i domyślny w Godot 4.6. Komponenty ECS są źródłem prawdy, a Jolt tylko wykonuje obliczenia. Silnik co tick tworzy, zmienia i usuwa ciała tak, żeby zgadzały się z komponentami, a wyniki zapisuje z powrotem do `Transform`. Kod gry nigdy nie widzi typów Jolt.

| Komponent | Co robi |
|---|---|
| `Collider` | Kształt: prostopadłościan, kula albo kapsuła (rozmiar razy `Transform.Scale`, przesunięcie `Center`). Bez `RigidBody` to obiekt statyczny: ściana, drzewo, podłoga. Encja z kolizją, ale bez modelu, jest w grze niewidoczna (sam obszar kolizji). W edytorze jest pokazana konturem. |
| `RigidBody` | Ruch: `Static`, `Kinematic` (przesuwa go kod gry przez `Transform`, np. drzwi czy platformy, i pcha inne ciała) albo `Dynamic` (symulowany: spada, zderza się, można go pchać). Masa, tarcie, sprężystość, tłumienie, grawitacja, blokada obrotu. `Velocity` można zapisać, żeby rzucić ciałem. |
| `CharacterController` | Postać chodząca (Jolt CharacterVirtual): zbocza (`MaxSlope`), schody (`StepHeight`), grawitacja, skok, kontrola w powietrzu, pchanie skrzynek. Gracze sterują nią przez wejście z predykcją (niżej). NPC idą tam, gdzie kod serwera ustawi `Move`. Zapis `Velocity` na serwerze to odrzut. |
| `AlwaysRelevant` | Encja trafia do każdego klienta niezależnie od odległości (podłoga, teren, duże kolizje). |

Z kodu gry (`Physics` w każdym systemie): `Physics.Raycast(origin, direction, maxDistance, out hit)` na serwerze i kliencie oraz `Physics.AddImpulse(entity, impulse)` na serwerze. Serwer symuluje wszystko. Klient niczego nie symuluje: ma te same kształty kolizji (są replikowane) i liczy tylko ruch własnej postaci.

W edytorze kolizje dodajesz jak każdy komponent. Zaznaczona encja pokazuje kształt w widoku sceny: zielony statyczny, niebieski dynamiczny, pomarańczowy kinematyczny, turkusowa postać. Widok → „Pokazuj wszystkie kształty kolizji” pokazuje wszystkie, a przycisk „Dopasuj do modelu” ustawia rozmiar według modelu.

## Predykcja ruchu gracza

Bez predykcji klient wysyła „chcę iść w prawo”, serwer przesuwa postać przy najbliższym ticku, a klient widzi to dopiero w kolejnym snapshocie. Przy 20 Hz i interpolacji daje to opóźnienie rzędu 100–200 ms plus ping. Z predykcją postać rusza się w tej samej klatce, w której gracz nacisnął klawisz:

1. Kod klienta co klatkę mówi, czego chce gracz: `Net.SetMoveIntent(kierunek, jump)`.
2. Silnik zamienia to na komendy w stałym rytmie (60/s, niezależnie od FPS i tickrate serwera), od razu liczy ruch tym samym kodem fizyki co serwer i wysyła komendy. Każda leci w kilku kolejnych pakietach, więc zgubiony pakiet nic nie kosztuje.
3. Serwer wykonuje te same komendy (maksymalnie tyle, ile pozwala czas, więc przyspieszony klient nic nie zyska) i co tick odsyła stan postaci po ostatniej komendzie.
4. Klient porównuje ten stan ze swoją predykcją dla tej komendy. Jeśli różnica przekracza 2 cm (zablokował go inny gracz, popchnęło coś, serwer go teleportował), wraca do stanu serwera i powtarza komendy, których serwer jeszcze nie widział. Widoczny skok jest wygładzany (`ClientSettings::correctionSmoothing`), a duże różnice (teleport) przeskakują od razu.

Inni gracze i NPC są nadal interpolowani ze snapshotów, bez predykcji, więc nie ma ryzyka ich „przewidzenia” w złym miejscu. Panel Sieć w edytorze pokazuje dla każdego klienta liczbę korekt i niepotwierdzonych komend. Test `character prediction and correction` sprawdza całość przy 80 ms lagu, jitterze i 5% utraty pakietów. Postać rusza się od razu, po zatrzymaniu zgadza się z serwerem z dokładnością do 1 cm, nie ma ani jednej korekty, a teleport z serwera jest poprawiony.

## Struktura

```
engine/              rdzeń C++ (biblioteka me_engine)
  include/me/net/          BitStream, ITransport, LoopbackNetwork, EnetTransport (UDP)
  include/me/world/        ComponentRegistry, World, Transform/Model/Name/ServerOnly
  include/me/replication/  ServerHost, ClientHost (+ predykcja), Protocol, SpatialGrid, RpcRegistry
  include/me/physics/      PhysicsWorld (Jolt): ciała, postacie, raycast
  include/me/assets/       AssetDatabase (.meta + id), Scene/prefab (JSON), Mesh (.mesh)
  include/me/runtime/      IGameModule, PlaySession (= przycisk Play), Project, GameRuntime
  include/me/scripting/    DotNetHost (hostfxr), ManagedModule, NativeApi.h (ABI z C#)
  include/me/core/         Log, Hash, Input
engine/render/       renderer Vulkan 1.3, okno aplikacji, widok świata (edytor i klient; serwer go nie linkuje)
runtime/server/      GameServer: serwer dedykowany (w buildzie gry jako <Gra>Server.exe)
runtime/client/      GameClient: klient gry z oknem (w buildzie gry jako <Gra>.exe)
editor/              edytor: hub, scena, inspektor, projekt, git, build & run, import modeli (assimp)
managed/             C#: Engine.Managed (API dla gry), Engine.Generators (generator kodu)
templates/           szablony nowego projektu i skryptów
tests/               testy silnika, w tym gra przez prawdziwy UDP (+ mała gra w C++ tylko do testów)
```

Przykładowa gra jest osobnym projektem i repozytorium (`SampleGame`, obok silnika): gracze sterowani WASD, goblin spawnery, walka.

## Co dalej

1. **Więcej fizyki.** Kolizje z siatki modelu (teren, budynki), wyzwalacze (strefy wejścia), warstwy kolizji, połączenia (drzwi na zawiasach), kompensacja lagu przy trafieniach.
2. **Tekstury i materiały** dla modeli, animacje szkieletowe, kolizja kamery z otoczeniem.
3. **Edytor, etap 3.** Zagnieżdżone prefaby (zmiana prefabu aktualizuje encje na scenie), wiele zaznaczonych encji, rodzic/dziecko w hierarchii, panel systemów C# z czasami wykonania.
4. **Bezpieczeństwo.** Szyfrowanie i uwierzytelnianie połączeń, rate limiting RPC per gracz, limity rozmiaru i licznik błędnych wiadomości z kickiem.
5. **Optymalizacje pod tłum.** Delta wartości liczbowych względem potwierdzonych, priorytety per typ komponentu, częstotliwość wysyłki zależna od odległości.
