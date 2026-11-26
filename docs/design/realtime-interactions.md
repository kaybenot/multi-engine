# Szybkie interakcje w sieci: czas sieciowy, wejścia, akcje czasowe, historia, rozstrzyganie, pociski

Dokument projektowy rozszerzenia `me.netcode` i trzech nowych pakietów (`me.actions`, `me.interactions`,
`me.projectiles`), które pozwalają zrobić szybką, precyzyjną walkę w sieci bez zmieniania silnika przez projekt gry.
Silnik nie zawiera żadnych mechanik walki: daje czas sieciowy, strumień wejść, akcje czasowe (dane z przedziałami
i zdarzeniami), historię stanu, grupy wysokiej wierności z poziomami opóźnienia widoku, odroczone rozstrzyganie
interakcji z politykami sędziowania, pociski i pomoce prezentacyjne. Reguły gry (co jest trafieniem, co obroną, ile
obrażeń) pisze projekt w C#.

Każdy etap to osobny commit („Interakcje sieciowe, etap N: …”). Status: [Postęp](#12-postęp). Pomiary:
[realtime-interactions-benchmark.md](realtime-interactions-benchmark.md).

---

## 1. Stan wyjściowy (sprawdzony w kodzie)

| Obszar | Co jest | Gdzie |
|---|---|---|
| Ticki i czas serwera | `MapInstance::tick()` co `1/tickRate` (domyślnie 20 Hz, gra lokalna 60 Hz). Stan po ticku z `currentTick() == T` wychodzi z numerem `T+1`, więc stan o numerze `N` opisuje chwilę `N/tickRate`. `LocalServer::update` woła `ServerHost::tick()` z akumulatora (tick `T→T+1` wykonuje się w chwili `(T+1)/tickRate` zegara procesu). Pusta instancja tickuje co N-ty tick (`emptyTickInterval`), więc jej licznik ticków nie jest zegarem ściennym. Pauza zatrzymuje ticki. | `MapInstance.cpp:90`, `LocalServer.cpp:106` |
| Zegar klienta | **Brak synchronizacji zegara.** `serverTickEstimate_` rośnie z `dt` i jest podciągany do najnowszego usłyszanego ticku; `renderTick() = estymata − interpolationDelay·tickRate`. Estymata to więc „czas serwera − jednostronne opóźnienie”, a nie czas serwera. RTT mierzy tylko predykcja ruchu (komenda → potwierdzenie) i transport (`TransportStats`). | `ClientHost.cpp:390` |
| Wejścia na serwerze | Jedyne wejście, które silnik wysyła sam, to ruch postaci: `MoveCommand {sequence, x, z, buttons}` 60 Hz (`kCommandRate`), każda komenda powtarzana w kilku pakietach (`kMaxCommandsPerMessage = 8`). Bez znaczników czasu. Serwer przetwarza komendy we własnym tempie (najwyżej tyle na tick, ile wynika z czasu, plus zapas). Pozostałe wejścia gra wysyła własnymi RPC. Akcje wejścia (`Input.json`: mapy, akcje, bindingi) liczy C# klienta (`InputActions.cs`) z `InputState`. | `Protocol.h`, `ClientPrediction.cpp`, `MapInstance.cpp:265` |
| Predykcja | Tylko własna postać z `CharacterController`: komendy symulowane od razu tą samą fizyką co serwer, `CharacterAck` z serwera → porównanie z krokiem, powrót do stanu serwera i ponowne odtworzenie niepotwierdzonych komend, offset wizualny wygasający wykładniczo (`correctionSmoothing`), duże różnice skaczą (`snapDistance`). Brak ogólnego mechanizmu dla komponentów i systemów C#. | `ClientPrediction.cpp` |
| Interpolacja | Historia próbek `Transform` per encja (`std::deque`), `sampleTransform` interpoluje na `renderTick()`. Jedno opóźnienie dla wszystkich encji. | `ClientHost.cpp:720–900` |
| Replikacja | Cienie komponentów per gracz, maski zmian, pola `Reliable` jako `ReliableUpdate` (niezawodne, uporządkowane), `Unreliable` w snapshotach z budżetem bajtów. AOI: `InterestGrid` + histereza. RPC: payload nieprzezroczysty, kolejka per gracz wysyłana po replikacji (spawn danej encji jest więc zawsze przed RPC z tego samego ticku). | `MapInstance.cpp` |
| Rozszerzenia protokołu | Brak: każda nowa wiadomość to nowy `Msg` w `Protocol.h` (wersja protokołu w `Hello`, niezgodna wersja = `Reject`). Pakiety rozszerzają sieć tylko przez komponenty, RPC i `NetcodeHooks`. | `Protocol.h` |
| Symulowana sieć | `LoopbackNetwork`: opóźnienie, jitter, utrata — **wspólne dla wszystkich połączeń**. Brak duplikacji i osobnego przestawiania kolejności (przestawienie wynika tylko z jittera). | `LoopbackTransport.h` |
| Tryb Play | `PlaySession`: serwer + N klientów w jednym procesie (`clientCount`, `addClient`), wspólne `NetConditions`, okno „Ustawienia gry” ustawia liczbę klientów i sieć. Dowolne N, więc 3 klientów (1v1v1) już działa. | `PlaySession.h` |
| me.animation | `AnimationPlayer.startTick/startTime` i `Animator.startTick` (pisze serwer), klient liczy fazę z `renderTick()`; spóźniony gracz od razu ma właściwą fazę. Eventy klipów z flagą server; `ClipVelocity`, warstwy, maska pól sterowanych (`setDrivenFields`) — zadanie „edycja animacji” jest ukończone (etapy 0–8). Klip nie ma wypiekanych trajektorii kości. | `AnimationComponents.h`, `docs/design/animation-editing.md` |
| Wątki | Instancje tickują równolegle w puli (`instanceThreads`), instancja na jednym wątku naraz, wynik nie zależy od liczby wątków (test etapu 11 map: 1 i 4 wątki → te same bajty u klientów). | `ServerHost.h`, `maps-and-streaming.md` |
| C# pakietów | Pakiet ma własny assembly (`Managed/*.csproj`), woła swoją bibliotekę przez `[DllImport("me.<pakiet>")]` z `CurrentWorld.NativeHost` (`MapInstance*` / `ClientHost*`). Systemy C# pakietu (`ServerSystem` / `ClientSystem`) są tworzone jak systemy gry. Stałe z ustawień projektu generuje `ProjectNamesGenerator` (`PhysicsLayers`, `NavAreas`, `InputActions`). | `Animation.cs`, `Engine.Generators` |

## 2. Decyzje i zmiany planu

1. **Czas sieciowy: `int64` mikrosekund od startu instancji (`NetTime`).** `TickToTime(T) = T·10⁶ / tickRate`
   (dzielenie całkowite, to samo po obu stronach), `TimeToTick(t) = ⌊t·tickRate / 10⁶⌋`. Czas instancji to czas
   jej ticków, nie zegar ścienny: pauza go zatrzymuje, skala czasu (`Simulation.TimeScale`) go nie zmienia (wejścia
   graczy idą w czasie rzeczywistym, jak komendy ruchu). „Teraz” serwera w czasie odbioru wiadomości i w czasie
   ticku `T→T+1` to `TickToTime(T+1)`: dokładnie ta chwila zegara procesu, w której tick się wykonuje (patrz
   `LocalServer`), i ten sam numer, z którym stan wyjdzie do klientów. Mapowanie jest więc spójne z `renderTick()`.
   Po zmianie mapy (nowa epoka) klient synchronizuje zegar od nowa (inna instancja = inny zegar).
2. **Synchronizacja zegara jest nowa** (nie było jej): klient wysyła `TimeRequest(t0)` (zawodnie, 20 razy na sekundę
   przez pierwszą sekundę, potem 4 razy), serwer odpowiada `TimeResponse(t0, ts)` przy odbiorze (ts = „teraz”
   instancji gracza). Klient bierze z okna ostatnich 16 próbek próbkę o najmniejszym RTT (najmniej kolejkowania)
   jako cel przesunięcia; widoczny zegar dogania cel zmianą tempa (najwyżej ±5 %), nigdy nie cofa się (jedyny skok:
   pierwsza próbka). Błąd systematyczny: serwer odbiera wiadomości tylko na granicy ticku, więc próbka zawiera
   kolejkowanie do pół ticku; okno min-RTT to tłumi. Zmierzone w etapie 1 (dokument pomiarów).
3. **Dotychczasowa interpolacja zostaje bez zmian** dla encji spoza grup (oś `renderTick()`, oparta na odebranych
   tickach). Encje w grupach wysokiej wierności klient pokazuje na osi `view_time = NetTime.Now − D`, gdzie `Now` to
   zsynchronizowany czas serwera. `D` musi pokryć jednostronne opóźnienie + interwał wysyłania + jitter, więc dla
   grup jest liczone z pomiarów (§4.6), a nie z `interpolationDelay`.
4. **Wejścia: osobny strumień obok komend ruchu.** `MoveCommand` zostaje (predykcja ruchu działa i jest
   przetestowana), dostaje tylko znacznik czasu (`NetTime` klienta w chwili utworzenia komendy) — serwer zapisuje go
   w historii jako „czas właściciela” stanu postaci. Strumień wejść niesie zdarzenia akcji wejścia oznaczonych
   w `Input.json` flagą `"network": true` (bez nowego sposobu definiowania wejść; okno Akcje wejścia dostaje
   pole wyboru) oraz zdarzenia silnika (zmiana offsetu widoku grupy). Znacznik czasu zdarzenia to `NetTime.Now`
   w chwili, gdy klatka klienta odczytała urządzenia. Precyzja = czas klatki klienta (60–240 Hz), niezależna od
   tickrate serwera. Dokładniejsze znaczniki ze zdarzeń SDL: „Otwarte sprawy”.
5. **Offset widoku jest zdarzeniem w strumieniu wejść, nie próbką w pakiecie.** Klient kwantuje `D` grupy do 1 ms
   i wysyła zdarzenie (kanał silnika) tylko przy zmianie. Dzięki temu `D(t)` jest funkcją schodkową znaną po obu
   stronach **identycznie** (to samo zdarzenie, ta sama redundancja i watermark co wejścia), a czas, w którym
   sędziujący zobaczył kontakt, jest liczony tak samo przez serwer i przez klienta przewidującego wynik.
6. **Rozszerzenia protokołu dla pakietów** (`Msg::Extension`, w obie strony): `[id rozszerzenia][długość][bajty]`.
   Pakiet rejestruje obsługę w `MapInstance` / `ClientHost` (`NetcodeHooks`); nieznane id są pomijane (rekord ma
   długość). Kolejność: rozszerzenia niezawodne idą w tej samej kolejce co RPC, czyli po spawnach z tego ticku.
   Protokół: wersja 6.
7. **Akcje replikowane jako niezawodna zmiana komponentu `ActionState`** (asset, czas startu, seed, parametry,
   numer sekwencji, czas przerwania), a nie jako osobny strumień zdarzeń. Zmiana pola `Reliable` jest już
   zdarzeniem: wychodzi tylko przy zmianie, niezawodnie i w kolejności połączenia; spawn i wejście w AOI dają
   spóźnionemu graczowi bieżącą akcję za darmo (late join). Nic nie idzie co tick. Pełna oś zdarzeń (start,
   przerwanie, koniec) jest w historii serwera (debugger, rozstrzyganie).
8. **Start akcji jest cofany do czasu wejścia.** Przewidziany start u właściciela ma czas = znacznik wejścia, które
   go wywołało. Kod gry na serwerze, czytając to wejście, woła `Actions.Start(e, a, at: input.Time)`; serwer
   przycina czas do `[teraz − limit, teraz]`. Gdy czasy się zgadzają, predykcja jest potwierdzona bez korekty;
   przycięcie lub odmowa = korekta (wejście od właściwej fazy, §9).
9. **Historia ma dwie osie dla encji sterowanych przez gracza**: oś serwera (to, co widzą inni) i oś właściciela
   (to, co właściciel widział u siebie: stan po ostatniej komendzie o znaczniku ≤ t). `History.TryGetState(e, t,
   axis)`. Sędziujący widzi własną encję w czasie teraźniejszym (predykcja), a cudze z opóźnieniem `D`.
10. **Czas sędziowania i limit kompensacji.** Kontakt ma czas `c` na osi serwera (oś akcji źródła). Sędziujący `J`
    zobaczył go w chwili `j`, pierwszej, dla której `j − D_J(j) ≥ c` (zwykle `j = c + D_J`). Rozstrzygnięcie zapada,
    gdy watermark wejść `J` ≥ `j`, albo gdy czas serwera przekroczy `j + limit` (limit typu interakcji, domyślnie
    200 ms) — wtedy bez brakujących wejść. Limit ogranicza więc spóźnienie wejść sędziującego po tym, co zobaczył,
    a nie całe cofnięcie (to ogranicza osobno zakres `D` dozwolony dla poziomu, §4.6). Zmiana względem zadania,
    które liczyło limit od kontaktu: przy 150 ms pingu `D ≈ 110 ms` + jednostronne 75 ms dawałoby ~190 ms, czyli
    stałe ocieranie się o 200 ms; tak liczony limit pokrywa opóźnienie i utratę pakietów, a nie samo `D`.
11. **Resolvery C# są wywoływane przez system C# pakietu, nie przez wywołanie zwrotne z C++.** Natywna kolejka
    zbiera żądania i ustala, które są gotowe; system `InteractionResolveSystem` (C#, `ServerSystem` pakietu, na
    końcu kolejności) pobiera gotowe konteksty, woła `[InteractionResolver]` i oddaje wyniki; natywny kod sortuje je
    deterministycznie, stosuje i rozsyła. Resolvery C++ (testy, pakiety) przechodzą tą samą drogą. Rejestr
    resolverów budowany raz przy starcie (bez szukania po nazwie w ticku).
12. **Częstotliwość w grupach: tick całej instancji.** Systemy C# gry działają raz na tick i nie da się ich wykonać
    częściowo dla wybranych encji, więc „podkroki tylko dla grup” wymagałyby drugiego modelu symulacji. Projekt
    z szybką walką ustawia tickrate instancji (Network > Tick rate, np. 60 Hz); precyzja okien i tak nie zależy od
    tickrate (akcje i pociski są funkcjami czasu, wejścia mają znaczniki). Grupy dają co innego: pierwszeństwo
    w budżecie snapshotów (członkowie grup i rozgrzewani zawsze pierwsi), historię i poziomy widoku. Zmierzone oba
    warianty kosztu (20 Hz vs 60 Hz, ten sam scenariusz) w dokumencie pomiarów.
13. **Grupy liczy serwer tylko dla encji z komponentem `NetFidelity`** (zasięg interakcji; marker, bez mechaniki).
    Encja bez niego nigdy nie wchodzi do grupy, nie ma historii ani kosztu. Gra bez `NetFidelity` nie płaci nic:
    system grup nie tickuje, nic nie idzie siecią.
14. **Kształty w historii są proste** (kapsuła z komponentu `HistoryShape`: promień, wysokość, przesunięcie).
    Zapytania w przeszłości liczy matematyka kapsuł/sfer/odcinków, bez fizyki. Hitboxy na kościach w runtime: poza
    zakresem (wypiekane wolumeny akcji je zastępują).

## 3. Model czasu

```
czas serwera  ──────────────c──────────────────────────────▶   (kontakt c: oś akcji źródła)
                            │
źródło A (D_A)   widzi B z opóźnieniem D_A; własną akcję w teraźniejszości (start = czas jego wejścia)
                            │
cel B (D_B)      ───────────┼──────── j = c + D_B ────────▶   B widzi cios A na ekranie w chwili j (swojego zegara)
                            │              │ wejście B (obrona) w [j − okno, j]
                            │              └──▶ dociera na serwer po owd_B; watermark_B ≥ j  ⇒ rozstrzygnięcie
                            │                                         (najpóźniej j + limit)
widz S (D_S)     ───────────┼─────────────────────────── c + D_S ─▶  S pokazuje kontakt; wynik dociera
                                                                       w chwili ≈ j + owd_B + owd_S
                                                                       (Observing: D_S ≥ D_B + owd_B + owd_S)
```

* `NetTime.Now` na kliencie = szacowany czas serwera (`§2.2`). Własna encja: teraźniejszość (predykcja).
* Encje w grupie `g`: `view_time = Now − D(g)`. `D` jest jedno dla całej grupy u danego klienta.
* Encje spoza grup: oś `renderTick()` jak dotąd.
* Wejście gracza ma znacznik `Now` z chwili odczytu urządzeń; dla sędziowania jego czas widoku to `t − D(g)`.
* `Engaged`: `D = owd + interwał wysyłania + k·jitter` (minimum dla płynnej interpolacji). `Observing`:
  `D_Engaged + zapas` (domyślnie 100 ms), żeby wynik interakcji docierał przed kontaktem na ekranie.

## 4. Pakiety, formaty, systemy

### 4.1 Podział na pakiety

| Pakiet | Zawartość | Zależności |
|---|---|---|
| `me.netcode` (rozszerzenie, 0.5) | `NetTime`, synchronizacja zegara, strumień wejść z watermarkiem, historia stanu, grupy i poziomy widoku, rozszerzenia protokołu, symulator sieci per klient (opóźnienie, jitter, utrata, duplikacja, przestawianie) | — |
| `me.actions` (nowy) | asset `.action`, kompilacja i wypiekanie z klipu, ewaluacja, `ActionState`, przewidywany start, integracja z animacją, okno edytora, MCP `action_asset` | `me.netcode`, opcjonalnie `me.animation` |
| `me.interactions` (nowy) | typy i polityki, kolejka odroczona, kontekst sędziowania, resolvery, predykcja wyniku, efekty przewidywane, oczekujący wynik, elastyczne zatrzymanie, telemetria, log rozstrzygnięć, debugger | `me.netcode`, opcjonalnie `me.actions` |
| `me.projectiles` (nowy) | pociski balistyczne (tor odcinkowy), pociski symulowane na serwerze, przewidywany wystrzał | `me.netcode`, `me.interactions`, opcjonalnie `me.physics` |

Konteksty wszystkich: server, client, editor.

### 4.2 Protokół (wersja 6)

| Wiadomość | Kierunek, kanał | Treść |
|---|---|---|
| `TimeRequest = 9` | k→s, zawodny | `t0` (µs zegara klienta) |
| `InputStream = 10` | k→s, zawodny | `coveredUntil` (NetTime), `firstSeq`, zdarzenia od najstarszego niepotwierdzonego: `Δt`, kanał, flagi, ładunek (≤ 16 B) |
| `Extension = 11` | k→s | `[id][len][bajty]` |
| `TimeResponse = 29` | s→k, zawodny | `t0`, czas serwera |
| `InputAck = 30` | s→k, zawodny | najwyższy ciągły numer zdarzenia |
| `Groups = 31` | s→k, niezawodny | zmiany grup widzianych przez gracza: id, poziom, członkowie |
| `Extension = 32` | s→k | `[id][len][bajty]` |
| `Input` (ruch) | k→s | jak było + znacznik czasu komendy |

### 4.3 Formaty

* `.action` (JSON, czytelny, typ assetu `Action`): `length`, `clip` (asset + nazwa), `priority`, `tracks` (tag →
  przedziały), `events` (czas, nazwa, `server`, parametry), `rootMotion` (wypiekana z klipu albo ręczna), `volumes`
  (trajektoria kości / gniazda jako kapsuły w czasie), tagi anulowania i buforowania wejść. Kompilacja do
  `Library/Imported/<id>.action` (binarny: czasy w µs, przedziały posortowane, tagi jako indeksy).
* `ProjectSettings/Actions.json`: `tags` (nazwy → `ActionTags.*`).
* `ProjectSettings/Interactions.json`: `types` (nazwa, polityka, limit, priorytet → `InteractionTypes.*`),
  grupy (`radius`, `approach`, histereza, `sendRate`), poziomy (`observingExtraMs`, `maxRate`, zakresy `D`),
  `projectileTypes` (→ `ProjectileTypes.*`).

### 4.4 Kolejność w ticku serwera (instancja)

1. odbiór (ServerHost): komendy ruchu, strumień wejść (bufor, watermark), `TimeRequest` → `TimeResponse`;
2. postacie (komendy, historia osi właściciela), gra C# (czyta `Inputs`, startuje akcje, zgłasza interakcje),
   systemy pakietów: akcje (start/koniec, zdarzenia akcji), pociski (tory, kolizje, żądania), interakcje
   (`InteractionResolveSystem` C# na końcu kolejki gry: gotowe → resolvery → wyniki), grupy (co N ticków),
   historia (nagranie stanu po ticku);
3. fizyka, `++tick`, replikacja (grupy pierwsze w budżecie), rozszerzenia i `Groups`.

### 4.5 Wątki i determinizm

Wszystko per instancja (stan w obiektach przypiętych do `MapInstance`), więc instancje dalej tickują równolegle.
Wynik nie może zależeć od liczby wątków: brak globalnego stanu, sortowanie wyników po (czas w osi sędziującego,
priorytet typu, id źródła, id celu, numer żądania). Klient i serwer liczą to samo na liczbach całkowitych:
fazy akcji, przedziały, `D(t)` jako funkcja schodkowa, tory pocisków jako funkcje czasu (`p(t) = p0 + v·t + ½g·t²`
z oporem w postaci zamkniętej, w `double`, ten sam kod).

### 4.6 Grupy i poziomy widoku

* Kandydaci: encje z `NetFidelity { reach }`. Para jest w zasięgu, gdy `|a−b| ≤ reach_a + reach_b + zapas`;
  wychodzi przy `× histereza`. Do tego `NetGroups.Hint(a, b, sekundy)` i aktywne żądania interakcji.
* Spójne składowe (union-find na siatce przestrzennej) → grupy. Łączenie: zostaje najstarsze id. Podział: id
  zostaje przy części z najstarszym członkiem, pozostałe dostają nowe.
* Poziom dla klienta: `Engaged`, gdy jego encja (widz) jest w grupie albo w promieniu `approach` od członka;
  `Observing` dla pozostałych grup, które klient widzi.
* Dozwolone `D` (przycinanie raportu): `Engaged ∈ [0, owd_serwer + interwał + 4·jitter + 50 ms]`,
  `Observing ∈ [0, max_Engaged + observingExtra + 50 ms]`; `owd_serwer` z RTT mierzonego przez serwer.
* Zmiana poziomu: tempo odtwarzania grupy u klienta zmienia się płynnie (przyspieszenie do `maxRate`, domyślnie
  1,25×; zwolnienie tylko bez aktywnego okna w grupie), bez skoków osi.

## 5. Bezpieczeństwo (zasady)

* Klient wysyła tylko wejścia, komendy ruchu i offsety widoku. Wyniki liczy serwer.
* Znacznik wejścia przycinany do `[teraz − (rtt + jitter + limit), teraz + tolerancja]`; offset widoku do zakresu
  poziomu. Wejście z przyszłości poza tolerancją odrzucane (metryka).
* Zbyt szybki zegar: suma czasu zdarzeń klienta rośnie szybciej niż czas serwera (okno 5 s, tolerancja 5 %) →
  zdarzenie bezpieczeństwa i odrzucanie nadmiaru.
* Dziury w strumieniu (zdarzenia starsze niż okno redundancji): rozstrzygnięcie bez nich, metryka, zdarzenie.
* Hooki gry: `[InputValidator]`, limity częstotliwości kanałów.

## 6. API (szkic C#)

```csharp
long now = NetTime.Now;
long vt = NetView.ViewTimeOf(player, group, now);
Actions.Start(e, attack, new ActionParams { Seed = s });
bool inWin = Actions.IsInWindow(e, ActionTags.WindowA, time);
if (History.TryGetState(e, time, HistoryAxis.Server, out var st)) { }
Interactions.Request(source, target, InteractionTypes.Hit, contactTime, payload);
[InteractionResolver(InteractionTypes.Hit)] static InteractionResult Resolve(in InteractionContext ctx) { ... }
var p = Projectiles.SpawnBallistic(new BallisticSpec { ... });
Presentation.HitStop(entities, minMs, maxMs, untilResolved: interactionId);
```

## 7. Etapy

| Etap | Zakres |
|---|---|
| 0 | rozpoznanie, ten dokument, środowisko testów scenariuszowych, szkielet benchmarku |
| 1 | czas sieciowy, synchronizacja zegara, strumień wejść, watermark, dziury, przycinanie, symulator sieci per klient |
| 2 | predykcja encji własnej (`[Predicted]`), bufor zdarzeń, wygładzanie, efekty przewidywane |
| 3 | `me.actions` |
| 4 | grupy, historia, poziomy widoku |
| 5 | `me.interactions` (rozstrzyganie) |
| 6 | `me.projectiles` |
| 7 | prezentacja, debugger, narzędzia |
| 8 | bezpieczeństwo i telemetria |
| 9 | dokumentacja i sample |

## 8. Środowisko testów scenariuszowych

`tests/realtime/Scenario.h`: serwer + N klientów w jednym procesie (`PlaySession` z modułem gry w C++), sieć
w pamięci z warunkami **per klient** (ping, jitter, utrata, duplikacja, przestawianie), zegar sterowany przez test
(klatki o stałym albo losowym `dt`, przesunięcie i tempo zegara klienta), skrypt wejść (`press(client, kanał, t)`),
asercje na wynikach. Bez okna i bez .NET (resolvery C++). Na nim stoją testy etapów 1–8 (`realtime_tests`) i
benchmark (`realtime_bench`, Release).

## 9. Otwarte sprawy

(uzupełniane w kolejnych etapach)

## 10. Poza zakresem

* Pełny rollback małej deterministycznej symulacji dla pojedynków 1v1 („bańka pojedynku”).
* Hitboxy na kościach liczone w runtime.
* Automatyczne wykrywanie botów z telemetrii (silnik daje dane).
* Migracja grup między instancjami lub serwerami.

## 11. Jak to jest zrobione

(uzupełniane w kolejnych etapach)

## 12. Postęp

* **Etap 0** — rozpoznanie (§1), decyzje (§2), model czasu (§3), projekt (§4–7), środowisko testów scenariuszowych
  (§8), szkielet benchmarku.
