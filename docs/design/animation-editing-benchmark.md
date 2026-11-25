# Edycja animacji: pomiary

Pomiary do [animation-editing.md](animation-editing.md). Program: `build\Release\bin\animation_bench.exe`
(źródło: `packages/me.animation/tests/AnimationBench.cpp`), bez okna i GPU. Każdy przypadek: świat klienta
z N encjami, 10 klatek rozgrzewki, potem średnia z 300 klatek `AnimationSystem::update` (60 Hz). Release,
jeden wątek, AMD Ryzen 7 5800X, Windows 11. Wyniki to mediana z trzech przebiegów.

Cele (z zadania, do zweryfikowania):

* klient: 10 000 encji × 4 ścieżki właściwości poniżej ~1 ms na klatkę (1 wątek),
* koszt postaci z kośćmi nie rośnie o więcej niż kilka procent względem wersji wyjściowej,
* pola sterowane klipem nie zużywają pasma, dopóki klip gra.

Szkielet testowy: 60 kości (kręgosłup + 9 kończyn po 6), klipy 1 s, 30 Hz, wszystkie kości z animowaną rotacją.

## Etap 0: wersja wyjściowa (0.4, przed zmianami)

| przypadek | encje | ms / klatkę (klient) | µs / encję |
|---|---:|---:|---:|
| kości (jeden klip) | 100 | 0,214 | 2,14 |
| kości (cross-fade) | 100 | 0,345 | 3,45 |
| kości (blend tree, 2 klipy) | 100 | 0,371 | 3,71 |
| kości (jeden klip) | 1000 | 2,184 | 2,18 |
| kości (cross-fade) | 1000 | 3,494 | 3,49 |
| kości (blend tree, 2 klipy) | 1000 | 3,886 | 3,89 |

„Cross-fade”: klip zmienia się co 0,1 s, przenikanie trwa 0,2 s, więc przez cały czas mieszane są dwa klipy.
Właściwości i sieć: od etapu 1 (tych funkcji jeszcze nie ma).
