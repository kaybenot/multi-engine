# 6. Gra jednoosobowa

Gra z monetami z poprzednich części jest sieciowa: serwer dedykowany i klienci. Tu zrobisz z niej grę jednoosobową z menu, pauzą i zapisem w slotach, a na końcu zobaczysz, jak wrócić do gry wieloosobowej. Kodu gry nie przepisujesz: klient sam uruchomi serwer w swoim procesie (**serwer lokalny**), a `Scripts/Server` i `Scripts/Client` działają dalej tak samo.

## Typ gry

**Ustawienia projektu → Player**:

1. **Typ gry**: *Jednoosobowa (serwer lokalny)*.
2. **Tryb startu**: *Menu (decyduje kod gry)*. Przy *Automatyczny* gra od razu startowałaby na mapie domyślnej. Menu zbudujesz za chwilę.

Od razu zmienia się kilka rzeczy:

- tryb gry (F5) startuje z jednym klientem, bez symulowanego lagu i z ustawieniami gry lokalnej: 60 ticków na sekundę, interpolacja 1,5 ticka (Ustawienia projektu → Network → Gra lokalna). Klienci i symulowana sieć są w zwiniętej sekcji **Zaawansowane** okna Play settings;
- Ustawienia projektu → Network chowają port, limit graczy i handshake: między graczami nie ma sieci;
- build składa sam folder klienta, z kodem serwera w środku (okno buildu o tym ostrzega).

## Menu główne

Klient zaczyna offline, a o tym, gdzie się gra, decyduje kod gry przez [Session](api:Session). W `Scripts/Client` utwórz **System klienta C#** `MainMenu`:

```csharp
using MultiEngine;

namespace PierwszaGra;

public sealed class MainMenu : ClientSystem
{
    const string Slot = "gra";   // jeden slot zapisu: „Kontynuuj” i „Nowa gra”

    public override void OnStart()
    {
        // Nowy klient: na starcie i po wyjściu z gry jest offline (menu).
        if (Session.Mode == SessionMode.None) ShowMenu();
    }

    public override void OnTick(float dt)
    {
        if (!Input.HasFocus) return;
        if (Session.Mode == SessionMode.None)
        {
            if (Input.WasPressed(Key.N))
            {
                SaveGames.Delete(Slot);                              // nowa gra zastępuje starą w slocie
                Session.StartLocal(new LocalGame { Save = Slot });
            }
            else if (Input.WasPressed(Key.C) && SaveGames.Exists(Slot))
            {
                Session.StartLocal(new LocalGame { Save = Slot });   // kontynuuj zapisaną
            }
            else if (Input.WasPressed(Key.J) && Session.CanConnect)
            {
                Session.Connect("127.0.0.1");                        // tylko gra wieloosobowa / obie
            }
            return;
        }
        if (Input.WasPressed(Key.P)) Session.RequestPause(!Net.ServerPaused);
        else if (Input.WasPressed(Key.K) && Session.IsLocal) Net.Send(new SaveRequest(Slot));
        else if (Input.WasPressed(Key.Q)) Session.Leave();          // zapis w slocie i powrót do menu
    }

    [Handler]
    void OnSession(in SessionChanged e)
    {
        if (e.Mode == SessionMode.Local) Log.Info("Gra lokalna. P: pauza, K: zapis, Q: zapis i menu");
    }

    [Handler]
    void OnSaved(SaveResult result) => Log.Info(result.Ok ? "Zapisano" : "Nie udało się zapisać");

    void ShowMenu()
    {
        Log.Info("Menu: N nowa gra" + (SaveGames.Exists(Slot) ? ", C kontynuuj" : "") + (Session.CanConnect ? ", J dołącz" : ""));
    }
}
```

Co tu się dzieje:

- **`Session.StartLocal`** uruchamia serwer lokalny z mapą domyślną. `Save` to slot tej gry: jeśli jest w nim zapis, gra go kontynuuje, a jeśli nie, zaczyna nową, którą tam zapisze. Prośba wykonuje się między klatkami, a `SessionChanged` mówi systemom klienta, że gra już trwa. Ten sam klient (i ten system) gra dalej.
- **`Session.Leave`** najpierw zapisuje grę lokalną w jej slocie, potem zatrzymuje serwer. Klient zaczyna od nowa offline: systemy klienta startują ponownie, a `OnStart` znów pokazuje menu.
- **Klawisze zamiast przycisków**: żeby kod był krótki. Prawdziwe menu z przyciskami zrobisz w pakiecie [UI](package:me.ui), wywołując te same metody. Nie używaj F5 (zatrzymuje tryb gry) ani Esc (oddaje mysz edytorowi).

Menu jest w Konsoli. Naciśnij **F5**, kliknij w okno **Gra** i naciśnij **N**: postać staje na punkcie startu, a monety działają jak wcześniej.

## Pauza

`Session.RequestPause(true)` prosi serwer o pauzę. W grze lokalnej serwer się zgadza: systemy serwera, fizyka i animacje stoją, a [Net.ServerPaused](api:ClientNet.ServerPaused) jest `true`. Klient dalej rysuje i wykonuje swój kod, więc menu pauzy działa, a interpolacja i postać gracza zatrzymują się razem z serwerem. Naciśnij **P** w trakcie gry i jeszcze raz, żeby wznowić.

Na serwerze dedykowanym gracz nie może zatrzymać świata innym: prośba jest domyślnie odrzucana, chyba że kod gry pozwoli ([GlobalSystem.OnPauseRequested](api:GlobalSystem.OnPauseRequested)).

## Zapis gry

Stan gry jest na serwerze, więc zapisuje go serwer. Klient prosi wiadomością. W `Scripts/Shared` utwórz **Wiadomość C#** `SaveMessages`:

```csharp
using MultiEngine;

namespace PierwszaGra;

/// <summary>Klient → serwer: „zapisz grę w slocie”.</summary>
[ServerRpc] public partial record SaveRequest(FixedString64 Slot);

/// <summary>Serwer → klient: czy się udało.</summary>
[ClientRpc] public partial record SaveResult(bool Ok);
```

I **System serwera C#** `SaveSystem`:

```csharp
using MultiEngine;

namespace PierwszaGra;

public sealed class SaveSystem : ServerSystem
{
    [Handler]
    async void OnSave(Player from, SaveRequest msg)
    {
        // Tylko w grze lokalnej: na wspólnym serwerze jeden gracz nie zapisuje świata wszystkich.
        bool ok = Net.IsLocal && await SaveGames.SaveAsync((string)msg.Slot, new SaveOptions { Title = "Monety" });
        Net.Send(from, new SaveResult(ok));
    }
}
```

[SaveGames.SaveAsync](api:SaveGames.SaveAsync) zapisuje cały serwer: wszystkie encje mapy z ich id i komponentami (także `Score` gracza i `CoinRecord` z poprzedniej części), świat systemów globalnych, to, która encja jest czyją postacią, oraz czas gry. Plik trafia do folderu użytkownika obok Prefs (w edytorze do `Saved/SaveGames` w projekcie), a poprzednia wersja zostaje jako `.bak`.

Sprawdź: zbierz dwie monety, naciśnij **K**, potem **Q** (wyjście też zapisuje), a w menu **C**. Zebrane monety nie wracają, wynik na postaci jest ten sam, a gracz steruje tą samą postacią. Po wczytaniu serwer nie wywołuje `OnPlayerConnected`, tylko `OnPlayerArrived` z zapisaną postacią, dlatego `PlayerSpawnSystem` z części 3 nie tworzy drugiej.

Dwie rzeczy, o których warto pamiętać przy zapisie:

```csharp
// stan chwilowy (cel, ścieżka, cache) nie trafia do zapisu: po wczytaniu ma wartość domyślną
[Transient] public EntityId Target;

// mapa wczytana z zapisu ma już swoje encje: nie twórz ich drugi raz
public override void OnStart()
{
    if (!SaveGames.Loaded) SpawnBonusCoins();
}
```

Lista zapisów dla menu wczytywania: `SaveGames.List()` (najnowszy pierwszy, z datą, mapą i tytułem), najnowszy slot: `SaveGames.Latest`.

## Gra jednoosobowa a wieloosobowa

Zasada: **pisz grę jednoosobową tak samo jak wieloosobową dla jednego gracza.** Logika na serwerze, prezentacja na kliencie, dane w komponentach. Różnice są w kilku miejscach:

| Temat | Gra wieloosobowa | Gra jednoosobowa |
|---|---|---|
| Gdzie działa logika | serwer dedykowany | serwer lokalny w procesie gry (ten sam kod) |
| Start | `Session.Connect` albo automatyczne połączenie | `Session.StartLocal` albo automatyczny start |
| Sprawdzanie wiadomości od klienta | obowiązkowe (oszustwa) | zostaw: nic nie kosztuje, a gra jest gotowa na kooperację |
| `[Sync]`, `OwnerOnly` | oszczędzają pasmo i chronią dane | dalej decydują, co widzi klient |
| Zapis | baza danych (konta, postęp na serwerze) | sloty `SaveGames`; baza tylko, gdy potrzebna |
| Pauza | zwykle brak, świat żyje dalej | `Session.RequestPause` z menu |
| Konta | pakiet `me.auth` | niepotrzebne (gracz `local`) |
| Tick i opóźnienie | 20–30 Hz, interpolacja ok. 100 ms | 60 Hz, ok. 25 ms |
| Build | serwer + klient | sam klient |

Typowe błędy, które psują grę dopiero w trybie sieciowym (warto ich unikać także w grze jednoosobowej):

- stan potrzebny logice trzymany w systemie klienta zamiast w komponencie na serwerze;
- klient zakłada, że widzi każdą encję (w sieci widzi tylko te w zasięgu);
- decyzje (trafienie, zebranie przedmiotu) podejmowane na kliencie zamiast na serwerze.

## Z powrotem do gry wieloosobowej

Ustaw **Typ gry** na *Wieloosobowa* albo *Obie*. Kod zostaje bez zmian:

- **Wieloosobowa**: build to znowu serwer dedykowany i klient bez kodu serwera. Z trybem startu *Automatyczny* klient sam łączy się z serwerem, a z *Menu* klawisz **J** w `MainMenu` woła `Session.Connect`. `Net.IsLocal` na serwerze jest `false`, więc `SaveSystem` odmawia zapisu, a pauzy nie ma. Trwałe dane zostają w bazie danych z części 5.
- **Obie**: klient ma i serwer lokalny, i połączenie. W menu działa **N**, **C** i **J**: gra lokalna z zapisem albo serwer w sieci.

Tryb gry w edytorze odgrywa zbudowaną grę: przy wieloosobowej serwer trybu gry zastępuje serwer dedykowany (`Net.IsLocal` jest `false`), a przy jednoosobowej jest serwerem lokalnym.

## Co dalej

- [Gry jedno- i wieloosobowe](single-and-multiplayer.md): wszystko o serwerze lokalnym, sesji, pauzie, zapisie i buildzie.
- Pakiet [Netcode](package:me.netcode) ma przykład **Main Menu** do zaimportowania.
- Menu z przyciskami: pakiet [UI](package:me.ui) i jego przykład **Main Menu and HUD**.
- Następna część: [7. Pierwszy NPC chodzący po navmeshu](first-npc.md).
