# Gry jednoosobowe na silniku sieciowym: ocena i plan

Status: **wdrożone** (etapy 1–6 z sekcji 5; etap 7, kooperacja z hostem: pierwsza wersja, sekcja 8 (in English)). Dotyczy: `me.netcode`, `runtime/client`, `me.scripting.dotnet`, edytora (tryb gry, build, nowy projekt), szablonów i dokumentacji. Odstępstwa od tego projektu: sekcja 7.

## 1. Werdykt

**Rdzeń zostaje sieciowy i nie trzeba go przebudowywać.** Gra jednoosobowa to klient, który w tym samym procesie uruchamia własny serwer (*serwer lokalny*) i łączy się z nim siecią w pamięci, bez opóźnień i bez utraty pakietów. Kod gry jest ten sam: `Scripts/Shared`, `Scripts/Server`, `Scripts/Client`, bez gałęzi `if (singleplayer)` w gameplayu.

Silnik ma już prawie wszystkie części: edytor robi dokładnie to samo po naciśnięciu F5 (`PlaySession`: serwer i klienci w jednym procesie, `LoopbackNetwork`). Brakuje tego, co pozwala taką grę **wydać i w nią grać**: serwera lokalnego w `GameClient`, wyboru typu gry, menu startowego (gra lokalna albo połączenie), pauzy, zapisu stanu gry do slotów i buildu bez serwera dedykowanego.

## 2. Stan obecny

| Obszar | Jak jest | Co to znaczy dla gry jednoosobowej |
|---|---|---|
| `PlaySession` (me.netcode) | serwer + N klientów w jednym procesie, `LoopbackNetwork` z symulowanym lagiem | gotowy mechanizm serwera lokalnego, tylko zamknięty w edytorze |
| `ClientHost`, faza `Offline` | kod klienta działa przed połączeniem (ekran logowania me.auth) | naturalne miejsce na menu główne („Nowa gra / Wczytaj / Dołącz”) |
| Konteksty pakietów | `kContextServer` / `kContextClient`; edytor ładuje oba | klient z serwerem lokalnym może załadować oba tak samo |
| `GameClient` (`runtime/client/main.cpp`) | zawsze `connectEnet(host, port)`, sam łączy się przy starcie i ponawia co 3 s | nie da się uruchomić gry bez osobnego serwera |
| Build gry | zawsze `GameServer` + `GameClient`; `Game.Server.dll` nie trafia do graczy | gra jednoosobowa wymagałaby od gracza uruchamiania serwera |
| Czas | serwer tickuje stale; brak pauzy i skali czasu w API C# | brak pauzy w menu |
| Zapis | `me.database` (klucz → obiekt), `Prefs`; w C++ `saveWorld(world, withIds)` | brak zapisu całego stanu gry do slotu (savegame) |
| Opóźnienia | tick 20 Hz, interpolacja 100 ms; własna postać jest przewidywana | NPC, pociski, drzwi pojawiają się ok. 100–150 ms po decyzji serwera: w grze jednoosobowej czuć to jako „ociężałość” |

## 3. Rozważone podejścia

| | A. Serwer lokalny (zalecane) | B. Jeden wspólny świat | C. Gra tylko po stronie klienta |
|---|---|---|---|
| Na czym polega | klient uruchamia `ServerHost` w swoim procesie, łączność w pamięci | systemy serwera i klienta działają na jednym `World`, bez replikacji | cała logika w `ClientSystem`, klient zostaje w fazie `Offline` |
| Kod gry | bez zmian | bez zmian w teorii, w praktyce inne zachowanie | inny model programowania |
| Kooperacja później | prawie za darmo (serwer lokalny dostaje drugi transport, ENet) | trzeba wrócić do A | przepisanie |
| Zgodność z regułami silnika | pełna (`ServerOnly` / `ClientOnly`, `[Sync]`, `OnEntitySpawned`, interpolacja, predykcja) | łamie je: klient widzi komponenty serwera, encje `ClientOnly` i `Static` są dwa razy, zdarzenia replikacji nie mają sensu | brak fizyki autorytatywnej, map, bazy po stronie serwera |
| Koszt w działaniu | dwa światy (dane komponentów; siatki i tekstury są tylko w kliencie), serializacja przy jednym graczu jest pomijalna | najmniejszy | najmniejszy |
| Ryzyko | małe: ta ścieżka działa codziennie w trybie gry edytora i w testach | duże: błędy, które są tylko w trybie jednoosobowym albo tylko w sieciowym | gry, które później chcą trybu sieciowego, nie mają drogi |
| Praca w silniku | średnia | bardzo duża (ClientHost, ServerHost, API C#, analizator, testy) | mała, ale bez wsparcia dla reszty funkcji |

**Wybór: A.** Jedna ścieżka kodu jest ważniejsza niż oszczędność pamięci na drugim świecie. Ten sam kod jest testowany w trybie gry, w testach sieci i w grze jednoosobowej, a asystent AI i człowiek piszą jeden styl.

## 4. Projekt

### 4.1 Typ gry (Ustawienia projektu → Player)

```json
// ProjectSettings/Player.json
"gameType": "multiplayer" | "singleplayer" | "both"
```

| Typ | Build | Start klienta | Uwagi |
|---|---|---|---|
| `multiplayer` | serwer dedykowany + klient | łączy się sam (jak dziś) albo menu gry | `Game.Server.dll` nie trafia do graczy |
| `singleplayer` | sam klient z serwerem lokalnym | gra lokalna od razu albo menu gry | w kliencie jest `Game.Server.dll` |
| `both` | klient z serwerem lokalnym + serwer dedykowany | menu gry | jak wyżej; sekretów nie trzyma się w kodzie serwera, tylko w konfiguracji serwera dedykowanego |

Drugie ustawienie, `startMode`: `auto` (multiplayer: połącz z adresem z konfiguracji, singleplayer: uruchom grę lokalną z mapą startową) albo `menu` (klient zostaje w fazie `Offline`, a kod gry wybiera, co dalej).

### 4.2 Serwer lokalny (`LocalServer`, me.netcode)

- Wydzielić z `PlaySession` część „serwer + mapy + `LoopbackNetwork`” do klasy `LocalServer`. `PlaySession` używa jej dalej (tryb gry edytora = serwer lokalny + N klientów testowych), więc jest jedna implementacja.
- `GameClient` przy `gameType != multiplayer` ładuje pakiety z kontekstem `server | client` i `Game.Server.dll` (jak edytor).
- Pierwsza wersja: serwer tickuje na wątku klienta, przed aktualizacją klienta (jak `PlaySession::update`), co daje deterministyczną kolejność i proste debugowanie. Później opcjonalnie osobny wątek.
- Gracz lokalny ma stałe konto `local` (bez me.auth), więc po wczytaniu zapisu postać wraca do niego.
- Etap późniejszy: „Otwórz grę dla znajomych”: `LocalServer` dodaje transport ENet obok pętli w pamięci (kooperacja z hostem).

### 4.3 Sesja: kod gry decyduje, gdzie gra (API C#, klient)

```csharp
// Scripts/Client/MainMenuSystem.cs (projekt API, jeszcze nie istnieje)
public sealed class MainMenuSystem : ClientSystem
{
    void OnNewGame()  => Session.StartLocal(new LocalGame { Map = MapNames.Village, Save = "slot1" });
    void OnContinue() => Session.StartLocal(new LocalGame { Save = SaveGames.Latest });
    void OnJoin(string address) => Session.Connect(address);   // tylko multiplayer / both
    void OnQuitToMenu() => Session.Leave();                    // gra lokalna: zapis i zatrzymanie serwera
}
```

- `Session.Mode`: `None` (menu), `Local`, `Remote`; `Session.IsLocal`.
- Po stronie serwera: `Net.IsLocal` w `ServerNet` / `GlobalNet` (np. pauza dozwolona tylko lokalnie, brak limitów anty-spam).
- Tryb gry edytora odgrywa zbudowaną grę (dopisane przy wdrożeniu): przy `startMode = auto` klienci testowi od razu są w grze jako `Local` (singleplayer) albo `Remote` (multiplayer, both: zbudowany klient by się połączył), przy `menu` zostają offline. `Net.IsLocal` serwera trybu gry: singleplayer `true`, multiplayer `false` (serwer trybu gry zastępuje dedykowany), both: według ostatniej prośby klienta. Gdyby tryb gry zawsze zwracał `Local`, gra wieloosobowa testowana w edytorze szłaby inną ścieżką kodu niż po zbudowaniu (np. przycisk zapisu dostępny tylko lokalnie). `Connect` w trybie gry łączy z serwerem trybu gry (adres jest pomijany), `Leave` uruchamia tego klienta testowego od nowa offline, serwer działa dalej.

### 4.4 Czas: pauza i skala

- `Simulation.Paused` i `Simulation.TimeScale` (serwer). Pauza = serwer nie tickuje (zdarzenia gry stoją, fizyka stoi), klient dalej rysuje i obsługuje UI.
- Klient pyta przez `ServerRpc` (`Session.RequestPause(true)`), serwer decyduje: lokalnie zawsze tak, w multiplayerze według kodu gry (np. tylko admin).
- `ClientNet.ServerPaused` dla UI; interpolacja zatrzymuje się razem z serwerem.

### 4.5 Zapis gry (sloty)

- `SaveGames.SaveAsync(slot)`, `LoadAsync(slot)`, `List()`, `Delete(slot)` (serwer). Zapisuje wszystkie instancje map, świat globalny, przypisanie graczy do encji i czas symulacji. Podstawa: `saveWorld(world, withIds = true)` + nagłówek (wersja schematu, data, mapa, miniatura z klienta).
- `[Transient]` na komponencie albo polu: nie zapisuj (stan chwilowy, cache).
- Pliki w folderze użytkownika, obok Prefs: `%APPDATA%\Firma\Gra\Saves\<slot>.mesave`, zapis atomowy z kopią `.bak` (jak Prefs).
- Wersjonowanie: hash schematu komponentów w nagłówku; przy różnicy wczytuje po nazwach pól (jak sceny), nieznane pola pomija z ostrzeżeniem.
- `me.database` nadal działa (np. SQLite w folderze użytkownika); dokumentacja wyjaśnia, kiedy zapis slotów, a kiedy baza (postęp konta, rankingi).
- Dopisane przy wdrożeniu: `LocalGame.Save` to slot tej gry: jeśli jest w nim zapis, gra go kontynuuje, jeśli nie, zaczyna nową i zapisuje ją tam przy wyjściu (`Session.Leave`, inna gra, zamknięcie klienta). Wczytany gracz wraca do swojej encji przez `OnPlayerArrived` (zamiast `OnPlayerConnected`), a `SaveGames.Loaded` mówi instancji, że jej świat pochodzi z zapisu (nie spawnuj startowych obiektów drugi raz). Plik: pierwsza linia nagłówek JSON (lista slotów czyta tylko ją), druga stan. `[Transient]` jest odczytywany przy rejestracji komponentów (refleksja), generator nie musiał się zmieniać. Pauza nie blokuje `await`: wstrzymany serwer daje światom klatkę „idle” na kontynuacje.

### 4.6 Opóźnienia w trybie lokalnym

Osobne ustawienia dla serwera lokalnego (Ustawienia projektu → Network → *Local*), bo w pamięci nie ma pasma ani lagu:

| Ustawienie | Sieć | Lokalnie (domyślnie) |
|---|---|---|
| tickRate | 20 | 60 |
| interpolationDelay | 0,1 s | 1,5 ticka (ok. 25 ms) |
| snapshotBudgetBytes | 1200 | bez limitu |
| predykcja własnej postaci | tak | tak (koszt pomijalny, ten sam kod co w sieci) |

Etap późniejszy, jeśli będzie potrzebny w grach akcji: serwer lokalny wykonuje tick od razu po komendach gracza w tej samej klatce, a klient rysuje najnowszy stan bez bufora interpolacji.

### 4.7 Build gry

- `singleplayer`: tylko folder klienta (`Builds/Windows/<Gra>/`) z `Game.Server.dll`, serwerowymi bibliotekami pakietów i mapami w wersji serwerowej.
- `both`: klient jak wyżej + `<Gra>Server` jak dziś.
- Ustawienia buildu pokazują, co trafi do graczy (ostrzeżenie: „kod serwera jest w kliencie”).

### 4.8 Edytor i szablony

- Nowy projekt: wybór typu gry. `AGENTS.md` w dwóch wariantach (pierwsze zdanie i zasady zapisu).
- Tryb gry przy `singleplayer`: domyślnie 1 klient, bez symulowanego lagu, panel Sieć w sekcji „zaawansowane”.
- Ustawienia projektu → Network ukrywają przy `singleplayer` to, co nie ma znaczenia (port, maxClients, timeouty handshake).
- Narzędzie MCP `play_run` dostaje informację o typie gry, a `project_info` ją zwraca.

### 4.9 Czego nie zmieniać

- Podziału `Scripts/Shared | Server | Client`. Zostaje także w grach jednoosobowych: gra może później dostać kooperację bez przepisywania, a reguły silnika (analizator, AGENTS.md) są jedne.
- Replikacji, AOI, uśpionych komórek, predykcji. Działają tak samo, w pamięci są po prostu szybsze.

## 5. Etapy

1. `LocalServer` wydzielony z `PlaySession`; `GameClient` z serwerem lokalnym; `gameType` i `startMode`; build `singleplayer`. Test: gra jednoosobowa startuje bez `GameServer`, test `local server` w `engine_tests`.
2. API `Session` (StartLocal / Connect / Leave / Mode), `Net.IsLocal`, sample „Main Menu”.
3. Pauza i skala czasu.
4. Zapis gry w slotach + `[Transient]` + sample.
5. Edytor: nowy projekt, tryb gry, ustawienia, szablony `AGENTS.md`.
6. Dokumentacja: strona podręcznika „Gry jedno- i wieloosobowe” i tutorial (kod tutorialu kompilowany w `build.bat test`, jak pozostałe).
7. Później: kooperacja z hostem (serwer lokalny + ENet).

## 6. Szkic tutorialu: gra jednoosobowa a wieloosobowa

Zasada: **pisz grę jednoosobową tak samo jak wieloosobową dla jednego gracza.** Logika na serwerze, prezentacja na kliencie, dane w komponentach. Różnice są w kilku miejscach:

| Temat | Gra wieloosobowa | Gra jednoosobowa |
|---|---|---|
| Gdzie działa logika | serwer dedykowany | serwer lokalny w procesie gry (ten sam kod) |
| Start | `Session.Connect` albo automatyczne połączenie | `Session.StartLocal` albo automatyczny start |
| Sprawdzanie wiadomości od klienta | obowiązkowe (oszustwa) | zostaw: nic nie kosztuje, a gra jest gotowa na kooperację |
| `[Sync]`, `OwnerOnly` | oszczędzają pasmo i chronią dane | dalej decydują, co widzi klient; bezpieczeństwo nie gra roli |
| Zapis | `me.database` (konta, postęp na serwerze) | sloty `SaveGames`; baza tylko, gdy potrzebna |
| Pauza | zwykle brak, świat żyje dalej | `Simulation.Paused` z menu |
| Konta | `me.auth` | niepotrzebne |
| Tick i opóźnienie | 20–30 Hz, interpolacja ok. 100 ms | 60 Hz, ok. 25 ms |
| Build | serwer + klient | sam klient |

Typowe błędy, które psują grę dopiero w trybie sieciowym (warto ich unikać także w grze jednoosobowej):

- stan potrzebny logice trzymany w systemie klienta zamiast w komponencie na serwerze;
- klient zakłada, że widzi każdą encję (w sieci widzi tylko te w zasięgu AOI);
- decyzje (trafienie, zebranie przedmiotu) podejmowane na kliencie zamiast na serwerze.

## 7. Wdrożenie: odstępstwa i dopowiedzenia

Opis dla użytkownika: podręcznik [Gry jedno- i wieloosobowe](../manual/pl/09-single-and-multiplayer.md) i tutorial [6. Gra jednoosobowa](../tutorials/pl/07-singleplayer.md).

- **`GameSession` (me.netcode).** Sesja klienta gry (jeden `ClientHost` i, w grze lokalnej, `LocalServer`) jest klasą silnika, a nie kodem `runtime/client/main.cpp`. Dzięki temu ta sama ścieżka (start lokalny, menu, wyjście, zapis przy wyjściu) jest testowana w `engine_tests` bez okna. Prośby z C# przechodzą przez interfejs `ISessionControl`, który implementują `GameSession` (klient gry) i `PlaySession` (tryb gry).
- **Menu bez nowej fazy klienta.** Klient offline czeka na cel dzięki bramce na źródle poświadczeń (`gatedCredentials`), więc menu działa z `me.auth` i bez niego. `Leave` daje nowego klienta (świat i systemy od nowa), bo `ClientHost` nie wraca z fazy `Closed`. Wejście z menu do gry zachowuje klienta.
- **Tryb gry edytora odgrywa build** (4.3): `Session.Mode` jest `Local` tylko przy grze jednoosobowej, przy wieloosobowej `Remote`, a `Net.IsLocal` serwera trybu gry wynika z typu gry. Gdyby tryb gry zawsze był „lokalny”, gra wieloosobowa testowana w edytorze szłaby inną ścieżką kodu niż po zbudowaniu.
- **Pauza.** Prośba gracza to wiadomość protokołu (`PauseRequest`, odpowiedź `SimulationState`), a nie `ServerRpc` gry. Działa więc bez kodu gry i także wtedy, gdy serwer stoi. Decyzję w grze wieloosobowej podejmuje `GlobalSystem.OnPauseRequested`. `TimeScale` nie zmienia ruchu postaci graczy (ich ruch jest przewidywany w kliencie w czasie rzeczywistym). Wstrzymany serwer daje światom klatkę „idle”, więc kod po `await` (np. zapis gry) działa w pauzie.
- **Zapis gry** (4.5): `LocalGame.Save` to slot gry (kontynuacja albo nowa gra zapisywana tam przy wyjściu i zamknięciu), wczytany gracz dostaje swoją encję przez `OnPlayerArrived`, a `SaveGames.Loaded` mówi instancji, że świat pochodzi z zapisu. Folder: `Saves/` obok Prefs (folder użytkownika, `Saved/` gry przenośnej i serwera), `Saved/SaveGames` w edytorze. Plik `.mesave` to dwie linie JSON (nagłówek, stan), więc lista slotów czyta tylko nagłówki. `[Transient]` jest czytany przy rejestracji komponentów (refleksja), bez zmian w generatorze. Miniatura to PNG podany przez kod gry (`SaveOptions.Thumbnail`), a silnik sam nie robi zrzutu ekranu.
- **Ustawienia gry lokalnej** (4.6) są w sekcji `Network` (`"local": {...}`), a nie w osobnej sekcji. `snapshotBudgetBytes = 0` oznacza brak limitu.
- **`play_run`** nie dostał osobnej informacji o typie gry: `project_info` zwraca `gameType` i `startMode`, a tryb gry sam dobiera ustawienia (4.8).

## 8. Stage 7: host co-op (first version)

A player opens their local game to friends (`Session.OpenToNetwork(port)`, `CloseToNetwork`, `IsOpenToNetwork`). Friends connect with the usual `Session.Connect`.

- **`JoinedTransport` (me.netcode).** `ServerHost` reads one transport, so from the start `LocalServer` gives it a transport made of two: the in-memory network (always there) and a second transport that can be attached and detached while the game runs (`LocalServer::openToNetwork` / `closeToNetwork`). Connection ids of the second transport have the top bit set (`kRemoteBit`), so they never clash. Detaching gives the server a `Disconnected` event for every network connection, and so does a disconnect by the server (a kick), as with the in-memory network.
- **ENet only in `GameClient`.** `GameSession::Setup::listenRemote` opens the port (`listenEnet` in the game client, port `0` = the Network section's port, at most 64 connections). me.netcode does not depend on me.net.enet; the `engine_tests` case uses a second in-memory network instead.
- **Accounts.** Without me.auth the player in memory has the account `local` (a saved game finds them again) and friends get guest accounts `guest-<client id>`. With me.auth the game's authentication decides, as on a dedicated server.
- **Snapshot budget per connection.** `IInstanceHost::snapshotBudget(client, fallback)`; `LocalServer` sets `ServerHost::setConnectionBudget`: no limit in memory (the local setting), `Network.snapshotBudgetBytes` over the network. The server keeps its local tick rate (60 Hz); the friends' clients interpolate with their own network settings.
- **Game type `both`.** A friend needs `Session.Connect`, which a single-player game does not have, so `OpenToNetwork` refuses in a `singleplayer` game.
- **The editor's play mode** does not open the game (`ISessionControl::openToNetwork` refuses by default): test clients are in one game anyway.
- Main Menu sample: key O opens and closes the game to friends.

### Open questions (guessed in the first version, to decide)

1. **A stable account for a friend.** A guest gets a new account on every connection, so after rejoining (or after loading a saved game) they do not get their character back. Proposal: the friend's client sends a stable id kept in Prefs as a `guest` provider credential.
2. **Game type.** Should a `singleplayer` game allow co-op too (then `Connect` would have to work in a single-player game, or a separate switch in Project Settings > Player is needed)?
3. **`Net.IsLocal` while open** stays `true`: any player's pause request is granted and "local only" cheats are available to friends too. Maybe `Net.IsRemotePlayer(client)` or `Net.IsOpenToNetwork` for server code is needed.
4. **Connection limit** (64) and a 60 Hz tick over the network: no measurements, rough values.
5. **NAT.** No NAT traversal and no relay server; friends need a LAN, port forwarding or a VPN.
6. Unchanged from section 4.6: a separate thread for the local server and a server tick right after the player's commands.
