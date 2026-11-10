# Zapis danych

Komponenty żyją tak długo jak świat: po zatrzymaniu serwera (albo trybu gry) znikają. To, co ma przetrwać, gra zapisuje sama, na jeden z dwóch sposobów:

| Potrzebujesz | Użyj | Gdzie działa |
|---|---|---|
| danych gry, które muszą przetrwać restart serwera: konta, postacie, ekwipunek, gildie, stan świata | **baza danych**: [Db](api:ServerSystem.Db) | serwer |
| lokalnych ustawień: głośność, klawisze, ostatni serwer, „samouczek już widziany” | **Prefs**: [Prefs](api:GameSystem.Prefs) | klient (i serwer) |

Gracz może edytować pliki na swoim komputerze, więc wszystko, co ma znaczenie dla rozgrywki, trzymaj w bazie danych na serwerze, a w Prefs tylko ustawienia.

## Baza danych

Bazy używa się bez pisania SQL. Rekord to zwykła klasa C# z kluczem, a silnik sam tworzy tabele i kolumny i pisze zapytania. Moduł `me.database` (Menedżer pakietów) jest domyślnie włączony. Serwer, który nie używa `Db`, nic za niego nie płaci.

### Rekordy

```csharp
// Scripts/Server/PlayerSave.cs
[Persistent("players")]            // nazwa tabeli (bez atrybutu: nazwa klasy)
public sealed class PlayerSave
{
    [Key] public string Account = "";   // klucz: string, Guid, int albo long (bez [Key]: pole Id)
    [Indexed] public string Name = "";  // szybkie wyszukiwanie po tym polu
    public int Level = 1;
    public Vector3 Position;
    public List<string> Items = new();
    public Stats Stats = new();         // zagnieżdżone klasy, listy, słowniki, enumy: wszystko, co da się zapisać jako JSON
}
```

Rekord trafia do bazy jako JSON. Dzięki temu dodanie albo usunięcie pola **nie wymaga migracji**: stare rekordy dostają nowe pola z wartościami domyślnymi klasy, a pola, których już nie ma, są pomijane. Enumy są zapisywane po nazwie, więc zmiana kolejności wartości niczego nie psuje. Pole oznaczone [JsonIgnore] nie jest zapisywane.

### Zapis, odczyt, usuwanie

```csharp
Db.Save(save);                                          // wstaw albo zastąp rekord o tym kluczu
var save = await Db.LoadAsync<PlayerSave>("kay");       // null, jeśli go nie ma
var save = await Db.LoadOrCreateAsync<PlayerSave>("kay"); // albo nowy z tym kluczem (zapisz go potem przez Save)
bool exists = await Db.ExistsAsync<PlayerSave>("kay");
Db.Delete(save);                                        // albo Db.Delete<PlayerSave>("kay")
```

[Save](api:Database.Save) nigdy nie blokuje ticka: robi kopię rekordu (późniejsze zmiany obiektu nie zmieniają tego, co zostanie zapisane) i od razu wraca. Wątek w tle zapisuje zebrane zmiany paczkami, w jednej transakcji, co *flush interval* (Ustawienia projektu → Database, domyślnie 0,5 s). Kilka zapisów tego samego rekordu w tym czasie to jeden zapis. Odczyt zaraz po zapisie już go widzi, nawet jeśli nie trafił jeszcze do bazy. Przy zatrzymaniu serwera wszystko jest dopisywane do końca.

Odczyty zwracają `Task`, więc używa się ich z `await`. Kod po `await` wraca na wątek serwera na początku następnego ticka i może normalnie używać `World` i `Net`. Jeśli w tym czasie świat się zatrzyma (koniec trybu gry, hot reload), dalszy kod się nie wykona.

### Wyszukiwanie

```csharp
var top = await Db.Query<PlayerSave>()
    .Where(p => p.Level >= 10 && p.Name.StartsWith("A"))
    .OrderByDescending(p => p.Level)
    .Take(10)
    .ToListAsync();

int online = await Db.Query<PlayerSave>().Where(p => p.Stats.Strength > 20).CountAsync();
await Db.Query<PlayerSave>().Where(p => p.Level == 1).DeleteAsync();
```

Warunki piszesz w C#, a silnik tłumaczy je na SQL. Działa porównanie (`== != < <= > >=`), `&& || !`, pola `bool`, `== null`, `StartsWith / EndsWith / Contains / ToLower / ToUpper` na tekstach, `string.IsNullOrEmpty`, `lista.Contains(p.Pole)` i zagnieżdżone pola (`p.Stats.Strength`). Czego nie da się przetłumaczyć (np. `p.Items.Count`), kończy się wyjątkiem z opisem. Wtedy wczytaj rekordy i odfiltruj je w C#. Jest też `FirstOrDefaultAsync`, `AnyAsync` ([Query](api:Database.Query)) oraz `Skip` / `Take` do stronicowania. Zapytanie widzi wszystkie wcześniejsze zapisy, bo najpierw czeka, aż trafią do bazy.

Wyszukiwanie działa po każdym polu, ale pola z [Indexed](api:IndexedAttribute) mają własną kolumnę z indeksem, więc przy dużych tabelach są dużo szybsze. Dodanie `[Indexed]` do istniejącego pola samo uzupełnia kolumnę z zapisanych rekordów. `[Indexed(Unique = true)]` pilnuje, żeby wartość się nie powtarzała (np. nazwy postaci). Zapis, który to łamie, jest odrzucany, opisany w konsoli i odłożony do `Saved/Database/rejected.jsonl`, a reszta zapisów idzie dalej.

### Pojedyncze wartości

Na stan, który nie jest rekordem (dzień świata, data ostatniego resetu, wiadomość dnia):

```csharp
Db.Set("world.day", day);
int day = await Db.GetAsync("world.day", 1);   // 1, jeśli nic nie zapisano
Db.Remove("motd");
```

### Przykład: wczytanie i zapis gracza

Bieżący stan gracza żyje w komponentach, a rekord w bazie to jego kopia, odświeżana przy wyjściu i co jakiś czas:

```csharp
// Scripts/Shared
[Component] public partial struct Account : IComponent { public FixedString64 Name; }   // bez [Sync]: tylko serwer
[ServerRpc] public partial record Login(FixedString64 Account);

// Scripts/Server
public sealed class PersistenceSystem : ServerSystem
{
    [Handler]
    async void OnLogin(Player player, Login msg)
    {
        string account = msg.Account;
        var save = await Db.LoadOrCreateAsync<PlayerSave>(account);
        var hero = Net.ViewerOf(player);
        if (!World.IsAlive(hero)) return;              // gracz wyszedł w międzyczasie
        World.Add(hero, new Account { Name = account });
        World.Get<Transform>(hero).Position = save.Position;
    }

    public override void OnPlayerDisconnected(Player player) => Save(Net.ViewerOf(player));

    public override void OnTick(float dt)
    {
        if (Net.Tick % (60 * 20) != 0) return;         // co minutę przy 20 Hz: awaria procesu zabiera najwyżej minutę
        foreach (var hero in World.Query<Account>()) Save(hero);
    }

    void Save(EntityId hero)
    {
        if (!World.TryGet<Account>(hero, out var account)) return;
        Db.Save(new PlayerSave { Account = account.Name, Position = World.Get<Transform>(hero).Position });
    }
}
```

Silnik nie ma jeszcze logowania ani kont (jest w planach razem z uwierzytelnianiem połączeń). Do tego czasu klucz konta przychodzi od klienta, jak w przykładzie.

### Gdzie są dane

Ustawienia projektu → **Database** mają dwa profile: **tryb gry (edytor)** i **build gry (serwer dedykowany)**. Każdy ma rodzaj bazy, connection string i przycisk **Test**.

| Baza | Kiedy | Connection string |
|---|---|---|
| **SQLite** (domyślnie) | development, mały serwer: cała baza to jeden plik, nic nie trzeba instalować | `Data Source=Saved/Database/editor.db` |
| **PostgreSQL** | gra na żywo, wiele serwerów, kopie zapasowe, replikacja | `Host=db.example.com;Database=game;Username=game;Password=${GAME_DB_PASSWORD}` |
| **MySQL / MariaDB** | jak wyżej, jeśli hosting daje MySQL | `Server=db.example.com;Database=game;User ID=game;Password=${GAME_DB_PASSWORD}` |

Względne ścieżki SQLite są liczone od projektu (tryb gry) albo od folderu serwera (build). Tryb gry zapisuje do `Saved/` w projekcie: edytor dopisuje ten folder do `.gitignore`, a jego usunięcie zaczyna wszystko od zera.

Hasła nie powinny trafiać do projektu (ani do gita). Wpisz `${NAZWA}`, a serwer podstawi zmienną środowiskową `NAZWA`. Linia poleceń serwera (`--db "..."`, `--db-provider postgres`) i zmienne `ME_DB_CONNECTION` / `ME_DB_PROVIDER` nadpisują profil buildu w całości, np. na serwerze produkcyjnym:

```
MojaGraServer.exe --db-provider postgres --db "Host=10.0.0.5;Database=game;Username=game;Password=${GAME_DB_PASSWORD}"
```

Do developmentu SQLite w zupełności wystarcza i niczego nie trzeba stawiać. Do gry na żywo lepszy jest osobny serwer bazy: PostgreSQL na tym samym serwerze co gra (np. w Dockerze) albo hosting bazy (Neon, Supabase, AWS RDS i podobne). Kod gry się przy tym nie zmienia. Gracze nigdy nie łączą się z bazą: rozmawia z nią tylko serwer gry.

### Podgląd: Okno → Baza danych (Ctrl+9)

- lista tabel z liczbą wierszy. Tabele rekordów pokazują w podpowiedzi klasę C# i indeksowane pola,
- wiersze strona po stronie, z filtrem `WHERE` i sortowaniem `ORDER BY` w SQL,
- edycja wiersza: rekord jako sformatowany JSON. Kolumny indeksowane same się uaktualniają. Usuwanie wierszy, czyszczenie i usuwanie tabel,
- zakładka **SQL**: dowolne zapytanie i wynik w tabeli (Ctrl+Enter),
- **Na żywo**: w trybie gry odświeżanie co sekundę,
- **Inne połączenie...**: dowolna baza, np. produkcyjna, domyślnie **tylko do odczytu** (zapytania SQL są wtedy wycofywane).

### Gdy baza nie działa

- Zapisy, których nie da się wykonać, bo baza jest nieosiągalna, czekają w pamięci i są ponawiane coraz rzadziej. Konsola pokazuje błąd raz, a nie przy każdej próbie.
- Gdy serwer kończy pracę, a baza nadal nie działa, po czasie *Wait at shutdown* to, co zostało, trafia do `Saved/Database/unsaved-*.json` i jest zapisywane automatycznie przy następnym starcie z działającą bazą.
- Zapis odrzucony przez bazę (np. powtórzona unikalna wartość) nie blokuje pozostałych. Trafia do `Saved/Database/rejected.jsonl`.
- Zabicie procesu (bez normalnego zatrzymania) traci najwyżej to, co nie zostało zapisane od ostatniego *flush interval*.

### Własny SQL

Jeśli czegoś nie da się wyrazić przez `Query`, można napisać SQL. Wartości przekazuje się jako parametry `@p0`, `@p1`, ..., nigdy wklejone w tekst:

```csharp
int changed = await Db.ExecuteAsync("UPDATE \"players\" SET \"Level\" = @p0 WHERE \"Level\" > @p1", 50, 50);
var rows = await Db.SqlAsync("SELECT \"Name\", \"Level\" FROM \"players\" ORDER BY \"Level\" DESC LIMIT 5");
```

Tabela rekordów ma kolumny: klucz (nazwany jak pole klucza), `_data` (rekord jako JSON), `_saved` (czas zapisu, ms od 1970) i po jednej na każde pole `[Indexed]`. W MySQL nazwy otacza się `` ` `` zamiast `"`.

## Prefs

Lokalne ustawienia świata, które przetrwają restart: zamiennik `PlayerPrefs` z Unity, ale z typami.

```csharp
float volume = Prefs.Get("audio.volume", 0.8f);    // wartość domyślna, jeśli nic nie zapisano
Prefs.Set("audio.volume", 0.5f);
Prefs.Set("lastServer", "192.168.1.10:7777");
Prefs.Delete("lastServer");

// cała klasa ustawień: zmieniasz pola, silnik sam zapisuje
public sealed class GraphicsSettings { public int Width = 1920; public int Height = 1080; public bool Fullscreen; }
var graphics = Prefs.Section<GraphicsSettings>();
graphics.Fullscreen = true;
```

Wartością może być wszystko, co da się zapisać jako JSON: liczby, teksty, enumy, `Vector3`, listy, własne klasy. Zmiany są zapisywane same około sekundę po ostatniej zmianie i przy zamykaniu gry ([Save](api:Prefs.Save) zapisuje od razu). Zapis jest atomowy, a poprzednia wersja zostaje jako `prefs.json.bak`, więc awaria w połowie zapisu nie psuje pliku.

| Kto | Gdzie |
|---|---|
| klient z buildu | folder użytkownika: `%APPDATA%\Firma\Gra\prefs.json` (Windows), `~/.config/Firma/Gra/prefs.json` (Linux). Firma i nazwa gry pochodzą z Ustawień projektu → Player. |
| klient „przenośny” | Ustawienia projektu → Player → **Prefs in the game folder**: `Saved/prefs.json` obok gry |
| dowolny | `--user-data <folder>` w linii poleceń, np. kilku klientów na jednym komputerze |
| serwer dedykowany | `Saved/prefs.json` obok serwera |
| tryb gry w edytorze | `Saved/Prefs/Server.json`, `Client0.json`, `Client1.json`, ... w projekcie: każdy klient ma własne |

Domyślnie nie jest to folder gry, bo bywa tylko do odczytu (Program Files), aktualizacja albo „sprawdź pliki” w Steam może go wyczyścić, a kilku użytkowników jednego komputera miałoby wspólne ustawienia.

**Okno → Analiza → Prefs** pokazuje pliki trybu gry jako tabelę klucz / wartość: można je edytować (dwuklik), dodawać i usuwać, także w trakcie gry. Świat odczytuje zmiany w ciągu dwóch sekund.
