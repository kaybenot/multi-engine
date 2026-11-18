# Nawigacja

Navmesh (siatka nawigacyjna) i agenci, którzy po nim chodzą. Navmesh powstaje z geometrii poziomu (bake w edytorze), serwer wczytuje go dla każdej mapy i dzieli między jej instancje, a agenci (NPC) idą po nim do celów wskazanych przez kod gry.

## Bake

Okno → Narzędzia → **Nawigacja** → **Bake**. Navmesh powstaje z:

| Źródło | Uwagi |
|---|---|
| encje **Static** z `Collider` | prostopadłościany, kule, kapsuły i siatki (`Mesh`, pliki `.col`); tylko warstwy kolizji zaznaczone w ustawieniach bake'a; bez wyzwalaczy, ciał ruchomych i postaci. Prostopadłościany, kule i kapsuły są pełne (grunt w ich środku nie jest do chodzenia); siatki są powierzchniami — wnętrze zamkniętego budynku z siatki wytnij `NavModifier` z obszarem NotWalkable |
| tereny (`Terrain`) | ich height field kolizji (`.hcol`, zapisywany razem z terenem) |
| `NavModifier` | bryła (prostopadłościan / walec): navmesh w środku dostaje obszar albo jest wycięty |
| `NavLink` | połączenie, którego navmesh sam nie ma (skok, drabina, przerwa) |
| `WaterSurface` | grunt pod głęboką wodą nie jest do chodzenia; typy agentów, które pływają, chodzą po powierzchni (obszar Water) |

Bake działa w tle i przyrostowo: navmesh składa się z kafli (domyślnie 32 × 32 m), a kafel jest liczony ponownie tylko wtedy, gdy zmieniła się geometria wokół niego albo ustawienia. **Auto-bake** robi to sam chwilę po zmianie sceny. Widok sceny pokazuje navmesh w kolorach obszarów (Gizmo → Pokazuj navmesh) i kafle nieaktualne (pomarańczowe ramki).

Pliki są obok pliku mapy: `Assets/Maps/<Mapa>.navmesh/` (mapa bez pliku `.map`: obok jej pierwszej sceny), więc trafiają do gita i do buildu gry. Mapy streamingowe mają kafle w plikach per komórka mapy.

## Ustawienia (Ustawienia projektu → Navigation)

* **Typy agentów**: nazwa, promień, wysokość, najwyższy stopień, najbardziej strome zbocze, pływanie. Każdy typ ma własny navmesh. Domyślny „Humanoid” ma wymiary domyślnego `CharacterController`.
* **Obszary** (do 32): koszt (ile liczy się metr przejścia), kolor. Wbudowane: Walkable, NotWalkable, Water, Jump.
* **Bake**: rozmiar woksela i kafla, dokładność, warstwy kolizji.
* **W czasie gry**: budżet szukania ścieżek na tick (węzły A* wszystkich żądań instancji razem), liczba wyszukiwań naraz, rozmiar jednego wyszukiwania, wspólny cel (od ilu agentów idących w jedno miejsce liczone jest pole przepływu) i promień pola, odległość długiej ścieżki, navmesh na klientach.

Serwer wczytuje navmesh mapy przy tworzeniu instancji. Wszystkie instancje tej samej mapy w procesie dzielą jedną kopię (tylko do odczytu).

## Otwarte światy

* **Długie ścieżki** (dalej niż „Odległość długiej ścieżki”, domyślnie 200 m): najpierw plan po grafie kafli (zapisywanym przy bake'u, `<agent>.navgraph`), potem dokładne wyszukiwanie tylko kilka kafli naprzód — kolejne odcinki w drodze. Koszt jest w tym samym budżecie na tick co zwykłe wyszukiwania, a pamięć jednego wyszukiwania nie rośnie z długością trasy. Agent na trasie kilku kilometrów zaczyna iść po kilku tickach (plan liczy się porcjami).
* **Wspólny cel**: gdy w kolejce czeka wielu agentów (ustawienie „Wspólny cel”) do tego samego miejsca, ścieżki dostają z jednego pola przepływu (jedno przeszukanie od celu w promieniu pola) zamiast liczyć każdą osobno — tłum zbiegający się do punktu nie zapycha kolejki.
* **Mapy streamingowe**: navmesh jest zapisany w plikach per komórka mapy. Serwer wczytuje całość. Klient z włączonym „Navmesh na klientach” trzyma tylko kafle komórek wokół kamery (pierścień Full streamingu komórek) — zapytania na kliencie dalej niż ten pierścień nic nie znajdują.
