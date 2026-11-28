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
2. **Synchronizacja zegara jest nowa** (nie było jej): klient wysyła `TimeRequest(t0)` (zawodnie, 20 razy na sekundę,
   dopóki nie ma 32 próbek, potem 4 razy), serwer odpowiada `TimeResponse(t0, ts)` przy odbiorze (ts = „teraz”
   instancji gracza), w tym samym ticku. Klient uśrednia przesunięcia **lepszej połowy** okna 32 próbek (po RTT);
   widoczny zegar dogania cel zmianą tempa (najwyżej ±5 %) i nigdy się nie cofa (jedyny skok: pierwsza próbka).
   Zmiana względem pierwszej wersji (jedna próbka o najmniejszym RTT): przy jitterze ±15 ms na każdą stronę taka
   próbka bywa niesymetryczna (błąd do 15 ms); średnia z kilkunastu najlepszych ma błąd ~2–3 ms. Klient czyta sieć raz
   na klatkę, więc `t3` jest spóźnione średnio o pół klatki: odejmuje je (bez tej poprawki stały błąd −6,6 ms).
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
15. **Zmiana kursu pocisku u klienta: opóźnienie czasowe zamiast skoku.** Odbity pocisk przechodzi na oś nowego
    właściciela (u odbijającego gracza: „teraz”), więc pozycja na nowym torze w chwili pokazania jest daleko przed
    punktem kontaktu (7,8 m przy 150 ms). Zamiast przesuwać go przestrzennie, klient pokazuje go z opóźnieniem
    względem nowej osi i odrabia je tempem 1,25× (najwyżej 400 ms); do wyniku pocisk czeka w punkcie kontaktu.
16. **Walidatory wejść w C# działają raz na tick, na początku ticku instancji**, przed predykcją serwera, systemami
    gry i sędziami (§9.4), zamiast wywołania zwrotnego z wątku odbioru: kod gry nie musi być wielowątkowy, a
    wszystko, co czyta wejścia, i tak robi to później w tym samym ticku.
17. **Przykład Interaction Sandbox nie ma własnego panelu symulatora sieci.** C# gry nie ma dostępu do symulowanej
    sieci trybu Play (to narzędzie edytora), więc przykład korzysta z panelu Ustawienia gry → Symulowana sieć
    (per klient), narzędzia MCP `net_simulate` i okna Interaction Debugger (§9.6).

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

### 4.2 Protokół (wersja 8)

| Wiadomość | Kierunek, kanał | Treść |
|---|---|---|
| `TimeRequest = 9` | k→s, zawodny | `t0` (µs zegara klienta) |
| `InputStream = 10` | k→s, zawodny | `coveredUntil` (NetTime), `firstSeq`, zdarzenia od najstarszego niepotwierdzonego: `Δt`, kanał, ładunek (≤ 16 B) |
| `ExtensionToServer = 11` | k→s | `[id pakietu][len][bajty]` |
| `TimeResponse = 29` | s→k, zawodny | `t0`, czas serwera |
| `InputAck = 30` | s→k, zawodny | najwyższy ciągły numer zdarzenia |
| `PredictionAck = 31` | s→k | stan przewidywanych komponentów po kroku, zdarzenia potwierdzone / odrzucone |
| `Groups = 32` | s→k, niezawodny | grupy widziane przez gracza: id, poziom, członkowie |
| `Extension = 33` | s→k | `[id pakietu][len][bajty]` (me.actions, me.interactions, me.projectiles) |
| `Input` (ruch) | k→s | jak było + znacznik czasu komendy |
| `CharacterAck` | s→k, zawodny | stan postaci po komendzie + (od wersji 8) czas komendy, memo drive (`run`, `yaw`) i `final` (kod gry widział wszystkie wejścia do czasu komendy) |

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
2. postacie (komendy; z `commandsWaitForInputs` komenda w chwili świeżego wejścia albo za watermarkiem czeka tick;
   przed krokiem dostawca `MoveDrive` mówi, co steruje postacią w oknie komendy; historia osi właściciela), gra C# (czyta `Inputs`, startuje akcje, zgłasza interakcje),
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

Sprawdzone testem `testThreadCountDeterminism`: 4 graczy, każdy we własnej instancji (Personal), w każdej AI z ciosami
(`TargetView`, gracze wciskają blok w chwilach z własnego ziarna) i łucznik; ten sam przebieg na 1 i na 4 wątkach
daje identyczne 230 rozstrzygnięć (wynik, chwila sędziego, komplet wejść), tory pocisków i stany historii co do bitu.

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

1. **Znaczniki wejść z dokładnością klatki.** Czas wejścia to chwila, w której klatka klienta odczytała urządzenia
   (60–240 Hz). Dokładniejsze byłyby znaczniki zdarzeń SDL (`SDL_Event::timestamp`) przeliczone na czas sieciowy:
   wymaga przeniesienia znacznika z okna do `InputState` (czas per zdarzenie klawisza / przycisku) i do akcji wejścia
   w C#. Propozycja: `InputState` dostaje kolejkę (kod, czas) ostatnich zmian; `Input.Update` bierze czas zmiany
   zamiast czasu klatki.
2. **Kroki predykcji mają stałe 60 Hz.** Gra z inną częstotliwością logiki przewidywanej potrzebuje ustawienia
   projektu (Prediction > Step rate) przekazywanego klientowi w `Welcome`, bo obie strony muszą liczyć te same kroki.
3. **Opóźnienie Observing nie zależy od sędziów grupy.** Widz Observing dostaje wynik przed pokazaniem kontaktu w ok.
   60 % przypadków (reszta w czasie zatrzymania elastycznego, 98,9 % ≤ 250 ms). Pewność bliską 100 % dałoby D grupy u
   widza ≥ najdłuższe oczekiwanie serwera na sędziów tej grupy (opóźnienie ich wejść + limit kompensacji). Propozycja:
   serwer dołącza do listy grup (`Groups`) dla widzów Observing najdłuższe zmierzone opóźnienie wejść członków-graczy;
   klient bierze `max(obecne D, to + zapas)` z limitem z ustawień.
4. **Walidatory C# działają po odbiorze, raz na tick.** `[InputValidator]` widzi wejścia tego ticku przed kodem gry,
   krokami predykcji serwera i sędziami (wszystko to czyta wejścia później w ticku), ale nie przed kodem natywnym
   pakietów czytającym kanały silnika (`0xFF00+`: zgłoszenia opóźnienia widoku są sprawdzane osobno, limitem z lagu).
   Kanały gry dzielą kubełek limitu z kanałami odległymi o 64 (stała tablica, bez alokacji) — gra z więcej niż 64
   kanałami sieciowymi, która chce osobnych limitów, potrzebowałaby większej tablicy.
5. **Szybki zegar jest tylko zgłaszany.** Jego wejścia i tak są przycinane do `now + inputFutureMs`, więc nie daje
   przewagi; co zrobić z graczem (ostrzeżenie, wyrzucenie), decyduje gra z `NetTelemetry`.
6. **Panel symulatora sieci w grze.** Przykład Interaction Sandbox korzysta z panelu edytora (Ustawienia gry →
   Symulowana sieć) i `net_simulate`. Panel w samej grze wymagałby API C# do warunków sieci trybu Play (np.
   `PlaySession.SetNetwork(klient, warunki)` dostępnego tylko w edytorze, przez `EditorNative`).
7. **Okno Instances pokazuje liczby grup, nie ich listę.** Lista grup z członkami i D u każdego klienta jest w
   nakładce sceny i w `net_simulate`; osobne okno „Groups” można dodać, gdy będzie potrzebne.

## 10. Poza zakresem

* Pełny rollback małej deterministycznej symulacji dla pojedynków 1v1 („bańka pojedynku”).
* Hitboxy na kościach liczone w runtime.
* Automatyczne wykrywanie botów z telemetrii (silnik daje dane).
* Migracja grup między instancjami lub serwerami.

## 11. Jak to jest zrobione

### Etap 1: czas i wejścia

* `me/netcode/NetTime.h`: `NetTime` (µs, `int64`), `tickToTime` / `timeToTick` (dzielenie całkowite), `ClockSync`
  (okno 32 próbek, średnia lepszej połowy, zmiana tempa ±5 %, nigdy wstecz, skok tylko przy pierwszej próbce i przy
  błędzie > 250 ms do przodu; po pauzie serwera okno jest czyszczone).
* `MapInstance::netNow() = tickToTime(currentTick() + 1)`; `TimeRequest` → `TimeResponse` w kolejce zawodnej gracza
  (wychodzi na końcu tego samego ticku).
* `me/netcode/InputStream.h`: `ClientInputStream` (pierścień 256 zdarzeń po 32 B, pakiet = `covered` + najnowsze
  niepotwierdzone, najwyżej 32; czasy jako różnice od `covered`, varint) i `InputBuffer` (pierścień 1024 po numerze,
  `next` = wszystko przed nim jest, watermark = `covered` pakietu, którego wszystkie zdarzenia są; dziura, gdy pakiet
  zaczyna się za `next`; przycinanie czasu do `[now − maxAge, now + future]`; czasy rosnące). `InputAck` raz na tick,
  w którym przyszedł pakiet.
* Limity: `maxAge = clamp(lag + 4·jitter + 50 ms, 100 ms, maxInputAgeMs)`, gdzie `lag` = wygładzone `now − covered`
  z pakietów gracza (serwer mierzy sam, bez ufania klientowi); `future = inputFutureMs` (30 ms).
* Klient wysyła strumień co klatkę (najwyżej `inputSendRate`, 120/s), gdy zegar jest zsynchronizowany. Włączenie:
  `ClientHost::enableRealtime()` (pakiety, `NetTime.Now` w C#, `Inputs.Record`, ustawienie projektu, komponent
  przewidywany). Gra bez tego nie wysyła nic nowego.
* C#: `NetTime` (`Now`, `TickToTime`, `TimeToTick`, `Synced`, `RoundTripMs`, `JitterMs`), `Inputs` (`Channel`,
  `ThisTick`, `Range`, `Watermark`, `Lag`, `Record`), `InputEvent`; akcje wejścia z `"network": true` w `Input.json`
  (pole wyboru w oknie Akcje wejścia) są wysyłane same z `Input.Update` (wciśnięcie, puszczenie, zmiana wartości).
  Kanał = numer akcji sieciowej w kolejności ustawień (te same mapy i akcje, które czyta `InputSettingsReader`).
* Symulator sieci: warunki per połączenie (`LoopbackNetwork::setLinkConditions`), duplikacja, przestawianie;
  `PlaySession::setClientNetworkConditions` / `setClientClockRate`; okno Ustawienia gry: presety i sekcja „Per klient”
  z RTT i jitterem zegara każdego klienta.

### Etap 2: predykcja encji własnej

* Komponent oznaczony `[Predicted]` (C#) / `ComponentRegistry::setPredicted` (C++, `ComponentDesc::predicted`) na
  encji, której właścicielem jest gracz: liczą go metody `[PredictedStep] static void Step(in PredictStep step)`
  (kod wspólny, Scripts/Shared) w **stałych krokach 60 Hz** na osi czasu sieciowego. Krok `k` = czas
  `[k·h, (k+1)·h)` i wejścia gracza z tego przedziału — te same po obu stronach.
* Serwer (`MapInstance::predictionSteps`): krok `k`, gdy watermark wejść gracza ≥ koniec kroku (albo czekanie
  przekroczyłoby `maxInputAgeMs`), nigdy przed własnym czasem; najwyżej 16 kroków na tick. Po kroku stan (Transform,
  jeśli encja nie ma `CharacterController`, i komponenty przewidywane) idzie do właściciela w `PredictionAck`
  (zawodnie, pełne wartości, raz na tick). Właściciel nie dostaje tych komponentów w snapshotach (zmienia je sam);
  pozostali gracze dostają je zwykłą replikacją.
* Klient (`ClientHost::predictionSteps`): po potwierdzeniu porównuje stan serwera z kopią po tym kroku (pierścień
  128 kroków); różnica → stan serwera i ponowne przeliczenie kroków po nim (replay). Potem kroki, których czas minął
  (końcowe), i **krok bieżący z dotychczasowymi wejściami** (tymczasowy: pokazany od razu, cofnięty i policzony
  ponownie w następnej klatce). Wciśnięcie działa więc w tej samej klatce, a nie dopiero po końcu kroku.
* Wygładzanie: skok pozycji przy korekcie (porównanie tej samej chwili przed i po korekcie, nie ruchu między
  klatkami) jest offsetem prezentacji wygasającym z `correctionSmoothing`; `sampleTransform` go dodaje. Większy niż
  `snapDistance` = teleport bez wygładzania.
* Zdarzenia z kroków: `PredictStep.Emit` — serwer zawsze, klient raz na klucz (encja, krok, typ, numer); zdarzenie,
  którego nie wyemitowało końcowe przeliczenie kroku (albo replay po korekcie), jest **odrzucone**
  (`PredictionRejected`; `Presentation.Predicted(key, onRejected, onConfirmed)` cofa podpięty efekt: VFX, dźwięk,
  animację reakcji); zdarzenia kroków potwierdzonych przez serwer są potwierdzone. Śledzenie kluczy jest w C++
  (`ClientHost::predictionEvent`, `takePredictionEffects`), C# tylko je czyta.
* Poprawki istniejącej predykcji ruchu (`CharacterController`), wykryte testem przy 150 ms pingu z jitterem: (1)
  serwer odrzucał komendy ruchu z pakietu, który przyszedł po nowszym (przestawienie kolejności), więc pomijał krok;
  teraz komendy są wstawiane w kolejności numerów, a brakująca na przodzie czeka, dopóki w kolejce jest mniej niż 6;
  (2) serwer wysyłał `CharacterAck` także w ticku bez przetworzonej komendy (stan już nie był „po komendzie N”);
  teraz tylko po komendzie. Wynik: przy pingu 150 ms, jitterze ±15 ms i utracie 2 % 0 korekt (wcześniej 31 w 3 s).

### Etap 3: akcje czasowe (me.actions)

* `ActionAsset.h`: `ActionDef` (długość, klip, priorytet, ścieżki tagów z posortowanymi, scalonymi przedziałami w µs,
  zdarzenia, root motion, wolumeny jako próbki odcinków w przestrzeni encji na starcie). Ewaluacja to czyste funkcje
  fazy (`inWindow` — początek włącznie, koniec wyłącznie, `nextWindow`, `rootMotionAt/Delta`, `sweep`,
  `eventsBetween`); interpolacja liczy ułamek z liczb całkowitych jednym dzieleniem. Plik źródłowy JSON (sekundy) i
  skompilowany binarny `MEAC` (wersja 1, nazwy tagów, indeksy rozwiązywane przy wczytaniu względem ustawień projektu).
* `ActionState` (komponent, wszystkie pola `Reliable`): akcja, start, koniec, origin, yaw, seed, parametr, numer
  startu, powód przerwania. To jest „zdarzenie” startu / przerwania: wychodzi raz, niezawodnie, w kolejności; spawn
  daje późnemu graczowi bieżący przebieg. Test: start = 141 B, przez 1 s akcji 0 B.
* `ActionTimeline`: 8 ostatnich przebiegów na encję (start, koniec, definicja), `at(e, t)` — przebieg aktywny w
  chwili `t` (nowszy ucina starszy). Zapytania `isInWindow` nie dotykają biblioteki (rekord trzyma wskaźnik na
  definicję).
* Serwer (`ActionsServerSystem`): `start` cofa czas do wejścia (najwyżej `maxBackdateMs`, domyślnie 250 ms),
  `interrupt`, zdarzenia serwerowe emitowane, gdy czas instancji je mija (cofnięty start: od razu te, które już
  minęły), klip akcji przez `AnimationPlayer` z `kAnimationExplicitStart` (nowa flaga me.animation: serwer nie
  nadpisuje `startTick/startTime`; czas klipu = czas od startu akcji × prędkość, także dla spóźnionego startu).
* Klient (`ActionsClientSystem`): przewidywany start u właściciela (`predictStart`, od razu w osi czasu i klipie),
  potwierdzenie, gdy serwer ma tę samą akcję z tym samym startem, korekta przy innym starcie (przycięty), odrzucenie
  po `1,5·RTT + 150 ms` bez startu po stronie serwera (przebieg usuwany z osi czasu). Zdarzenia na osi czasu, na
  której klient pokazuje encję (`ClientHost::viewTime`: własne encje teraz, cudze na czasie interpolacji, w etapie 4
  — grupy); start, który przyszedł po czasie, odtwarza zdarzenia z ostatnich 150 ms, starsze pomija.
* Zmiana w me.animation: klip z `kAnimationExplicitStart` gra na `viewTime(e)` zamiast `renderTick()` (własna encja:
  teraz). Pozostałe klipy bez zmian.
* Edytor: typ assetu `Action` (rdzeń), importer (kompilacja + wypiekanie root motion z `rootVelocity` klipu i
  wolumenów z trajektorii kości 60 razy na sekundę, ponownie po imporcie klipu), okno Action (oś czasu tagów i
  zdarzeń, właściwości, wolumeny, podgląd z boku, poza encji zaznaczonej w scenie przez `PoseOverrides`, nakładka
  w scenie: wolumeny i ścieżka root motion; undo przez `SnapshotUndo`), Ustawienia projektu → Actions (tagi,
  maksymalne cofnięcie), Inspektor pliku `.action`, narzędzie MCP `action_asset`. Build gry kopiuje skompilowane
  akcje. Generator C# `ActionTags.*` z `ProjectSettings/Actions.json`.
* C#: `MultiEngine.Actions` (`Actions.Start/Interrupt/RunAt/IsInWindow/ViewTime/Length/NextWindow/RootMotion/Sweep`,
  `ActionState`, `ActionEvent`, `ActionRun`).

### Etap 4: grupy, historia, poziomy widoku

* `NetFidelity { reach }` i `HistoryShape { radius, height, offset }` (me.netcode, pola `None`: tylko serwer, bez zmiany
  schematu). Grupy (`NetGroups`, co tick, tylko gdy istnieje encja z `NetFidelity`): kandydaci w gęstej tablicy, siatka
  na ziemi o boku najdłuższego dystansu pary, union-find (korzeń = mniejszy indeks: deterministycznie), para razem przy
  `d ≤ reachA + reachB + margin`, a już razem do `× hysteresis` (1,25); podpowiedzi (`hint`, z czasem wygaśnięcia; gra:
  namierzenie, me.interactions: czekająca interakcja). Stabilne id: składowa dostaje najstarsze (najmniejsze) id
  poprzednich grup swoich członków; przy podziale id zostaje przy części z członkiem najdłużej w grupie. Bufory
  robocze są polami (bez alokacji w ticku po rozgrzaniu).
* Historia (`StateHistory`): pierścień na encję (pojemność = tickrate × `historySeconds` + 2), gęste próbki
  `{czas serwera, czas właściciela, pozycja, rotacja, flagi}`, zdarzenia osi czasu (16 na encję), kształty.
  `tryGet` — wyszukiwanie binarne i interpolacja (pozycja liniowo, rotacja nlerp) na osi serwera albo właściciela
  (czas ostatniej komendy ruchu: komendy niosą teraz `NetTime` klienta, protokół v7). Nagrywanie: członkowie grup
  i encje do `lingerSeconds` po opuszczeniu grupy; `overlap`, `sweep` (kapsuły, segmentDistance), wynik posortowany.
* Poziomy widoku (`writeGroups`): klient dostaje listę grup, które widzi (zna członka), z poziomem: `Engaged`, gdy jego
  encja jest w grupie albo bliżej niż `approach` od członka; `Observing` w pozostałych. Wiadomość tylko przy zmianie.
* Klient (`GroupViews`): jedno `D` na grupę. `Engaged`: wiek najnowszego stanu (mierzony na snapshotach, a z dołu
  ograniczony połową najlepszego RTT zegara i pół tickiem — bez ruchu nie ma snapshotów) + 2·odchylenie + tick
  + 2 ms; `Observing`: + `observingExtraMs` (100 ms). `D` maleje graniem szybciej (do 1,25×), rośnie graniem wolniej
  (do 0,8×) tylko bez otwartego okna akcji w grupie (`ClientHost::setGroupBusy`, ustawia me.actions). Encja zmieniająca
  grupę (dołączenie, łączenie, wyjście) zachowuje pokazywane opóźnienie jako offset, który dryfuje z tymi samymi
  ograniczeniami: bez skoków obrazu. `viewTime(e)` i interpolacja (`viewTick(e)`) członków grup idą po `now − D`.
  Raport: zmiana `D` o ≥ 1 ms → zdarzenie strumienia wejść (`kInputChannelViewOffset`: grupa, D w µs).
* Serwer: raporty jako funkcja schodkowa na osi klienta, przycinane do `maxViewOffset(tier)` (zmierzone opóźnienie
  wejść gracza + tick + 4·jitter + 50 ms, `Observing` + extra); `judgeTime(gracz, grupa, chwila)` — pierwsze `j`
  z `j − D(j) ≥ chwila` po krokach funkcji. Członkowie grup są pierwsi w budżecie snapshotu.
* Warianty częstotliwości (§2.12): zmierzone w benchmarku (20 Hz vs 60 Hz instancji z 500 encjami w grupach i 500
  poza nimi).

### Etap 5: rozstrzyganie interakcji (me.interactions)

* Rozszerzenia protokołu (me.netcode): `Msg::Extension` / `ExtensionToServer` = `[u32 id][blob]`, obsługa per pakiet
  (`MapInstance::setExtensionHandler`, `ClientHost::setExtensionHandler`), nieznane id pomijane; rekordy niezawodne
  idą w kolejce RPC gracza (po spawnach tego ticku). `ClientHost::sampleTransformAt(e, czas)`.
* `InteractionsSettings` (`ProjectSettings/Interactions.json`): typy (nazwa, polityka, limit kompensacji, priorytet,
  okno wejść), typy pocisków; generator C# `InteractionTypes.*`, `ProjectileTypes.*`.
* `InteractionsServer::request`: sędziujący = właściciel celu (`TargetView`) / źródła (`SourceView`), strona bez
  właściciela → `ServerTime`; grupa drugiej strony; `judgeTime` z `MapInstance::judgeTime` (funkcja schodkowa
  zgłoszonych opóźnień); termin = `judgeTime + limit`; podpowiedź grupy dla pary na czas oczekiwania; kontekst od razu
  do klienta sędziującego. Gotowe: watermark sędziującego ≥ `judgeTime`, termin minął albo gracz wyszedł; `ServerTime`
  — gdy kontakt ≤ teraz. Uzupełnienie przy rozstrzyganiu: kompletność wejść, stany stron z historii (sędziujący na osi
  właściciela w `judgeTime`, druga strona na osi serwera w chwili kontaktu; bez historii — stan bieżący), przerwanie
  akcji źródła (me.actions, opcjonalnie: `startedBy(źródło, kontakt)`, `przerwane po` = koniec przebiegu > kontakt).
* Resolvery: C# `[InteractionResolver(typ)]` (system C# pakietu na końcu ticku zabiera gotowe, `submit`), C++
  `setResolver` (testy, pakiety); pozostałe gotowe rozstrzyga `update` (resolver C++ albo wynik 0). Stosowanie:
  sortowanie (judgeTime, −priorytet, źródło, cel, numer), zdarzenie `InteractionResolved` na serwerze, rekord do
  sędziującego i każdego gracza, który zna źródło albo cel, log (pierścień `logSize`).
* Klient sędziującego: w pierwszej klatce z `netNow ≥ judgeTime` uzupełnia kontekst swoimi danymi (własna encja
  teraz, druga strona z próbek interpolacji w chwili kontaktu), liczy ten sam resolver na swoich wejściach (te same co
  na serwerze) i emituje `InteractionPredicted`; wynik serwera porównuje (zgodny / korekta → `Corrected`).
* MCP `interaction_log` (narzędzie edytora), strona Ustawienia projektu → Interactions.

### Etap 6: pociski (me.projectiles)

* Tor: `positionAt(odcinek, g, opór, t)` w postaci zamkniętej (`double`, opór liniowy: `p0 + (v0 − g/k)(1 − e^{−kτ})/k
  + (g/k)τ`), odcinki do 8 (najstarszy wypada). `ProjectilePool`: gęsta tablica + indeks po id.
* Serwer co tick: świat statyczny raycastem od pozycji z poprzedniego ticku do bieżącej (postacie i encje z
  `NetFidelity` pomijane: klienci ich ciał nie mają), koniec czasu życia; encje z historią: dla encji gracza oś jego
  czasu (do czasu ostatniej komendy albo watermarku wejść, minus jego opóźnienie grupy właściciela pocisku), dla
  pozostałych oś serwera; odcinek toru z kroku ticku kontra kapsuła celu; trafienie → `Interactions.Request(właściciel,
  cel, typ interakcji pocisku, chwila kontaktu na torze, id pocisku)`. Gra rozstrzyga (koniec, odbicie, przejęcie).
* Sieć: rekordy rozszerzenia (start, odcinek, koniec) niezawodne, do graczy w zasięgu widzenia; w locie nic.
* Klient: tor na osi widoku właściciela (`viewTime(właściciel)`: własne strzały teraz), przewidywany wystrzał
  zastępowany startem serwera (dopasowanie po typie, właścicielu i czasie startu; inny start → offset wygasający),
  spóźniony odcinek → pocisk idzie dalej z pokazanego miejsca, z opóźnieniem czasowym względem osi nowego właściciela
  (odbity w stronę gracza przechodzi na jego oś „teraz”), odrabianym tempem 1,25× (najwyżej 400 ms); resztę w
  przestrzeni wygasza offset (~12/s). Trafienie czekające na wynik: pocisk stoi w punkcie kontaktu do wyniku (i do
  100 ms po nim — zmiana kursu z kodu gry może przyjść tick później). Świat statyczny też po stronie klienta (koniec
  pokazany od razu).
* Koszt (po pomiarze Release): cele trafień (encje z historią, z osią i opóźnieniem widoku gracza) liczone raz na
  tick, test odległości dla każdej pary (gracz: część toru z ostatnich 1,2 s, ruch do 8 m/s), stan sprawdzenia w mapie
  tylko dla par blisko, identyfikatory komponentów raz — 2000 pocisków: 0,24 ms / tick (wcześniej 2,74 ms).

### Etap 7: prezentacja

* Zatrzymanie elastyczne: `GroupViews::hold/release` — encja stoi na osi widoku od chwili zatrzymania co najmniej
  `minimum`, najwyżej `maximum`, a z tokenem (numer interakcji) do jego zwolnienia; potem dogania tempem jak przy
  zmianie D. `ClientHost::holdEntity/releaseHold`, C# `Presentation.HitStop`. Własne encje nie stoją (oś „teraz”).
* Kontakt na ekranie: serwer wysyła wiadomość o oczekującej interakcji sędziemu i każdemu, kto widzi którąś stronę;
  klient emituje `InteractionContact`, gdy jego widok źródła dojdzie do chwili kontaktu (sędzia: w swojej chwili),
  i liczy, czy wynik był już przed kontaktem, czy przyszedł w czasie zatrzymania. `stopUntilResolved` zatrzymuje
  strony do wyniku; wynik zwalnia zatrzymanie.
* Interaction Debugger (okno edytora, Window → Network): nagrywanie w trybie gry (także przy zamkniętym oknie),
  oś czasu rozstrzygnięć z chwilami kontaktu, sędziego i wyniku, tabela z powodem, predykcje sędziów; zapis sesji
  do `Saved/InteractionSessions` i odtwarzanie.
* Nakładki w widoku sceny (menu Gizmos): grupy (serwer: członkowie i ich historia z ostatnich 0,5 s; klient: grupy
  tak, jak je pokazuje, Engaged / Observing i D), ostatnie interakcje (strony w miejscu kontaktu z historii, kolor
  wyniku), tory pocisków (sekunda naprzód).
* Okno Instances: statystyki grup i historii (`MapInstance::describeRealtime`: grupy, członkowie, encje w historii,
  KB, połączenia, podziały, ms na tick). Przy okazji naprawione: `me.actions`, `me.interactions` i `me.projectiles`
  podawały wartości jako obiekt JSON zamiast par `[nazwa, liczba]`, więc okno ich nie pokazywało.
* MCP: `net_simulate` (warunki sieci wspólne albo jednego klienta, presety, zmierzony RTT i D grup u każdego klienta),
  `interaction_log`.

### Etap 8: bezpieczeństwo i telemetria

* `InputBuffer`: limit zdarzeń kanału gry (kubełek żetonów na czasach zdarzeń — rosnących i przyciętych, więc
  kłamstwo w czasie nic nie daje; domyślny z ustawień, własny z `setChannelRate`), odrzucenie zdarzenia
  (`kInputEventRejected`: nie ma go w `takeNew`, `forEachInRange`), `ClockRateCheck` (tempo `covered` względem czasu
  serwera w oknach 3 s; podejrzany po dwóch oknach z rzędu > 1,03), najdalsze „wyprzedzenie”.
* `MapInstance`: `setInputRate`, `rejectInput` (usuwa też z wejść ticku), licznik obciętych zgłoszeń opóźnienia
  widoku, `countJudged` (me.interactions liczy sędziowane i na limicie), `telemetry` / `telemetryJson` (gracze +
  agregaty: średnia, p95, maksimum RTT i opóźnienia wejść, sumy, podejrzani); RTT i utrata z transportu przez
  `IInstanceHost::transportStats`.
* C#: `[InputValidator]` (runner przed predykcją i systemami gry w ticku instancji), `Inputs.SetRate`,
  `NetTelemetry.Of` / `ExportJson`, `PlayerTelemetry`. MCP: `net_telemetry` (z zapisem do pliku). Ustawienia:
  Network → Zdarzenia wejścia na sekundę / naraz.

### Etap 10: root motion akcji steruje kontrolerem postaci (E27, opcja A)

* `MoveDrive` w `MoveIntent` (me.physics, `PhysicsWorld.h`): `Horizontal` (prędkość x/z zamiast chodzenia, plus
  `control` × zamiar), `Vertical` (y zamiast spadania), `Impulse` (ustaw / dodaj; po nim pół kroku grawitacji, więc
  wysokość wybicia to dokładnie v²/2g), `gravityScale`, `NoJump`. Obsługa w `JoltPhysicsWorld::moveCharacter`.
* me.netcode (`MoveDrive.h`): komenda ruchu ma okno czasu `[czas poprzedniej, własny czas)`; `DriveMemo` (`run`:
  start przebiegu, w który krok wszedł; `yaw`: kierunek ustalony na wejściu), `MoveDriveQuery`, dostawca na świat
  (`MapInstance` / `ClientHost::setMoveDriveProvider`). Serwer pyta na każdą komendę gracza i na każdy tick NPC;
  klient na każdy przewidziany krok i w replayu. `CharacterAck` niesie czas, memo i `final`; klient porównuje memo
  (`DriveMemo::agrees`: ten sam przebieg, yaw w 0,01 rad) obok błędu pozycji i replayuje od memo serwera.
* Odrzucenie a spóźniony start: krok klienta pomija przebieg, gdy potwierdzenie było `final`, jego czas minął start,
  a memo serwera nie weszło w ten przebieg (serwer odmówił). Gdy nie było `final` (serwer mógł nie widzieć wejścia),
  przebieg wchodzi przez memo w następnym kroku serwera, impulsy od fazy 0 — raz.
* Reguła czekania (`Network.realtime.commandsWaitForInputs`, domyślnie tak): komenda czeka, gdy świeże wejście
  ticku (kanały gry i pakietów) ma czas ≤ czasu komendy albo czas komendy > watermark; najwyżej `maxAge` gracza.
  Klient wysyła strumień wejść w każdej klatce z komendami (bez limitu częstotliwości), więc wejście przychodzi
  razem z komendą swojego czasu. Licznik `commandsHeld` w telemetrii.
* me.actions: `rootMotion.drive` w `.action` (plik skompilowany v3), czysta `evaluateDrive` (`src/ActionDrive.cpp`):
  przebieg `startedBy(to − 1)`, kierunki `param` / `start` / `facing` / `world`, impulsy w `[p0, p1)` (przy wejściu
  od 0), krzywa w części okna w `range`; rejestracja dostawcy w `ActionsServerSystem` / `ActionsClientSystem`. C#:
  `Actions.HasDrive`, `DirectionParam`, `ParamDirection`. Edytor: sekcja Drive w oknie Action; wypiekanie root
  motion nie nadpisuje już `drive` (`copyBakedRootMotion`). `play_status`: per klient `prediction{corrections,
  lastError, unacknowledged, drivenSteps}`.

## 12. Postęp

* **Etap 0** — rozpoznanie (§1), decyzje (§2), model czasu (§3), projekt (§4–7), środowisko testów scenariuszowych
  (§8), szkielet benchmarku.
* **Etap 1** — czas sieciowy, synchronizacja zegara, strumień wejść z watermarkiem, dziury, przycinanie, symulator
  sieci per klient, C# `NetTime` / `Inputs`, akcje sieciowe w Input.json, ustawienia projektu (§11). Testy:
  zbieżność zegara (20/80/150 ms, jitter ±15 ms: średni błąd 2–3 ms, najgorszy 6 ms), watermark przy utracie 10 %,
  przestawianiu 10 % i duplikatach 5 % (wszystkie zdarzenia raz, w kolejności, z czasem klienta), wejścia z
  przyszłości (zegar klienta 1,3×) i zbyt stare (lag switch 1,2 s) przycięte, dziura wykryta.
* **Etap 2** — kroki predykcji (`[Predicted]`, `[PredictedStep]`, potwierdzenia, replay, krok tymczasowy,
  wygładzanie, zdarzenia raz / odrzucone / potwierdzone, `Presentation.Predicted`), poprawki predykcji ruchu (§11).
  Testy przy 150 ms: wciśnięcie widoczne w tej samej klatce, ~200 kroków potwierdzonych bez korekty; korekta po
  zmianie stanu przez serwer: replay, skok 0,4 m wygładzony (najgorszy widoczny krok 0,09 m), przewidziane zdarzenie
  odrzucone; ruch postaci: 0,2 m po 50 ms (serwer 0), 0 korekt od jittera, pchnięcie 0,5 m wygładzone.
* **Etap 3** — pakiet `me.actions` (§11). Testy: ewaluacja i plik skompilowany (granice przedziałów, root motion,
  sweep, ten sam wynik po zapisie i odczycie), replikacja jedną zmianą (0 B w trakcie akcji), identyczne odpowiedzi
  `IsInWindow` serwera i 3 klientów (20/80/150 ms, jitter) dla ~700 chwil, późne dołączenie w trakcie akcji,
  przewidziany start przy 150 ms (widoczny w tej samej klatce, potwierdzony bez korekty; niedozwolony — odrzucony),
  klip od chwili startu akcji (spóźniony start o 120 ms wchodzi we właściwej fazie), zdarzenia raz (serwer: tylko
  serwerowe, klienci: wszystkie).
* **Etap 4** — grupy, historia, poziomy widoku (§11). Testy: tworzenie, łączenie (starsze id zostaje), histereza,
  podział, podpowiedzi; historia (interpolacja na obu osiach, kształty w przeszłości); u każdego klienta jedno
  opóźnienie dla wszystkich członków grupy (Engaged: 42 ms przy 20 ms pingu, 68 ms przy 80 ms; Observing: 208 ms przy
  150 ms), serwer zna zgłoszone opóźnienie z dokładnością do 1 ms; widz podchodzi do grupy: Observing → Engaged,
  trzecia encja dołącza do grupy (to samo id), tempo między 0,95× a 1,25× (bez skoku); gra bez `NetFidelity`: brak
  grup, historii i wiadomości.
* **Etap 5** — pakiet `me.interactions` i rozszerzenia protokołu (§11). Testy: `TargetView` przy 20/80/150 ms (jitter
  15 ms, utrata 2 %), 402 rozstrzygnięcia: wynik zgodny z tym, co gracz widział na ekranie w 100 % (przypadki w
  3 ms od krawędzi okna pominięte), predykcja klienta sędziującego zgodna z serwerem w 100 % (133/133 na każdym
  pingu; po 1 rozstrzygnięciu na klienta przyszło przed predykcją — pierwsze, zanim klient zsynchronizował grupę);
  lag switch (pakiety wstrzymane 0,6 s) → rozstrzygnięcie na limicie bez wejść, blok się nie liczy; 1v1v1 —
  przerwanie źródła 30 ms przed kontaktem unieważnia cios, 30 ms po — cios się liczy; strona AI → `ServerTime`
  w tym samym ticku.
* **Etap 6** — pakiet `me.projectiles` (§11). Testy: 2000 pocisków w locie, 0 B przez 1,5 s lotu, tory identyczne co do
  bitu na serwerze i 2 klientach (4000 porównań); pocisk lecący w gracza, który odbija go na swoim ekranie: kontakt
  wykryty w osi celu (−8 ms od chwili, w której tor dotarł do celu), cel zobaczył go 62 ms później (jego opóźnienie
  grupy), wynik „odbity”, nowy odcinek z nowym właścicielem u obu klientów od chwili kontaktu; pocisk rusza z miejsca
  kontaktu bez skoku (0,00 m; wcześniej 7,8 m), 179 / 109 ms za osią nowego właściciela, odrobione tempem 1,25×.
* **Etap 7** — zatrzymanie elastyczne, `InteractionContact`, Interaction Debugger, nakładki, statystyki w Instances,
  `net_simulate` (§11). Test: widzowie walki
  (3 graczy sędziujących przy 20/80/150 ms, jitter 15 ms, utrata 2 %): widz Engaged (80 ms, D 69 ms) — 267 kontaktów,
  wynik przed kontaktem 42 %, w czasie zatrzymania (≤ 250 ms) 100 %, średnio 68 ms czekania; widz Observing (150 ms,
  D 200 ms) — wynik przed kontaktem 62 %, w czasie zatrzymania 98,9 %; żaden widz nie zobaczył poprawionego wyniku.
* **Etap 8** — limity, walidatory, wykrywanie szybkiego zegara, telemetria (§11). Testy: zawyżone opóźnienie widoku
  (zgłoszone 800 ms) przyjęte jako 123 ms (tyle pozwala lag gracza przy 80 ms pingu), 178 zgłoszeń obciętych, uczciwy
  klient 0; wejście cofnięte o 400 ms przesunięte do −20 ms względem chwili wysłania (limit 150 ms, nigdy przed
  poprzednim wejściem); zegar 1,3× wykryty (zmierzone 1,23×, 3 okna), klienci przy 20/80/150 ms z jitterem 15 ms i
  utratą 2 % — 0 fałszywych alarmów przez 22 s; kanał 10/s (2 naraz): 21 ze 120 zdarzeń, 99 ponad limit; walidator
  odrzucił 60 z 60 złych, żadne nie trafiło do ticku ani do zakresu czytanego przez sędziego.
* **Etap 9** — dokumentacja: strony pakietów `me.actions`, `me.interactions`, `me.projectiles` i nowe sekcje
  `me.netcode` (grupy, zatrzymanie elastyczne, bezpieczeństwo i telemetria) po polsku i angielsku; samouczek 10
  „Szybkie interakcje w sieci”; strona podręcznika „Co widzi źródło, cel i widz” z diagramem osi czasu; README
  (sekcja i tabela pakietów); przykład **Interaction Sandbox** pakietu `me.interactions` (gracz, AI z mieczem, AI
  łucznik, akcja ataku z oknem obrony, odbijalna strzała; reguły tylko w kodzie przykładu), kompilowany razem z kodem
  samouczków w `build.bat test`. Test `testThreadCountDeterminism` (§4.5). Pomiary Release:
  [realtime-interactions-benchmark.md](realtime-interactions-benchmark.md).
* **Etap 10** — root motion akcji steruje `CharacterController` (E27, §11). Testy: `character drive` w engine_tests
  (doskok 11 m/s × 0,28 s = 3,08 m, `control`, impuls 7 m/s przy grawitacji ×1 i ×2: 2,497 / 1,248 m, ściana,
  `NoJump`); realtime: ewaluacja (okna dowolnej wielkości dają 3,000 m, impuls raz, także 100 ms po starcie),
  doskok przy 150 ms (jitter 15 ms, utrata 2 %) w 3 kierunkach — klient rusza w następnej klatce (0,18 m po 50 ms),
  serwer po pingu, oba 3,000 m, 0 korekt; wybicie przy 150 ms — szczyt serwera 2,497 m (v²/2g), 0 korekt; odrzut
  startowany przez serwer — 1 korekta, najgorszy widoczny krok 0,098 m, 1,500 m; doskok odrzucony przez serwer —
  1 korekta, predykcja odrzucona; serwer 20 Hz, 6 wybić: z regułą czekania 0 korekt (6 komend wstrzymanych), bez
  niej 6/6 pełnej wysokości (memo), 4 korekty (najwyżej 1 na spóźniony start).
