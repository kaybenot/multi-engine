# Gry jedno- i wieloosobowe

Multi Engine ma architekturę klient–serwer: serwer jest autorytatywny i liczy logikę gry, klient pokazuje świat i zbiera wejście gracza. Tak samo działa gra jednoosobowa. Jej klient uruchamia serwer we własnym procesie (**serwer lokalny**) i łączy się z nim przez sieć w pamięci, bez opóźnień i bez utraty pakietów. Kod gry jest ten sam: `Scripts/Shared`, `Scripts/Server`, `Scripts/Client`, bez gałęzi `if (singleplayer)` w gameplayu.

## Jak działa serwer lokalny

| | Gra wieloosobowa | Gra jednoosobowa |
|---|---|---|
| Gdzie działa logika | serwer dedykowany (`<Gra>Server`) | serwer lokalny w procesie klienta (ten sam kod) |
| Połączenie | UDP (ENet) | sieć w pamięci |
| Tick serwera | Network → Tick rate (domyślnie 20 Hz) | Network → Gra lokalna (domyślnie 60 Hz) |
| Interpolacja | Network → Interpolation delay (ok. 100 ms) | 1,5 ticka (ok. 25 ms) |
| Budżet snapshotu | ok. 1200 bajtów na tick | bez limitu |
| Predykcja własnej postaci | tak | tak (ten sam kod, koszt pomijalny) |
| Konto gracza | pakiet `me.auth` | bez `me.auth`: stałe konto `local` |

Serwer lokalny to ten sam `ServerHost`, który uruchamia serwer dedykowany: mapy, instancje, pakiety, replikacja, interest management i uśpione komórki działają tak samo, w pamięci są po prostu szybsze. Klient tickuje serwer na swoim wątku, przed własną klatką, więc kolejność jest stała, a debugowanie proste. Tryb gry w edytorze (F5) robi to samo od zawsze: serwer i klienci w jednym procesie.

## Typ gry

**Ustawienia projektu → Player → Typ gry**:

| Typ | Build | Start klienta |
|---|---|---|
| **Wieloosobowa** (`multiplayer`, domyślnie) | serwer dedykowany + klient; `Game.Server.dll` nie trafia do graczy | łączy się z serwerem |
| **Jednoosobowa** (`singleplayer`) | sam klient z serwerem lokalnym | gra lokalna na mapie domyślnej |
| **Obie** (`both`) | klient z serwerem lokalnym + serwer dedykowany | jak wieloosobowa (albo menu gry) |

**Tryb startu**: `auto` robi to, co w tabeli, `menu` zostawia klienta offline i decyduje kod gry (poniżej).

Przy grze jednoosobowej Ustawienia projektu → Network chowają to, co dotyczy sieci między graczami (port, limit graczy, handshake), a tryb gry startuje z jednym klientem, bez symulowanego lagu i z ustawieniami gry lokalnej, tak jak gra po zbudowaniu. Klienci i symulowana sieć są wtedy w sekcji **Zaawansowane** okna Play settings.

## Sesja: kod gry decyduje, gdzie gra

[Session](api:Session) to API klienta:

```csharp
public sealed class MainMenuSystem : ClientSystem
{
    public override void OnTick(float dt)
    {
        if (Session.Mode != SessionMode.None) return;               // już w grze
        if (Input.WasPressed(Key.N)) Session.StartLocal(new LocalGame { Map = "Village", Save = "slot1" });
        if (Input.WasPressed(Key.C) && SaveGames.Latest is { } slot) Session.StartLocal(new LocalGame { Save = slot });
        if (Input.WasPressed(Key.J) && Session.CanConnect) Session.Connect("play.example.com");
    }

    [Handler]
    void OnSession(in SessionChanged e) => Log.Info($"teraz {e.Mode}, wcześniej {e.Previous}");
}
```

- `Session.Mode`: `None` (klient offline, np. menu), `Local` (gra lokalna), `Remote` (serwer w sieci). `Session.IsLocal`, `CanStartLocal`, `CanConnect`.
- `StartLocal(new LocalGame { Map, Save })`: uruchamia serwer lokalny. `Map` to mapa startowa (puste: domyślna), `Save` to slot tej gry (niżej).
- `Connect("host:port")`: łączy z serwerem (gra wieloosobowa albo obie).
- `Leave()`: kończy grę. Gra lokalna najpierw zapisuje się w swoim slocie, potem serwer się zatrzymuje. Klient zaczyna od nowa offline: jego systemy startują ponownie (`OnStart`), a `Mode` jest `None`, czyli kod gry pokazuje menu.
- `Quit()`: zamyka klienta gry (pozycja „Wyjdź” w menu) po tej klatce. Tryb gry w edytorze działa dalej i tylko odnotowuje to w konsoli.
- Do nakładki diagnostycznej: `Net.RoundTripMs` (czas w obie strony do serwera, mierzony na komendach własnej postaci), `Simulation.AwakeCells` i `Simulation.TickMs` (serwer: instancja mapy), `GraphicsSettings.LastFrame` (czas GPU, liczba wywołań rysowania i trójkątów ostatniej klatki).
- Prośby wykonują się między klatkami, nigdy w trakcie kodu gry. Wejście z menu do gry zachowuje klienta i jego systemy, a [SessionChanged](api:SessionChanged) mówi im o zmianie.

Po stronie serwera [Net.IsLocal](api:ServerNet.IsLocal) mówi, że serwer działa w kliencie (gra lokalna), np. żeby pozwolić tylko tam na pauzę, kody albo zapis gry.

**W trybie gry edytora** sesja odgrywa zbudowaną grę: przy trybie startu `auto` klienci testowi od razu są w grze (`Local` przy grze jednoosobowej, `Remote` przy pozostałych), przy `menu` zostają offline. `Connect` łączy klienta testowego z serwerem trybu gry (adres jest pomijany), a `Leave` uruchamia tego klienta od nowa offline, przy czym serwer trybu gry działa dalej (tryb gry kończy Stop). `Net.IsLocal` serwera trybu gry: `true` przy grze jednoosobowej, `false` przy wieloosobowej (serwer trybu gry zastępuje dedykowany), przy obu zależnie od ostatniej prośby klienta.

## Kooperacja z hostem

Gracz może otworzyć swoją grę lokalną dla znajomych: serwer lokalny dostaje wtedy drugi transport (ENet, UDP) obok sieci w pamięci. Znajomi dołączają przez `Session.Connect("adres:port")` jak do każdego serwera, a kod gry się nie zmienia.

```csharp
// klient hosta, w grze lokalnej
if (Input.WasPressed(Key.O) && Session.IsLocal)
    if (Session.IsOpenToNetwork) Session.CloseToNetwork(); else Session.OpenToNetwork();
```

- [Session.OpenToNetwork](api:Session.OpenToNetwork)`(port)`: działa tylko w grze lokalnej (`Session.IsLocal`) i przy typie gry `both`, bo znajomi potrzebują `Session.Connect`. Port `0` to port z Ustawień projektu → Network. Zwraca `false` (z ostrzeżeniem w logu), gdy port jest zajęty.
- `Session.CloseToNetwork()` rozłącza znajomych, a gra hosta trwa dalej. Wyjście hosta z gry (`Leave`, zamknięcie) też ich rozłącza.
- Bez pakietu me.auth host ma konto `local`, a znajomi konta gości `guest-<n>` (nowe przy każdym połączeniu). Z me.auth decyduje jak zwykle autoryzacja.
- Gracze w pamięci nie mają limitu snapshotów, a znajomi dostają limit `snapshotBudgetBytes` z sekcji Network. Tick serwera zostaje lokalny (domyślnie 60 Hz), a klienci znajomych interpolują jak w sieci.
- `Net.IsLocal` zostaje `true`, więc pauza na prośbę dowolnego gracza jest przyjmowana (chyba że zdecyduje inaczej `GlobalSystem.OnPauseRequested`). Kody i inne rzeczy dozwolone „tylko lokalnie” są wtedy dostępne także dla znajomych.
- Port musi być osiągalny dla znajomych (sieć lokalna, przekierowanie portu albo VPN). Silnik nie przebija NAT.
- W trybie gry edytora `OpenToNetwork` zwraca `false`: klienci testowi i tak dołączają do serwera trybu gry.

## Pauza i skala czasu

```csharp
// klient: pauza z menu
if (Input.WasPressed(Key.P)) Session.RequestPause(!Net.ServerPaused);

// serwer: zwolnione tempo
Simulation.TimeScale = 0.25f;
```

- [Simulation.Paused](api:Simulation.Paused): serwer nie tickuje. Systemy serwera i globalne, fizyka i animacje stoją, a `Net.Tick` się nie zmienia. Handlery wiadomości działają dalej, a to, co wysyłają, dociera do klientów. Kod po `await` też idzie dalej, więc zapis gry działa w pauzie.
- Klienci dalej rysują i wykonują swój kod (menu pauzy). Ich interpolacja i predykcja własnej postaci zatrzymują się razem z serwerem: [ClientNet.ServerPaused](api:ClientNet.ServerPaused).
- `Session.RequestPause(bool)`: w grze lokalnej serwer się zgadza. Na serwerze dedykowanym decyduje [GlobalSystem.OnPauseRequested](api:GlobalSystem.OnPauseRequested), a bez odpowiedzi odmawia, bo inni gracze grają dalej.
- [Simulation.TimeScale](api:Simulation.TimeScale): skaluje `dt` systemów serwera, systemów pakietów (animacje) i fizyki. Częstotliwość ticków się nie zmienia, więc klienci interpolują jak zwykle. Postacie graczy zachowują swoją prędkość, bo ich ruch jest przewidywany w kliencie.

## Zapis gry w slotach

[SaveGames](api:SaveGames) zapisuje cały stan serwera w jednym pliku na slot: wszystkie instancje map (encje z ich id i komponentami), świat globalny, to, która encja jest postacią którego gracza i kto czym włada, oraz czas symulacji.

```csharp
// serwer: wiadomość z menu pauzy
[Handler]
async void OnSave(Player from, SaveRequest msg)
{
    if (!Net.IsLocal) return;                       // na wspólnym serwerze nie
    bool ok = await SaveGames.SaveAsync((string)msg.Slot, new SaveOptions { Title = CurrentWorld.Instance.Map });
    Net.Send(from, new SaveResult(ok));
}

// serwer: nie spawnuj drugi raz tego, co jest w zapisie
public override void OnStart()
{
    if (!SaveGames.Loaded) SpawnStartingEnemies();
}

// klient: menu wczytywania
foreach (var save in SaveGames.List()) Log.Info($"{save.Slot}: {save.Title}, {save.Date:g}, {save.Map}");
```

- **Slot gry lokalnej.** `LocalGame.Save` to slot tej gry: jeśli jest w nim zapis, gra go kontynuuje, a jeśli nie, zaczyna nową, którą zapisze tam przy wyjściu (`Leave`, inna gra, zamknięcie okna). Nowa gra w zajętym slocie: najpierw `SaveGames.Delete(slot)`.
- **Gracz po wczytaniu** wraca do swojej encji. Serwer wywołuje [OnPlayerArrived](api:ServerSystem.OnPlayerArrived) z tą encją zamiast `OnPlayerConnected`. Gracze są rozpoznawani po koncie (w grze lokalnej bez `me.auth` to zawsze `local`).
- **Czego nie zapisywać**: atrybut [Transient](api:TransientAttribute) na komponencie albo polu (stan chwilowy, cache). Po wczytaniu komponentu nie ma, a pole ma wartość domyślną. Sceny i prefaby zapisują wszystko, bo to dane z edytora, nie stan gry.
- **`LoadAsync(slot)`** w trakcie gry (np. z `GlobalSystem`) zastępuje grę zapisaną: instancje się zamykają (ich kod po `await` już się nie wykona), startują zapisane, a gracze wracają na swoje miejsca.
- **Pliki**: `Saves/<slot>.mesave` obok Prefs gracza (folder użytkownika, np. `%APPDATA%\Firma\Gra\Saves`), w `Saved/Saves` gry przenośnej i serwera dedykowanego, w `Saved/SaveGames` projektu w edytorze ([SaveGames.Folder](api:SaveGames.Folder)). Zapis jest atomowy, a poprzednia wersja zostaje jako `.bak`: uszkodzony plik wczytuje kopię.
- **Inna wersja gry**: nagłówek ma hash schematu komponentów. Przy różnicy komponenty i pola są dopasowywane po nazwach (jak w scenach), nieznane są pomijane, brakujące dostają wartości domyślne, a log pokazuje ostrzeżenia ([SaveGameInfo.SameVersion](api:SaveGameInfo)).

## SaveGames czy baza danych

| Potrzebujesz | Użyj |
|---|---|
| zapisać i wczytać jedną rozgrywkę, kiedy gracz chce (sloty, „Kontynuuj”) | **SaveGames** |
| danych, które żyją na serwerze niezależnie od rozgrywek i graczy: konta, postęp w grze online, rankingi, ekwipunek MMO | **baza danych** ([Zapis danych](data.md), pakiet [Database](package:me.database)) |
| ustawień gracza: głośność, klawisze | **Prefs** |

Gra jednoosobowa może używać obu: slotów do stanu świata, bazy SQLite w folderze użytkownika do statystyk albo osiągnięć.

## Build

**Plik → Ustawienia buildu** pokazuje, co powstanie:

- **jednoosobowa**: sam folder klienta `Builds/<Platforma>/<Gra>/` z `Game.Server.dll`, serwerowymi częściami pakietów (i sterownikami bazy, jeśli `me.database` jest włączona). Folderu serwera nie ma, a **Zbuduj i uruchom** uruchamia tylko klienta.
- **obie**: taki sam klient + `<Gra>Server` jak dotąd.
- **wieloosobowa**: bez zmian, `Game.Server.dll` nie trafia do klienta.

Przy grze jednoosobowej i obu okno buildu ostrzega, że kod serwera trafia do graczy. Każdy może go przeczytać, więc sekretów (kluczy API, haseł) nie trzyma się w kodzie, tylko w konfiguracji serwera dedykowanego.

## Czego nie zmieniać w kodzie gry

- **Podział `Scripts/Shared | Server | Client` zostaje**, także w grze jednoosobowej. Gra może później dostać kooperację bez przepisywania, a reguły silnika (analizator, AGENTS.md) są jedne.
- **Logika na serwerze, prezentacja na kliencie, stan w komponentach.** To, co psuje grę dopiero w sieci, warto omijać od początku: stan potrzebny logice trzymany w systemie klienta, założenie, że klient widzi każdą encję (widzi tylko te w zasięgu), decyzje (trafienie, podniesienie przedmiotu) podejmowane na kliencie.
- **Sprawdzanie wiadomości od klienta zostaje.** Nic nie kosztuje, a gra jest gotowa na kooperację.
- **`[Sync]` i `OwnerOnly` dalej decydują**, co widzi klient. W grze jednoosobowej nie chodzi o bezpieczeństwo, tylko o to, żeby kod działał tak samo w obu trybach.

Samouczek krok po kroku: [6. Gra jednoosobowa](singleplayer.md). Przykład do zaimportowania: pakiet [Netcode](package:me.netcode) → **Main Menu**.
