# Zapis danych

Komponenty żyją tak długo jak świat: po zatrzymaniu serwera (albo trybu gry) znikają. To, co ma przetrwać, gra zapisuje sama, na jeden z dwóch sposobów:

| Potrzebujesz | Użyj | Gdzie działa |
|---|---|---|
| danych gry, które muszą przetrwać restart serwera: konta, postacie, ekwipunek, gildie, stan świata | **baza danych**: [Db](api:Db) | serwer |
| lokalnych ustawień: głośność, klawisze, ostatni serwer, „samouczek już widziany” | **Prefs**: [Prefs](api:GameSystem.Prefs) | klient (i serwer) |

Gracz może edytować pliki na swoim komputerze, więc wszystko, co ma znaczenie dla rozgrywki, trzymaj w bazie danych na serwerze, a w Prefs tylko ustawienia.

To, z czego gra *jest zrobiona* (definicje przedmiotów, receptury, zadania, tabele łupu), nie jest ani jednym, ani drugim: to treść, taka sama dla wszystkich i zmieniana tylko przez ciebie. Trzymaj ją jako [pliki danych](#pliki-danych) w projekcie.

## Baza danych

Baza danych to pakiet [Baza danych](package:me.database) (`me.database`, domyślnie włączony): rekordy jako zwykłe klasy C#, `Db.Save` / `await Db.LoadAsync` / `Db.Query<T>().Where(...)`, SQLite przy tworzeniu gry, PostgreSQL albo MySQL na serwerach produkcyjnych i Okno → Baza danych do podglądu. Na jego stronie jest cały przewodnik i przykład.

## Prefs

Lokalne, typowane ustawienia świata, które przetrwają restart.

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
| klient „przenośny” | Ustawienia projektu → Player → **Prefs w folderze gry**: `Saved/prefs.json` obok gry |
| dowolny | `--user-data <folder>` w linii poleceń, np. kilku klientów na jednym komputerze |
| serwer dedykowany | `Saved/prefs.json` obok serwera |
| tryb gry w edytorze | `Saved/Prefs/Server.json`, `Client0.json`, `Client1.json`, ... w projekcie: każdy klient ma własne |

Domyślnie nie jest to folder gry, bo bywa tylko do odczytu (Program Files), aktualizacja albo „sprawdź pliki” w Steam może go wyczyścić, a kilku użytkowników jednego komputera miałoby wspólne ustawienia.

**Okno → Analiza → Prefs** pokazuje pliki trybu gry jako tabelę klucz / wartość: można je edytować (dwuklik), dodawać i usuwać, także w trakcie gry. Świat odczytuje zmiany w ciągu dwóch sekund.

## Pliki danych

Definicje, które gra czyta, ale nie zmienia ich w trakcie działania, leżą jako pliki tekstowe w `Assets/`: zwykle jeden plik JSON na przedmiot, recepturę albo zadanie we własnym folderze (`Assets/Items/Sword.json`). [Assets](api:Assets) czyta je w każdym procesie, tak samo w trybie gry, na serwerze dedykowanym i w kliencie (build niesie `Assets/` w folderze `Content`):

```csharp
public sealed class ItemDefinition { public string Name = ""; public int Width = 1, Height = 1; public AssetRef Icon; }

public static class Items
{
    static Dictionary<AssetRef, ItemDefinition>? s_all;

    public static ItemDefinition? Find(AssetRef item) => (s_all ??= Load()).GetValueOrDefault(item);

    static Dictionary<AssetRef, ItemDefinition> Load()
    {
        var all = new Dictionary<AssetRef, ItemDefinition>();
        var options = new JsonSerializerOptions { IncludeFields = true };
        foreach (AssetRef file in Assets.All(AssetKind.Text, "Assets/Items"))
            if (Assets.ReadText(file) is { } json && JsonSerializer.Deserialize<ItemDefinition>(json, options) is { } item)
                all[file] = item;
        return all;
    }
}
```

| | |
|---|---|
| `Assets.All(rodzaj, folder)` | wszystkie zasoby danego rodzaju w folderze i jego podfolderach, posortowane po ścieżce |
| `Assets.ReadText(zasób)` | treść zasobu tekstowego (.txt, .json, .csv, .xml, .md) albo null |
| `Assets.PathOf(zasób)`, `Assets.Find(ścieżka)` | między zasobem a jego plikiem ("Assets/Items/Sword.json") |
| `Assets.KindOf(zasób)`, `Assets.Exists(zasób)` | na co wskazuje `AssetRef` |

- **`AssetRef` pliku jest identyfikatorem definicji.** Nie zmienia się przy zmianie nazwy ani przeniesieniu pliku i mieści się wszędzie, gdzie potrzebny jest identyfikator: w polu `[Sync]` komponentu, w wiadomości, w rekordzie bazy (`item.Id` jako liczba, `item.ToString()` jako tekst).
- **Czytaj raz i trzymaj wynik.** `ReadText` sięga na dysk. Statyczna tabela jak wyżej jest w porządku: trzyma treść gry, nie jej stan.
- **Zasoby tekstowe trafiają do graczy.** Są częścią klienta, więc każdy może je przeczytać. Reguły, które zna tylko serwer (szanse łupu, limity anty-cheat), należą do sekcji ustawień projektu oznaczonej jako [tylko serwer](08-editor.md) albo do kodu serwera.
- **Edytuj je w edytorze.** Okno w kodzie edytora gry listuje, tworzy, zmienia i usuwa pliki przez `EditorAssets` ([Rozszerzenia edytora](08-editor.md)); identyfikatory zasobów i pliki `.meta` pozostają poprawne.
