# Nawigacja

Navmesh (siatka nawigacyjna) i agenci, którzy po nim chodzą. Navmesh powstaje z geometrii poziomu (bake w edytorze), serwer wczytuje go dla każdej mapy i dzieli między jej instancje, a agenci (NPC) idą po nim do celów wskazanych przez kod gry.

## Bake

Okno → Narzędzia → **Nawigacja** → **Bake**. Navmesh powstaje z:

| Źródło | Uwagi |
|---|---|
| encje **Static** z `Collider` | prostopadłościany, kule, kapsuły i siatki (`Mesh`, pliki `.col`); tylko warstwy kolizji zaznaczone w ustawieniach bake'a; bez wyzwalaczy, ciał ruchomych i postaci |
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
* **W czasie gry**: budżet szukania ścieżek na tick, liczba wyszukiwań naraz, navmesh na klientach.

Serwer wczytuje navmesh mapy przy tworzeniu instancji. Wszystkie instancje tej samej mapy w procesie dzielą jedną kopię (tylko do odczytu).
