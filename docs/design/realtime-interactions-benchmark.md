# Szybkie interakcje w sieci: pomiary

Wyniki benchmarku `realtime_bench` (Release) i testów scenariuszowych `realtime_tests` dla
[realtime-interactions.md](realtime-interactions.md). Każdy etap dopisuje swoje sekcje.

Uruchomienie:

```bat
build.bat release
build\Release\bin\realtime_bench.exe            :: wszystkie sekcje
build\Release\bin\realtime_bench.exe baseline   :: jedna sekcja
```

Środowisko: serwer i klienci w jednym procesie (`PlaySession`), sieć w pamięci; czas ticku serwera to
`MapInstance::stats().tickMs` (cały tick: gra, systemy pakietów, replikacja), bajty to wszystko, co serwer wysłał
klientom, podzielone przez liczbę klientów i sekundy.

## Cele

| Cel | Wartość orientacyjna |
|---|---|
| nagrywanie historii, 500 encji w grupach | < 0,1 ms na tick |
| 1000 rozstrzygnięć interakcji na sekundę | < 0,5 ms na tick (bez kosztu resolverów projektu) |
| 2000 aktywnych pocisków balistycznych | zero ruchu sieciowego na tick poza startem, zmianą toru i końcem |
| zgodność predykcji celu z serwerem (ping 20/80/150 ms, jitter ±15 ms, utrata 2 %) | ≥ 99 % |
| widz w `Engaged`: wynik przed końcem elastycznego zatrzymania | ≥ 95 % |

## Etap 0: punkt odniesienia

Instancja z 500 poruszającymi się encjami i 4 klientami (opóźnienie 40 ms), bez nowych systemów. Kolejne etapy
porównują swoje systemy z tym kosztem. Wyniki Release: sekcja „Etap 1” (pierwszy pomiar w Release).

## Wyniki (Release, wszystkie etapy)

Sprzęt: AMD Ryzen 7 5800X (8 rdzeni, 16 wątków), 32 GB RAM, Windows 11, MSVC, Release. Instancje tickują na jednym
wątku (`instanceThreads = 1`), więc liczby to koszt jednej instancji. Pomiar z 26.11.2026, po etapie 9.

### Cele

| Cel | Wymagane | Zmierzone | Gdzie |
|---|---|---|---|
| nagrywanie historii, 500 encji w grupach | < 0,1 ms / tick | **0,050 ms** (60 Hz), 0,056 ms (20 Hz) | `groups` |
| 1000 rozstrzygnięć / s | < 0,5 ms / tick | **0,028 ms** kolejki (0,093 ms cały tick instancji); 4000 / s: 0,19 ms | `interactions` |
| 2000 pocisków balistycznych | 0 B na tick w locie | **0 B** w 3 s lotu (koszt 0,24 ms / tick; 10 000: 1,33 ms) | `projectiles` |
| zgodność predykcji sędziego (20–160 ms, jitter ±15 ms, utrata 2 %) | ≥ 99 % | **100 %** (230 / 230; test `TargetView`: 133 / 133 na każdym z pingów 20, 80, 150 ms) | `client`, `realtime_tests` |
| widz Engaged: wynik przed końcem zatrzymania | ≥ 95 % | **100 %** (267 kontaktów; Observing 98,9 %) | `testWatchersSeeResults` |

### Koszt po stronie klienta i ruch

| Co | Wynik |
|---|---|
| klient w walce (8 graczy, grupy, 200 strzał, predykcja sędziego) | **0,018 ms / klatkę** (najgorsza klatka 0,079 ms) |
| ruch do klienta w tej walce | 8,8 kB/s |
| strumień wejść, zawsze włączony | 1,7 kB/s w górę, 0,35 kB/s w dół (potwierdzenia), +0,001 ms / tick przy 16 graczach |
| start akcji | 141 B raz, 0 B w trakcie (`realtime_tests`) |
| `Actions.IsInWindow` | 7–13 ns na zapytanie |
| grupy (167 grup, 500 członków) | 0,19 ms / tick budowania grup + 0,05 ms historii |
| gra bez nowych funkcji | 0 grup, 0 historii, 0 B dodatkowych (wiersz „0 in groups”: ten sam ruch co punkt odniesienia) |

### Zmiany po pierwszym pomiarze Release

* **Pociski: 2,74 → 0,24 ms / tick (2000 w locie).** Sprawdzanie trafień robiło dla każdej pary (pocisk, gracz)
  wyszukanie w mapie mieszającej i liniowe przejście po zgłoszeniach opóźnienia widoku, a test odległości pomijał
  graczy; `castWorld` szukał komponentów po nazwie przy każdym promieniu. Teraz: cele z ich osią i opóźnieniem raz
  na tick, test odległości dla każdej pary (dla gracza: część toru z ostatnich 1,2 s), mapa tylko dla par blisko,
  identyfikatory komponentów raz.
* **Predykcja w benchmarku 97,4 % → 100 %:** pomiar liczył predykcje, na których wynik jeszcze nie dotarł w chwili
  końca pomiaru; porównanie wejść sędziego po obu stronach dla każdego rozstrzygnięcia nie znalazło żadnej różnicy.

### Pełne wyjście `realtime_bench all`

| section | entities | tick rate | clients | ms / server tick | B/s per client |
|---|---|---|---|---|---|
| baseline | 500 | 20 Hz | 4 | 1.379 | 131400 |
| baseline | 500 | 60 Hz | 4 | 1.505 | 394200 |

| section | clients | ms / server tick | B/s up per client | B/s down per client | events read |
|---|---|---|---|---|---|
| input stream off | 16 | 0.042 | 0 | 0 | 0 |
| input stream on | 16 | 0.043 | 1676 | 353 | 2480 |
| input stream off | 64 | 0.454 | 0 | 0 | 0 |
| input stream on | 64 | 0.532 | 1676 | 353 | 9920 |

| section | clients | ms / server tick | ms of steps / tick | steps / s | corrections |
|---|---|---|---|---|---|
| predicted steps | 16 | 0.157 | 0.0018 | 960 | 16 |
| predicted steps | 64 | 2.434 | 0.0099 | 3840 | 64 |

| section | entities | cost | |
|---|---|---|---|
| actions: IsInWindow | 1000 | 0.0069 ms / frame (6.9 ns each) | 13 in a window |
| actions: IsInWindow | 10000 | 0.1341 ms / frame (13.4 ns each) | 131 in a window |

| entities | tick rate | groups | ms / server tick | ms groups | ms history | B/s per client |
|---|---|---|---|---|---|---|
| 0 in groups + 500 outside | 60 Hz | 0 groups, 0 members, 0 recorded | 1.380 | 0.0000 | 0.0000 | 394200 |
| 500 in groups + 0 outside | 60 Hz | 167 groups, 500 members, 500 recorded | 1.957 | 0.1887 | 0.0504 | 394416 |
| 500 in groups + 500 outside | 20 Hz | 167 groups, 500 members, 500 recorded | 3.666 | 0.2002 | 0.0562 | 265236 |
| 500 in groups + 500 outside | 60 Hz | 167 groups, 500 members, 500 recorded | 3.786 | 0.1969 | 0.0637 | 795636 |

| section | load | resolved | ms of the queue / tick | ms / server tick | |
|---|---|---|---|---|---|
| interactions | 1000 / s requested | 999 / s resolved | 0.0281 | 0.093 | waiting 122 |
| interactions | 4000 / s requested | 3998 / s resolved | 0.1925 | 0.328 | waiting 485 |

| section | count | ms of projectiles / tick | ms / server tick | traffic |
|---|---|---|---|---|
| projectiles | 2000 flying | 0.2406 | 0.255 | 0 bytes in 3 s of flight |
| projectiles | 10000 flying | 1.3277 | 1.387 | 0 bytes in 3 s of flight |

| section | load | client ms / frame | B/s per client | judges' predictions matched |
|---|---|---|---|---|
| client | 8 players, 16 in groups, 200 arrows | 0.018 (worst 0.079) | 8785 | 100.0 % (230 of 230) |

### Testy scenariuszowe (`realtime_tests`, Debug i Release: 263 sprawdzenia, 0 błędów)

Wyniki każdego etapu: `realtime-interactions.md` §12. Najważniejsze: zegar 2–3 ms średniego błędu; watermark
dokładny przy 10 % utraty i przestawiania; predykcja bez korekt od jittera; akcje: te same odpowiedzi na serwerze
i 3 klientach; `TargetView` zgodny z ekranem gracza w 100 %; lag switch bez korzyści; 1v1v1 przyczynowo poprawne;
2000 pocisków bez ruchu sieci, tory identyczne co do bitu; odbicie bez skoku; widzowie bez poprawionych wyników;
bezpieczeństwo (zawyżone D, cofnięte wejścia, szybki zegar, limity, walidator); determinizm 1 vs 4 wątki.

