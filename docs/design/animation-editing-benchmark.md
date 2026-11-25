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

## Etap 1: klipy `.clip`, ścieżki właściwości, sieć

Ten sam program i maszyna; mediana z trzech przebiegów. „Właściwości”: encje bez szkieletu z `AnimationPlayer`
grającym zapętlony klip `.clip` (2 s, 4 ścieżki `Float` komponentu testowego, po 9 kluczy Hermite'a), czas klipu
przesunięty dla każdej encji. Serwer: `AnimationServerSystem::update` (tick 20 Hz), bez `MapInstance` (czas z `dt`).

| przypadek | encje | ms / klatkę lub tick | µs / encję | zmiana względem etapu 0 |
|---|---:|---:|---:|---:|
| kości (jeden klip) | 100 | 0,200 | 2,00 | −7% |
| kości (cross-fade) | 100 | 0,336 | 3,36 | −3% |
| kości (blend tree, 2 klipy) | 100 | 0,335 | 3,35 | −10% |
| kości (jeden klip) | 1000 | 2,015 | 2,02 | −8% |
| kości (cross-fade) | 1000 | 3,425 | 3,43 | −2% |
| kości (blend tree, 2 klipy) | 1000 | 3,393 | 3,39 | −13% |
| właściwości, 4 ścieżki (klient) | 1000 | 0,086 | 0,086 | nowe |
| właściwości, 4 ścieżki (tick serwera) | 1000 | 0,078 | 0,078 | nowe |
| właściwości, 4 ścieżki (klient) | 10 000 | 0,861 | 0,086 | nowe |
| właściwości, 4 ścieżki (tick serwera) | 10 000 | 0,760 | 0,076 | nowe |
| `AnimationPlayer` bez klipu | 10 000 | 0,226 | 0,023 | nowe |

* Cel „10 000 encji × 4 ścieżki < ~1 ms na klatkę klienta” osiągnięty (0,86 ms).
* Kości nie zdrożały, tylko potaniały: system nie szuka już co klatkę szkieletu i komponentów w haszach
  (indeks w gęstej puli sprawdzany w O(1), pliki sprawdzane raz na sekundę w `AnimationAssets::poll`).
* Droga do celu (przyczyny znalezione po pierwszym pomiarze 1,44 ms przy 10 000 encji):
  1. slot ścieżki miał ~200 B (adres jako trzy `std::string` w gorącej pętli) → gorąca część w jednej linii cache,
     adres i wartość „sprzed klipu” w osobnej tablicy: 1,44 → 1,34 ms;
  2. `std::fmod` w `clipFrame` (kilkadziesiąt ns w MSVC) → `floor`; jeden ruch o wadze 1 zapisuje pola w jednym
     przejściu (`writeDirect`), bez akumulacji i osobnego zapisu: 1,34 → 0,86 ms.
* Koszt bazowy encji z `AnimationPlayer`, która nic nie gra: 23 ns (iteracja po gęstej puli i sprawdzenie zmian).

Krzywe w runtime — próbki czy segmenty Hermite'a (jeden kanał `Float`, klip 2 s, 9 kluczy):

| reprezentacja | ns / wartość | bajty / kanał |
|---|---:|---:|
| segmenty Hermite'a (wyszukanie segmentu + wielomian, `Curve::evaluate`) | 8,8 | 360 |
| próbki 30 Hz (dwa odczyty + `lerp`, `sampleProperty`) | 6,4 | 244 |

Próbki są szybsze i przy typowych klipach właściwości (kilka sekund, kilka–kilkanaście kluczy) mniejsze. Segmenty
wygrałyby pamięcią przy bardzo długich klipach z rzadkimi kluczami (np. 60 s, 4 klucze: 48 B vs 7 kB). Zostają
próbki (jak dla kości); długie klipy właściwości są w „Otwartych sprawach” razem z kompresją klipów.

### Sieć (test `animation_tests`, drzwi z `Transform` sterowanym klipem)

2 klienci + trzeci dołączający w połowie ruchu, opóźnienie 40 ms ± 10 ms, 20 Hz, klip 2 s (obrót o 90°).
Bajty wysłane przez serwer w tickach od 3. do 38. po starcie klipu (sam ruch drzwi):

| ścieżka | bajty zawodne | bajty niezawodne | B/s |
|---|---:|---:|---:|
| `side: auto` (liczą obie strony, pole sterowane) | 0 | 117 (spawn spóźnionego gracza) | 0 dla ruchu |
| `side: server` (liczy serwer i wysyła) | 1445 | 0 | ≈ 800 |

Kąt drzwi u klientów i u spóźnionego gracza zgadza się z serwerem w czasie interpolacji (największa różnica 0,000°,
bo obie strony liczą ten sam wzór na tych samych próbkach). Start klipu to jedna wiadomość niezawodna
`AnimationPlayer` (o 8 B dłuższa niż w 0.4: `startTick`, `startTime`).

## Etap 3: koszt okna Animation Preview

Edytor Release, RTX 3070, okno Preview 760×560 z macką (Waving Tentacles, 8 kości) grającą klip; pomiar przez
`animation_preview` (`renders`, `lastRenderMs`):

| stan okna | renderów / s | CPU na render (nagranie) |
|---|---:|---:|
| widoczne | ≈ 250 (edytor bez limitu klatek) | 0,03–0,05 ms |
| karta w tle / zamknięte | 0 | 0 |

Renderer okna rysuje tylko w klatce, w której okno wywołało `draw()` (wzór z podglądu VFX), więc zasłonięte okno nic
nie kosztuje. To samo dotyczy małego podglądu w Inspektorze (rysuje się tylko, gdy zaznaczony jest plik z klipami).

## Etap 7: warstwy Animatora

`animation_bench` (Release, ta sama maszyna co etap 1), klient, postacie z 60 kośćmi, Animator z kontrolerem:

| przypadek | 100 postaci, ms / klatkę | 1000 postaci, ms / klatkę | µs / postać |
|---|---:|---:|---:|
| `AnimationPlayer`, jeden klip (dla porównania) | 0,205 | 2,004 | 2,0 |
| Animator, tylko warstwa bazowa | 0,221 | 2,231 | 2,2 |
| + warstwa nadpisująca (maska: połowa kości) | 0,313 | 3,261 | 3,3 |
| + warstwa addytywna (waga 0,5, zwykły klip: zmiana względem jego klatki 0) | 0,417 | 4,439 | 4,4 |
| + obie warstwy | 0,508 | 5,304 | 5,3 |

Koszt kości bez warstw się nie zmienił (jeden klip 2,00 ms / 1000 postaci, etap 1: 2,02 ms). Warstwa nadpisująca
kosztuje tyle co cross-fade (jedno próbkowanie klipu + mieszanie kości z maski); addytywna — próbkowanie, zmiana
względem pozy odniesienia (odwrotność liczona raz na ruch) i dodanie z wagą (nlerp, bez slerp). Pierwsza wersja
(slerp w dodawaniu, `poseDelta` z normalizacją) kosztowała 3,2 µs zamiast 2,2 µs na postać za warstwę addytywną.
Serwer warstw nie pozuje: liczy ich maszyny stanów (koszt jak dla warstwy bazowej) i ścieżki pól.

Test sieciowy (`animation_tests`, „layers in a game”): 2 klientów, 40 ± 10 ms. Atak górnej połowy ciała na
wyzwalacz: event gameplay `Hit` raz na serwerze 6 ticków po wyzwalaczu (0,25 s klipu przy 20 Hz), event kosmetyczny
`Whoosh` raz na każdym kliencie, ręka w pozie warstwy (60,0°), nogi z chodu (maska), oddech dodany (10,0°); po
`SetLayerWeight(..., 0)` drugi atak gra w maszynie serwera, ale bez eventów i bez wpływu na pozę (ręka 70,0° z chodu).

