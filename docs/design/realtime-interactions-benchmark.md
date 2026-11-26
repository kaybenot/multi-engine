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
