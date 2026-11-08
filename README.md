# Multi Engine

Szkielet silnika pod grę sieciową (docelowo MMO). Serwer jest autorytatywny, rdzeń jest w C++, a gameplay piszesz w C# po obu stronach. Tryb play w edytorze uruchamia serwer i N klientów w jednym procesie, połączonych siecią w pamięci z symulowanym lagiem i utratą pakietów.

```
┌────────────────────────────────────────────────────────────┐
│ Gameplay (C#)  Game.Shared / Game.Server / Game.Client     │  ← tu dodajesz funkcje
├────────────────────────────────────────────────────────────┤
│ Engine.Managed (C#): World, Net, systemy, hot reload       │
│ Engine.Generators: generuje serializację w czasie kompilacji│
├──────────────────────── C ABI (NativeApi.h) ───────────────┤
│ ServerHost / ClientHost: replikacja, AOI, ACK, RPC  (C++)  │
│ World + ComponentRegistry: komponenty jako surowe bajty    │
│ BitStream: pakowanie bitowe, varinty, kwantyzacja          │
│ ITransport: LoopbackNetwork (edytor/testy) | UDP (TODO)    │
└────────────────────────────────────────────────────────────┘
```

## Budowanie (Windows, bez IDE)

Wymagania: .NET 8+ SDK, CMake 3.20+ i kompilator MSVC. Wystarczą darmowe „Build Tools for Visual Studio 2022” z komponentem C++. Pełne IDE nie jest potrzebne. `build.bat` sam znajduje MSVC przez `vswhere` i ustawia środowisko.

```bat
build.bat                 :: C# + C++ (Debug)
build.bat release         :: wersja Release
build.bat test            :: buduje i uruchamia testy silnika
build.bat play --clients 3 --latency 80 --loss 5   :: buduje i uruchamia grę w C#
build.bat cs              :: tylko C# (np. dla hot reloadu)
build.bat clean
```

Pliki wynikowe trafiają do `build\<Config>\bin\` (C++) oraz `bin\managed\` (C#). `build.bat` kompiluje też skrypty przykładowego projektu (`projects\SampleGame`).

`build.bat play` uruchamia grę bez okna (serwer + klienci w konsoli): `--project <folder>`, `--scene Assets/Scenes/X.scene`, `--clients N`, `--seconds S`, `--latency`, `--jitter`, `--loss`, `--realtime`.

## Projekty gier

Silnik i gra są osobno, jak w Unity/Unreal. Projekt to folder:

```
MojaGra/
  MojaGra.meproject     nazwa, scena startowa
  MojaGra.sln           skrypty C# (otwórz w VS Code / Rider, jeśli chcesz)
  Assets/               wszystko, czego gra używa: sceny, prefaby, modele, tekstury...
  Scripts/Shared/       komponenty i wiadomości (serwer + klient)  -> Game.Shared.dll
  Scripts/Server/       systemy serwera (+ komponenty tylko serwera) -> Game.Server.dll
  Scripts/Client/       systemy klienta                             -> Game.Client.dll
  Library/              generowane: skompilowane skrypty, zaimportowane modele (można usunąć)
```

Każdy plik w `Assets/` dostaje plik `.meta` ze stałym id (jak w Unity). Komponenty odwołują się do modeli i prefabów przez to id (`AssetRef` w C#), więc zmiana nazwy albo przeniesienie pliku nic nie psuje. Nowy projekt tworzysz w edytorze (Plik → Nowy projekt), z szablonu w `templates/`.

## Edytor

```bat
build.bat editor
```

Pierwsze budowanie pobiera i kompiluje zależności (SDL3, Vulkan, volk, VMA, Dear ImGui, ImGuizmo, assimp, Slang). Trwa to kilka minut, kolejne budowania są przyrostowe. Edytor otwiera ostatni projekt (na start `projects/SampleGame`). Język zmienisz w Edycja → Language / Język (English, Polski).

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

**Skrypty C#.** Nowy skrypt powstaje z szablonu i otwiera się w edytorze kodu (Ustawienia: VS Code, Cursor, Rider albo domyślna aplikacja). Po zapisaniu pliku edytor sam kompiluje projekt (`dotnet build`) i przeładowuje kod: nowy komponent od razu jest na liście „Dodaj komponent”. Jeśli usuniesz albo zepsujesz skrypt, jego komponenty zostają w scenie jako „brak skryptu” z zachowanymi danymi.

**Modele.** FBX, glTF/GLB, OBJ, DAE, 3DS, PLY i STL importuje assimp (tylko w edytorze) do własnego formatu `.mesh` w `Library/Imported`. Gra i serwer nigdy nie wczytują FBX. Kolory materiałów są na razie wypalane w wierzchołki; tekstury będą w kolejnym kroku.

**Prefaby** to pliki z jedną encją. Spawner tworzy przeciwników z prefabu (`World.Instantiate(prefab, pozycja, obrót)` w C#), a zmiana prefabu w inspektorze działa przy następnym respawnie. Encje postawione na scenie są kopiami (bez zagnieżdżonych prefabów na razie).

**Tryb gry** (F5) zapisuje scenę do pamięci, uruchamia serwer z tą sceną i N klientów. Edytowana scena się nie zmienia: po Stop wraca wszystko jak było. Hierarchia przełącza się między światami (Serwer, Klient N), więc widać, co naprawdę dotarło do każdego klienta. W trakcie gry zmiana kodu systemów przeładowuje się na żywo, zmiana komponentów działa po Stop.

Skróty: Ctrl+S zapis sceny, Ctrl+Z / Ctrl+Y cofnij / ponów, Ctrl+N nowa scena, Ctrl+B kompilacja skryptów, F5 graj/stop, F6 pauza. Ustawienia edytora są w `editor_settings.json`, układ okien w `editor_layout.ini`.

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

## Struktura

```
engine/              rdzeń C++ (biblioteka me_engine)
  include/me/net/          BitStream, ITransport, LoopbackNetwork
  include/me/world/        ComponentRegistry, World, Transform/Model/Name/ServerOnly
  include/me/replication/  ServerHost, ClientHost, Protocol, SpatialGrid, RpcRegistry
  include/me/assets/       AssetDatabase (.meta + id), Scene/prefab (JSON), Mesh (.mesh)
  include/me/runtime/      IGameModule, PlaySession (= przycisk Play), Project
  include/me/scripting/    DotNetHost (hostfxr), ManagedModule, NativeApi.h (ABI z C#)
engine/render/       renderer Vulkan 1.3 (edytor i klient; serwer go nie linkuje)
editor/              edytor (ImGui + ImGuizmo, import modeli przez assimp)
managed/             C#: Engine.Managed (API dla gry), Engine.Generators (generator kodu)
templates/           szablony nowego projektu i skryptów
projects/SampleGame/ przykładowa gra: gracze, goblin spawnery, walka
tools/playmode/      konsolowy „Play” bez okna
tests/               testy silnika (+ mała gra w C++ używana tylko w testach)
```

## Co dalej

1. **Transport UDP.** Zaimplementować `ITransport` na Valve GameNetworkingSockets albo ENet. Wtedy powstanie osobny `server.exe` (headless) i `client.exe`. Kod gry się nie zmienia.
2. **Klient gry** z kamerą za graczem i sterowaniem, plus predykcja ruchu własnej postaci (input z numerem sekwencji, korekta po odpowiedzi serwera).
3. **Tekstury i materiały** dla modeli, animacje szkieletowe.
4. **Edytor, etap 3.** Zagnieżdżone prefaby (zmiana prefabu aktualizuje encje na scenie), wiele zaznaczonych encji, rodzic/dziecko w hierarchii, panel systemów C# z czasami wykonania.
5. **Bezpieczeństwo.** Rate limiting RPC per gracz, limity rozmiaru i licznik błędnych wiadomości z kickiem.
6. **Optymalizacje pod tłum.** Delta wartości liczbowych względem potwierdzonych, priorytety per typ komponentu, częstotliwość wysyłki zależna od odległości.
