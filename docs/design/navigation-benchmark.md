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

(od etapu 3)
