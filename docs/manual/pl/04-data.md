# Zapis danych

Komponenty żyją tak długo jak świat: po zatrzymaniu serwera (albo trybu gry) znikają. To, co ma przetrwać, gra zapisuje sama, na jeden z dwóch sposobów:

| Potrzebujesz | Użyj | Gdzie działa |
|---|---|---|
| danych gry, które muszą przetrwać restart serwera: konta, postacie, ekwipunek, gildie, stan świata | **baza danych**: [Db](api:Db) | serwer |
| lokalnych ustawień: głośność, klawisze, ostatni serwer, „samouczek już widziany” | **Prefs**: [Prefs](api:GameSystem.Prefs) | klient (i serwer) |

Gracz może edytować pliki na swoim komputerze, więc wszystko, co ma znaczenie dla rozgrywki, trzymaj w bazie danych na serwerze, a w Prefs tylko ustawienia.

## Baza danych

Baza danych to pakiet [Baza danych](package:me.database) (`me.database`, domyślnie włączony): rekordy jako zwykłe klasy C#, `Db.Save` / `await Db.LoadAsync` / `Db.Query<T>().Where(...)`, SQLite przy tworzeniu gry, PostgreSQL albo MySQL na serwerach produkcyjnych i Okno → Baza danych do podglądu. Na jego stronie jest cały przewodnik i przykład.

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
