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
