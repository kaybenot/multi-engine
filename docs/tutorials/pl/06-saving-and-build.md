# 5. Zapis i build

Komponenty żyją tyle, co świat: po zatrzymaniu serwera wszystko znika. Tu zapiszesz w bazie danych, ile monet zebrano na serwerze od początku, a potem zbudujesz grę i uruchomisz ją bez edytora.

## Baza danych bez SQL

Pakiet **Database** (`me.database`, włączony w nowych projektach) daje serwerowi klasę `Db`. Domyślnie to SQLite, czyli jeden plik w projekcie, bez instalowania czegokolwiek. Na produkcji ten sam kod działa z PostgreSQL albo MySQL (Ustawienia projektu → Database).

W `Scripts/Server` utwórz **Komponent C#** `CoinRecord`:

```csharp
using MultiEngine;

namespace PierwszaGra;

/// <summary>Ile monet zebrano na tym serwerze od początku (tylko serwer).</summary>
[Component]
public partial struct CoinRecord : IComponent
{
    public int Total;
    public bool Loaded;   // wczytany już z bazy
}
```

I rozbuduj `CoinStatsSystem` z poprzedniej części:

```csharp
using MultiEngine;

namespace PierwszaGra;

public sealed class CoinStatsSystem : ServerSystem
{
    public override async void OnStart()
    {
        if (World.Query<CoinRecord>().Length > 0) return;   // już jest (np. po przeładowaniu kodu)
        var holder = World.Create();
        World.Add(holder, new CoinRecord());

        int saved = await Db.GetAsync("coins.total", 0);   // kod po await wraca na wątek serwera
        OnLoaded(holder, saved);
    }

    void OnLoaded(EntityId holder, int saved)
    {
        ref var record = ref World.Get<CoinRecord>(holder);
        record.Total += saved;   // += : monety zebrane w trakcie wczytywania się nie gubią
        record.Loaded = true;
        Db.Set("coins.total", record.Total);
    }

    [Handler]
    void OnCoinCollected(in CoinCollected e)
    {
        var owner = World.OwnerOf(e.Character);
        Log.Info($"{owner} zebrał monetę, razem: {World.Get<Score>(e.Character).Coins}");

        foreach (var holder in World.Query<CoinRecord>())
        {
            ref var record = ref World.Get<CoinRecord>(holder);
            record.Total += e.Value;
            if (record.Loaded) Db.Set("coins.total", record.Total);
            Log.Info($"Na tym serwerze zebrano już {record.Total} monet");
        }
    }
}
```

Dlaczego tak:

- **Stan w komponencie.** Licznik leży w komponencie na encji, a nie w polu systemu, więc przetrwa przeładowanie kodu. Komponent bez `[Sync]` nigdy nie opuszcza serwera.
- **`await` w systemie.** `Db.GetAsync` czyta bazę w tle, a kod po `await` wykonuje się na początku następnego ticka, na wątku serwera, więc może normalnie używać `World`. Jeśli gra się w międzyczasie zatrzyma, reszta metody się nie wykona.
- **`Db.Set` nie blokuje.** Zapis trafia do kolejki i jest wykonywany w tle, paczkami. Tick serwera nigdy nie czeka na bazę.
- **`ref` i `async`.** C# nie pozwala trzymać `ref` (np. z `World.Get`) w metodzie `async`, więc to, co dzieje się po wczytaniu, jest w osobnej, zwykłej metodzie `OnLoaded`.

Zagraj, zbierz kilka monet, zatrzymaj grę i uruchom ją jeszcze raz: licznik idzie dalej. **Okno → Baza danych** (Ctrl+9) pokazuje tabele i wartości, także `coins.total`, i pozwala je edytować. Plik bazy trybu gry to `Saved/Database/editor.db` w projekcie. Usunięcie folderu `Saved` to start od zera.

### Dane graczy

Do danych konkretnego gracza (postać, ekwipunek) służą rekordy: zwykłe klasy C# z kluczem, bez pisania tabel i zapytań.

```csharp
[Persistent("players")]
public sealed class PlayerSave
{
    [Key] public string Account = "";
    public int Coins;
}

var save = await Db.LoadOrCreateAsync<PlayerSave>(accountId);
save.Coins += 1;
Db.Save(save);
```

Kluczem powinno być konto gracza, a to daje pakiet **Accounts and Sign-in** (`me.auth`: Steam, własne konta, OpenID). Szczegóły: [Zapis danych](data.md) i strona pakietu [Database](package:me.database).

Po stronie klienta zamiast bazy jest `Prefs`: lokalne ustawienia gracza (głośność, klawisze, ostatni serwer), np. `Prefs.Set("volume", 0.5f)` w dowolnym systemie klienta.

## Build gry

1. **Plik → Ustawienia buildu** (Ctrl+Shift+B): platforma **Windows**. Nazwę gry i okna ustawisz w Ustawieniach projektu → Player.
2. **Zbuduj i uruchom** (Ctrl+B albo F7). Edytor kompiluje skrypty, składa dwa foldery i uruchamia serwer oraz tylu klientów, ilu jest w Ustawieniach gry, każdego w osobnym oknie, przez prawdziwy UDP.

```
Builds/Windows/PierwszaGraServer/   serwer dedykowany: bez okna, z kodem Scripts/Server
Builds/Windows/PierwszaGra/         klient dla graczy: bez kodu serwera
```

Kod z `Scripts/Server` trafia tylko do folderu serwera, więc gracz, który dostanie folder klienta, nie ma logiki gry ani dostępu do bazy. Ręcznie uruchamia się je tak:

```
PierwszaGraServer.exe --port 7777
PierwszaGra.exe --connect 127.0.0.1:7777
```

Bez linii poleceń to samo mówią dwa małe pliki, które gracze i administratorzy serwera mogą zmienić w edytorze tekstu: `server.json` obok serwera (`{"port": 7777, "bind": "0.0.0.0"}`: port i interfejs sieciowy; `0.0.0.0` to wszystkie) oraz `client.json` obok klienta (`{"server": "127.0.0.1:7777"}`: serwer, do którego dołącza). Build zapisuje je z portem z Ustawień projektu → Sieć i przy kolejnym buildzie zostawia takie, jakie są. Linia poleceń ma pierwszeństwo.

Serwer z builda ma własną bazę (`Saved/game.db` obok serwera), więc jego licznik monet zaczyna od zera. Serwer pod Linuksa zbudujesz z tego samego okna (przez WSL).

## Co dalej

Masz małą, kompletną grę sieciową. Dalej możesz:

- zrobić z niej grę jednoosobową z menu, pauzą i zapisem w slotach: [6. Gra jednoosobowa](singleplayer.md),
- pokazać wynik na ekranie: pakiet [UI](package:me.ui) (HUD z bindingiem do `Score.Coins`, bez kodu),
- dać postaci model i animacje: [Animation](package:me.animation) i import modeli z Mixamo,
- dodać dźwięki zbierania: [Audio](package:me.audio),
- zbudować prawdziwą planszę: [Terrain](package:me.terrain), [Modeler](package:me.modeler) (graybox prosto w edytorze),
- przenosić graczy między mapami i instancjami: [Skrypty C# → Mapy i instancje](scripting.md#mapy-i-instancje),
- przeczytać po kolei [Podręcznik](scripting.md): każdy temat z tych tutoriali opisany dokładniej.
