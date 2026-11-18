# Pomiary nawigacji (me.navigation)

Pomiary pakietu nawigacji po każdym etapie od 3 wzwyż ([navigation.md](navigation.md)).

## Metoda

- Program: `build\Release\bin\navigation_bench.exe` (źródło `packages/me.navigation/tests/NavigationBench.cpp`),
  bez okna, Release. Serwer w procesie: prawdziwy `ServerHost` z transportem w pamięci (bez klientów), jedna
  instancja mapy z `NavigationSystem` dodanym tak jak w grze (hook pakietu), `instanceThreads` = 1 albo N.
- Scena **open1k**: mapa 1 × 1 km generowana w programie: teren (height field 1025², łagodne wzgórza do ±12 m,
  krok 1 m) + 600 brył (budynki 6–24 m, mury, rampy) w losowych miejscach (stałe ziarno). Bake w programie
  (te same funkcje co edytor), kafle 32 m, woksel 0,25 m.
- Scena **open4k** (etap 7): 4 × 4 km z tymi samymi elementami, długie trasy (cele 0,5–3 km).
- Agenci: N ∈ {100, 1000, 2000, 5000}, `Direct`, unikanie pełne (ORCA), typ Humanoid, prędkość 3–5 m/s,
  losowe cele w promieniu 150 m co 3–8 s (stałe ziarno). Wszystkie komórki obudzone (LOD 0) — wariant z
  graczami i uśpionymi komórkami osobno.
- 100 ticków rozgrzewki, 600 ticków pomiaru (20 Hz symulacji, liczone tak szybko, jak się da). Czas faz
  ticku z `NavigationSystem::stats()`: żądania (pathfinding), sterowanie, unikanie, ruch, korekta; średnia i
  p95 na tick. Pamięć: navmesh (suma rozmiarów kafli), pula ścieżek (bloki), SoA.
- Polecenie:

```bat
navigation_bench.exe --scene open1k --agents 100,1000,2000,5000 --threads 1,8 --ticks 600
```

## Cele (do weryfikacji)

| Cel | Wartość |
|---|---|
| 2000 agentów `Direct` z unikaniem | < ~2 ms na tick instancji |
| Pathfinding | stały budżet węzłów A* na tick, niezależny od liczby żądań |
| Determinizm | 1 i N wątków → identyczne pozycje |

## Wyniki



Maszyna: AMD Ryzen 7 5800X (8 rdzeni / 16 wątków), Windows 11 Pro 10.0.26200, MSVC 14.51, Release.

### Etap 3 — agenci, bez unikania, 1 wątek

Scena open1k: bake 1024 kafli w 0,6 s (wszystkie rdzenie), 9021 polygonów, navmesh 2,1 MB. 100 ticków
rozgrzewki, 600 pomiaru, cele w promieniu 150 m co 3–8 s (`NavQuality` = Avoidance, ale unikania jeszcze nie
ma: kolumna „avoid” to tylko przepisanie prędkości).

| agents | threads | tick avg (ms) | p95 | requests | steer | avoid | move | correct | gather+scatter | A* nodes/tick | paths/tick | moving | path pool (MB) |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 100 | 1 | 0.104 | 0.124 | 0.004 | 0.075 | 0.000 | 0.021 | 0.001 | 0.004 | 23 | 0.9 | 96 | 0.5 |
| 1000 | 1 | 1.124 | 1.203 | 0.037 | 0.801 | 0.001 | 0.243 | 0.005 | 0.038 | 211 | 9.1 | 932 | 2.0 |
| 2000 | 1 | 2.267 | 2.675 | 0.077 | 1.613 | 0.002 | 0.487 | 0.010 | 0.078 | 421 | 18.2 | 1861 | 4.0 |
| 5000 | 1 | 5.774 | 7.083 | 0.203 | 4.110 | 0.008 | 1.222 | 0.026 | 0.206 | 1056 | 45.6 | 4655 | 10.0 |

* Koszt liniowy: ~1,15 µs na agenta w ruchu na tick (sterowanie ~0,8 µs: `findStraightPath` do 4 rogów co tick,
  skróty widoczności co 4 ticki, topologii co 40; ruch ~0,25 µs: `moveAlongSurface` + wysokość).
* Pathfinding: stały budżet 4096 węzłów na tick; przy tej scenie zużywane ~1000 (5000 agentów = ~46 nowych
  ścieżek na tick), więc kolejka się nie zapycha. Pierwsza wersja dawała slotowi jedno wyszukiwanie na tick
  (8 ścieżek/tick przy ~190 zużytych węzłach — przy 2000+ agentach kolejka rosła, a agenci czekali); teraz slot,
  który skończy, bierze następne żądanie w tym samym ticku, dopóki starcza budżetu.
* Gather + scatter (zapis `Transform`, `NavAgentState`) ~0,04 µs na agenta: indeksy gęstych pul się sprawdzają.
* Cel „2000 agentów z unikaniem < ~2 ms” wymaga etapu 4 (wątki): jeden wątek bez unikania to już 2,27 ms.

### Etap 4 — unikanie (ORCA), wątki

Te same warunki; `WorkerPool` z 0, 7 albo 15 wątkami roboczymi + wątek wywołujący (kolumna „threads”).
Sterowanie, unikanie i ruch idą jednym równoległym przejściem po agentach: ich kolumny to **czas CPU zsumowany
po wątkach** (dlatego przy 8 i 16 wątkach są większe niż czas ticku); pozostałe kolumny i „tick avg” to czas
rzeczywisty.

| agents | threads | tick avg (ms) | p95 | requests | steer | avoid | move | correct | gather+scatter | A* nodes/tick | paths/tick | moving | path pool (MB) |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 100 | 1 | 0.122 | 0.139 | 0.004 | 0.076 | 0.014 | 0.022 | 0.001 | 0.006 | 22 | 0.9 | 98 | 0.5 |
| 100 | 8 | 0.136 | 0.205 | 0.009 | 0.083 | 0.015 | 0.024 | 0.001 | 0.006 | 22 | 0.9 | 98 | 0.5 |
| 100 | 16 | 0.146 | 0.230 | 0.014 | 0.085 | 0.015 | 0.024 | 0.001 | 0.006 | 22 | 0.9 | 98 | 0.5 |
| 1000 | 1 | 1.364 | 1.492 | 0.039 | 0.819 | 0.197 | 0.245 | 0.005 | 0.058 | 217 | 9.1 | 932 | 2.0 |
| 1000 | 8 | 0.463 | 0.544 | 0.075 | 1.232 | 0.271 | 0.353 | 0.032 | 0.065 | 217 | 9.1 | 932 | 2.0 |
| 1000 | 16 | 0.524 | 0.647 | 0.095 | 1.230 | 0.271 | 0.350 | 0.059 | 0.068 | 217 | 9.1 | 932 | 2.0 |
| 2000 | 1 | 2.739 | 3.262 | 0.077 | 1.611 | 0.428 | 0.493 | 0.011 | 0.120 | 415 | 18.2 | 1863 | 4.0 |
| **2000** | **8** | **0.881** | 0.966 | 0.144 | 2.505 | 0.620 | 0.736 | 0.039 | 0.131 | 415 | 18.2 | 1863 | 4.0 |
| 2000 | 16 | 0.783 | 0.914 | 0.205 | 2.601 | 0.647 | 0.757 | 0.072 | 0.135 | 415 | 18.2 | 1863 | 4.0 |
| 5000 | 1 | 6.780 | 7.919 | 0.203 | 4.059 | 0.952 | 1.230 | 0.027 | 0.309 | 1064 | 45.6 | 4680 | 10.0 |
| 5000 | 8 | 1.961 | 2.113 | 0.353 | 5.902 | 1.423 | 1.761 | 0.047 | 0.319 | 1064 | 45.6 | 4680 | 10.0 |
| 5000 | 16 | 1.678 | 1.844 | 0.502 | 6.218 | 1.466 | 1.832 | 0.082 | 0.318 | 1064 | 45.6 | 4680 | 10.0 |

* **Cel osiągnięty**: 2000 agentów `Direct` z pełnym unikaniem — 0,88 ms na tick instancji przy 8 wątkach
  (0,78 ms przy 16); jeden wątek: 2,74 ms. 5000 agentów: 1,96 / 1,68 ms.
* ORCA (10 najbliższych sąsiadów z haszu 4 m) kosztuje ~0,2 µs na agenta; sterowanie (`findStraightPath`) zostaje
  największą częścią.
* Narzut puli: fazy tanie (korekta, wyszukiwania przy kilku slotach) rosną z liczbą wątków o kilkadziesiąt µs
  (budzenie wątków); przy 100 agentach wątki nic nie dają (0,12 → 0,14 ms). Pierwsza wersja miała cztery osobne
  `parallelFor` (korekta, sterowanie, unikanie, ruch); scalenie trzech ostatnich w jedno przejście dało 2000
  agentów / 16 wątków 0,97 → 0,78 ms.
* Czas CPU w częściach równoległych rośnie ~1,5× przy 8+ wątkach (pamięć podręczna, SMT), ale czas rzeczywisty
  spada 3–4×.
* **Determinizm**: `navigation_bench --agents 2000 --threads 1,16 --ticks 400 --determinism` — pozycje po 400
  tickach identyczne (porównanie bajtów). Test `navigation_tests` robi to samo dla tłumu 24 agentów (1 i 8 wątków).

### Etap 6 — przeszkody wycinające

`navigation_bench --agents 1000,2000 --threads 8 --obstacles 20`: 20 przeszkód 3 × 2 × 3 m z `carve = 1`, każda
przesuwana o 2 m co 2 s (zawsze dalej niż `moveThreshold`), agenci jak wyżej, budżet 2 przebudowy kafla na tick.

| agents | prywatna kopia navmesha (raz) | pamięć kopii | przebudowy / tick | ms na przebudowany kafel | faza przeszkód (ms/tick) | tick avg / p95 (ms) |
|---|---|---|---|---|---|---|
| 1000 | 3,4 ms | 2,0 MB | 0,79 | 0,162 | 0,138 | 0,583 / 0,922 |
| 2000 | 2,7 ms | 2,0 MB | 0,63 | 0,169 | 0,118 | 1,061 / 1,562 |

* Przebudowa kafla z warstw TileCache (32 × 32 m, woksel 0,25 m) kosztuje ~0,16 ms; z budżetem 2 na tick faza
  przeszkód mieści się w ~0,35 ms w najgorszym ticku.
* Kopia navmesha dla instancji to jednorazowo ~3 ms i tyle pamięci, ile navmesh mapy (tu 2 MB); robi się przy
  pierwszej przeszkodzie wycinającej w instancji, inne instancje mapy dalej dzielą wspólny navmesh.
* p95 ticku rośnie (1,06 → 1,56 ms przy 2000 agentów), bo agenci, których korytarz przechodził przez przebudowany
  kafel, planują ścieżki od nowa (w budżecie A*).
