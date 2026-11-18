# Nawigacja

Navmesh (siatka nawigacyjna) i agenci, którzy po nim chodzą. Navmesh powstaje z geometrii poziomu (bake w edytorze), serwer wczytuje go dla każdej mapy i dzieli między jej instancje, a agenci (NPC) idą po nim do celów wskazanych przez kod gry. Szukanie ścieżek, prowadzenie korytarzem, omijanie innych i ruch liczy system nawigacji serwera; kod gry ustawia cele i czyta stan.

Pierwsze kroki: tutorial [7. Pierwszy NPC chodzący po navmeshu](first-npc.md) i przykłady **Patrol and Chase** oraz **Crowd** (Menedżer pakietów → Nawigacja → Przykłady).

## Przykład użycia

```csharp
using System.Numerics;
using MultiEngine;

public sealed class GuardSystem : ServerSystem
{
    public override void OnStart()
    {
        var guard = World.Create();
        World.Add(guard, new Transform { Position = new Vector3(0, 0, 0), Rotation = Quaternion.Identity, Scale = Vector3.One });
        World.Add(guard, new NavAgent { AgentType = NavAgentTypes.Humanoid, Speed = 3.5f });
        Navigation.SetDestination(guard, new Vector3(20, 0, 10));
    }

    [Handler]
    void OnArrived(in NavArrived e) => Log.Info($"{e.Entity} doszedł");
}
```

## Bake

Okno → Narzędzia → **Nawigacja** → **Bake**. Navmesh powstaje z:

| Źródło | Uwagi |
|---|---|
| encje **Static** z `Collider` | prostopadłościany, kule, kapsuły i siatki (`Mesh`, pliki `.col`); tylko warstwy kolizji zaznaczone w ustawieniach bake'a; bez wyzwalaczy, ciał ruchomych i postaci. Prostopadłościany, kule i kapsuły są pełne (grunt w ich środku nie jest do chodzenia); siatki są powierzchniami — wnętrze zamkniętego budynku z siatki wytnij `NavModifier` z obszarem NotWalkable |
| tereny (`Terrain`) | ich height field kolizji (`.hcol`, zapisywany razem z terenem) |
| `NavModifier` | bryła (prostopadłościan / walec): navmesh w środku dostaje obszar albo jest wycięty |
| `NavLink` | połączenie, którego navmesh sam nie ma (skok, drabina, przerwa) |
| `WaterSurface` | grunt pod głęboką wodą nie jest do chodzenia; typy agentów, które pływają, chodzą po powierzchni (obszar Water) |

Bake działa w tle i przyrostowo: navmesh składa się z kafli (domyślnie 32 × 32 m), a kafel jest liczony ponownie tylko wtedy, gdy zmieniła się geometria wokół niego albo ustawienia. **Auto-bake** robi to sam chwilę po zmianie sceny. Widok sceny pokazuje navmesh w kolorach obszarów (Gizmo → Pokazuj navmesh) i kafle nieaktualne (pomarańczowe ramki). Okno pokazuje też uwagi: kolizje, które nie są Static, brakujące pliki kolizji.

Pliki są obok pliku mapy: `Assets/Maps/<Mapa>.navmesh/` (mapa bez pliku `.map`: obok jej pierwszej sceny), więc trafiają do gita i do buildu gry. Mapy streamingowe mają kafle w plikach per komórka mapy.

## Agenci

| Komponent | Kto pisze | Co znaczy |
|---|---|---|
| `NavAgent` | kod gry | typ agenta (`NavAgentTypes.*`), prędkość, przyspieszenie, prędkość obrotu, odległość zatrzymania, maska obszarów, ruch `Direct` albo `CharacterController`, priorytet omijania (0 = inni ustępują), jakość (`None`, `Separation`, `Avoidance`), samodzielne przechodzenie linków |
| `NavDestination` | kod gry (`Navigation.SetDestination`, `Stop`) | cel; nowa `Version` = nowe żądanie |
| `NavAgentState` | system | `Status` (`Idle`, `Pending`, `Moving`, `Arrived`, `Failed`, `OnLink`), `FailReason`, prędkość zamierzona i rzeczywista, `RemainingDistance`, link, na którym stoi |

Zdarzenia (serwer, w kolejności encji): `NavArrived`, `NavFailed { Reason }`, `NavLinkReached { Link, Start, End }`.

- **Ruch `Direct`**: system sam przesuwa `Transform` po navmeshu (wysokość z navmesha). Najtańszy — dla tłumów, NPC bez fizyki.
- **Ruch `CharacterController`** (pakiet Fizyka): system ustawia `CharacterController.Move`, a postać przesuwa fizyka (zbocza, schody, pchanie skrzynek). Reaguje o tick później niż `Direct`.
- **Ścieżki mają budżet**: wszystkie żądania instancji razem dostają stałą liczbę węzłów A* na tick (Ustawienia projektu → Navigation), więc tysiące NPC zmieniających cel naraz czekają chwilę w kolejce zamiast zatrzymać serwer. Nie ustawiaj celu co tick — wystarczy kilka razy na sekundę.
- **Cel nieosiągalny** to nie błąd: agent idzie tak blisko, jak się da, i kończy `Arrived` z powodem `Partial`. `Failed` znaczy, że nie mógł ruszyć (brak navmesha, agent albo cel daleko od niego).
- **Omijanie** (`Avoidance`): agenci omijają się nawzajem i przeszkody `NavObstacle` bez wycinania; `Separation` tylko odpycha (tańsze), `None` idzie na wprost.
- **Uśpione komórki** (mapy z komórkami symulacji): agent w uśpionej komórce stoi; po obudzeniu przeskakuje wzdłuż ścieżki o tyle, ile by przeszedł. Daleko od graczy (poziom Far) tickuje rzadziej.
- `Navigation.Warp(agent, punkt)` przenosi agenta (teleport), `Navigation.Stop(agent)` zatrzymuje.

Wynik nie zależy od liczby wątków: agenci są przetwarzani w kolejności encji, a każdy widzi sąsiadów z poprzedniego ticku.

## Zapytania

Statyczna klasa `Navigation` (assembly `MultiEngine.Navigation`), na serwerze w systemach instancji, na kliencie po włączeniu **Navmesh na klientach**:

| Metoda | Co robi |
|---|---|
| `SamplePosition(punkt, odległość, out NavPoint)` | najbliższy punkt navmesha (klik → punkt, gdzie da się stanąć) |
| `RandomPointInRadius(środek, promień, out NavPoint)` | losowy osiągalny punkt w promieniu (wędrówka, pojawianie się) |
| `Raycast(origin, kierunek, odległość, out NavHit)` | promień 3D w powierzchnię navmesha (kursor → navmesh) |
| `Linecast(a, b, out NavHit)` | prosta linia po powierzchni: czy coś zasłania drogę (widzenie „po ziemi”) |
| `FindPath(a, b, Span<Vector3> rogi)` | rogi ścieżki (podgląd, własne sterowanie) |
| `IsReachable(a, b)` | czy da się dojść |

Każda bierze typ agenta (`NavAgentTypes.*`) i maskę obszarów (`NavAreaMask`). Na kliencie bez navmesha (albo bez bake'u) rzucają `InvalidOperationException` z opisem, co włączyć. Cały łańcuch od kliknięcia myszą do celu jednostki: [Od kliknięcia do punktu w świecie](click-to-world.md).

## Obszary i linki

- **Obszary** (Ustawienia projektu → Navigation, do 32): koszt to mnożnik długości — ścieżki omijają błoto o koszcie 5, jeśli objazd jest krótszy niż pięć razy przejście. Bryła `NavModifier` nadaje obszar navmeshowi w środku (albo go wycina). Agent z maską bez danego obszaru w ogóle na niego nie wejdzie (np. `NavAreaMask.All.Without(NavAreas.Water)`).
- **Drzwi, mosty**: `Navigation.SetAreaEnabled(bryła, false)` wyłącza navmesh bryły `NavModifier` tylko w tej instancji mapy; agenci w drodze planują od nowa. Najlepiej z własnym obszarem „Door”, wtedy bryła wyłącza dokładnie przejście.
- **Linki** (`NavLink`, uchwyty początku i końca w widoku sceny): skok, drabina, przerwa. Agent z `AutoTraverseLinks` przechodzi link sam (prosto); bez — staje na nim ze statusem `OnLink`, kod gry gra animację (zdarzenie `NavLinkReached`) i woła `Navigation.CompleteLink(agent)`.

## Przeszkody

`NavObstacle` (prostopadłościan albo walec, rozmiar razy `Transform.Scale`):

- bez `Carve`: agenci tylko je omijają w ruchu (wóz, który jedzie);
- z `Carve`: kafle navmesha wokół przeszkody są przebudowywane (budżet kafli na tick w ustawieniach) i ścieżki ją obchodzą (barykada, zawalone przejście). Przesunięcie dalej niż `MoveThreshold` przebudowuje kafle znowu. Instancja z pierwszą taką przeszkodą dostaje własną kopię navmesha mapy; inne instancje dalej dzielą wspólny.

## Ustawienia (Ustawienia projektu → Navigation)

* **Typy agentów**: nazwa, promień, wysokość, najwyższy stopień, najbardziej strome zbocze, pływanie. Każdy typ ma własny navmesh. Domyślny „Humanoid” ma wymiary domyślnego `CharacterController`. C# dostaje stałe `NavAgentTypes.<Nazwa>` i `NavAreas.<Nazwa>`.
* **Obszary** (do 32): koszt (ile liczy się metr przejścia), kolor. Wbudowane: Walkable, NotWalkable, Water, Jump.
* **Bake**: rozmiar woksela i kafla, dokładność, warstwy kolizji.
* **W czasie gry**: budżet szukania ścieżek na tick (węzły A* wszystkich żądań instancji razem), liczba wyszukiwań naraz, rozmiar jednego wyszukiwania, wspólny cel (od ilu agentów idących w jedno miejsce liczone jest pole przepływu) i promień pola, odległość długiej ścieżki, navmesh na klientach.

Serwer wczytuje navmesh mapy przy tworzeniu instancji. Wszystkie instancje tej samej mapy w procesie dzielą jedną kopię (tylko do odczytu).

## Otwarte światy

* **Długie ścieżki** (dalej niż „Odległość długiej ścieżki”, domyślnie 200 m): najpierw plan po grafie kafli (zapisywanym przy bake'u, `<agent>.navgraph`), potem dokładne wyszukiwanie tylko kilka kafli naprzód — kolejne odcinki w drodze. Koszt jest w tym samym budżecie na tick co zwykłe wyszukiwania, a pamięć jednego wyszukiwania nie rośnie z długością trasy. Agent na trasie kilku kilometrów zaczyna iść po kilku tickach (plan liczy się porcjami).
* **Wspólny cel**: gdy w kolejce czeka wielu agentów (ustawienie „Wspólny cel”) do tego samego miejsca, ścieżki dostają z jednego pola przepływu (jedno przeszukanie od celu w promieniu pola) zamiast liczyć każdą osobno — tłum zbiegający się do punktu nie zapycha kolejki.
* **Mapy streamingowe**: navmesh jest zapisany w plikach per komórka mapy. Serwer wczytuje całość. Klient z włączonym „Navmesh na klientach” trzyma tylko kafle komórek wokół kamery (pierścień Full streamingu komórek) — zapytania na kliencie dalej niż ten pierścień nic nie znajdują.

## W edytorze

- **Okno Nawigacja**: bake, auto-bake, postęp, statystyki per typ agenta, uwagi, nakładka (navmesh, granice kafli, typ agenta).
- **Tryb gry**: w widoku sceny (świat serwera) agenci mają kółka w kolorach statusu i linię prędkości; zaznaczony agent pokazuje ścieżkę (rogi korytarza), prędkość zamierzoną (żółta) i po omijaniu (zielona), status i ile zostało. Na świecie klienta mapy streamingowej widać kafle, które ten klient ma. Przełącznik: okno Nawigacja → Agenci w trybie gry.
- **Okno Instancje**: dla każdej instancji mapy agenci, ilu idzie, ilu czeka na ścieżkę, ms nawigacji na tick (średnio), przeszkody wycinające.
- **Asystenci AI (MCP)**: `bake_navmesh` (bake i statystyki), `navmesh_status` (pliki, kafle, graf, w trybie gry stan instancji), `find_path` (ścieżka między dwoma punktami).

## Wydajność

Pomiary (Release, AMD Ryzen 7 5800X, 8 rdzeni / 16 wątków): 2000 agentów `Direct` z pełnym omijaniem na mapie 1 × 1 km — ok. 0,95 ms na tick instancji przy 8 wątkach; 5000 — ok. 1,8 ms przy 16. Długie trasy na mapie 4 × 4 km (200 agentów, cele 1–2 km): 0,37 ms na tick. Bake 4 × 4 km: ok. 9 s na 16 wątkach. Szczegóły i metoda: `docs/design/navigation-benchmark.md` w repozytorium silnika.

Wątki: praca agentów idzie porcjami na wątki serwera, które akurat nie tickują innych instancji (Ustawienia projektu → Network → wątki instancji); bez wolnych wątków liczy się na wątku instancji.
