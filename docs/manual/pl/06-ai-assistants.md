# Asystenci AI (MCP)

Edytor ma wbudowany serwer **MCP** (Model Context Protocol). Dzięki niemu asystent AI, np. Claude Code, Claude Desktop, Cursor albo VS Code, podłącza się do otwartego edytora i pracuje na silniku tak jak Ty. Może obejrzeć i zmienić scenę, dodać komponenty, napisać i skompilować skrypty C#, uruchomić tryb gry i sprawdzić, co się dzieje na serwerze, zrobić zrzut widoku sceny, zbudować grę i przeczytać dokumentację.

Serwer działa od startu edytora, także w hubie projektów (asystent może otworzyć projekt), i słucha tylko na tym komputerze: `http://127.0.0.1:47100/mcp`.

## Podłączenie

**Okno → AI Assistants (MCP)**, zakładka **Połącz**, ma gotowe polecenia i konfiguracje do skopiowania.

**Claude Code** (raz, w dowolnym folderze):

```text
claude mcp add --transport http multi-engine http://127.0.0.1:47100/mcp
```

Przycisk **Zapisz .mcp.json w projekcie** zapisuje tę konfigurację w projekcie gry. Claude Code uruchomiony w folderze gry znajduje wtedy edytor sam.

**Claude Desktop** i inne programy, które same uruchamiają serwer (stdio): w `claude_desktop_config.json` (Settings → Developer → Edit Config):

```json
{
  "mcpServers": {
    "multi-engine": {
      "command": "D:\\multi-engine\\bin\\tools\\Engine.Tools.exe",
      "args": ["mcp"]
    }
  }
}
```

`Engine.Tools mcp` to most: przekazuje komunikaty do działającego edytora (port znajduje w `%APPDATA%\MultiEngine\Editor\mcp.json`). Gdy edytor jest zamknięty, odpowiada „edytor nie działa” i zgłasza nowe narzędzia, kiedy edytor wystartuje, więc nie trzeba restartować Claude Desktop.

**Cursor** (`.cursor/mcp.json`) i **VS Code** (`.vscode/mcp.json`) łączą się po HTTP. Ich konfiguracje też są w zakładce Connect.

## Co asystent może zrobić

Asystent dostaje listę narzędzi z opisami. Narzędzia edytora:

| Obszar | Narzędzia |
|---|---|
| Projekt | `project_info` (zacznij od niego), `project_list_recent`, `project_open`, `project_create` (nowy projekt z szablonu, jak Plik → Nowy projekt, opcjonalnie z repozytorium git), `packages_list`, `packages_set_enabled`, `packages_import_sample` (przykład pakietu do `Assets/Samples`), `packages_build` (C++ pakietów projektu: czeka i zwraca błędy kompilatora), `build_environment` (czy jest kompilator, w jakiej konfiguracji jest zbudowany edytor: Debug czy Release, wynik ostatniej przebudowy silnika), `engine_rebuild` (po zmianie silnika: edytor się zamyka, silnik się buduje i edytor wraca z projektem; `project_info` mówi potem, jak poszedł build), `map_cells` (komórki mapy otwartego świata: dodanie sceny, edycja, budowa HLOD), `scene_convert_to_foliage` (encje z tym samym modelem jako roślinność), `project_settings_get` / `_set` |
| Scena | `scene_list_entities`, `scene_get_entity`, `scene_create_entity`, `scene_update_entity`, `scene_create_entities` / `scene_update_entities` (wiele naraz), `scene_delete_entities`, `scene_duplicate_entity` (także wiele kopii), `scene_select`, `scene_save`, `scene_open`, `scene_new`, `scene_undo`, `components_list`, `prefab_create` |
| Pliki i zasoby | `assets_list`, `assets_refresh`, `files_list`, `files_search` (tekst w plikach), `file_read`, `file_write`, `file_edit` (tylko zmienione fragmenty), `file_delete` (do kosza), `file_move` (id zasobów zostają) |
| Skrypty C# | `scripts_create` (z szablonów), `csharp_check` (błędy i reguły silnika w sekundę, bez budowania), `csharp_outline` (typy i składowe z numerami linii), `csharp_find` (gdzie coś jest zadeklarowane i użyte), `scripts_build` (czeka na wynik i zwraca błędy z plikiem i linią), `api_overview` (mapa API pakietów projektu, jedna linia na typ), `csharp_api_search` (typ ze składowymi i przykładami albo wyszukiwanie; tylko pakiety projektu, reszta na żądanie, oznaczona) |
| Tryb gry | `play_run` (uruchamia tryb gry na chwilę i zwraca błędy, log i to, co się zmieniło; z `inputs` gra za gracza według sekwencji), `play_input` (wciska, przytrzymuje, puszcza akcję wejścia albo ustawia oś wybranemu klientowi), `play_start` (z `latencyMs`, `jitterMs`, `lossPercent`: symulowana sieć), `play_stop`, `play_status`, `play_control` (pauza, krok, prędkość, symulowana sieć, który świat widać, `instance`: którą instancją mapy jest `server`); świat `server` / `client0` w narzędziach sceny |
| Widok i diagnostyka | `view_screenshot` (PNG okna Scena albo Gra), `view_camera`, `console_read` |
| Edytor jako dane | `editor_state` (okna, dialogi z treścią i przyciskami, zadania, nowe błędy), `editor_ui_tree` (widżety okna ze ścieżkami), `editor_ui_action` (klik, wpisanie, klawisze, wybór, wartość — wirtualną myszą i klawiaturą, bez fokusu okna), `editor_wait`, `editor_screenshot`, `editor_window` ([Praca z asystentem AI w tle](ai-in-background.md)) |
| Wejście w trybie gry | `play_pointer` (mysz w widoku Gra), `ui_interact` (element interfejsu gry po nazwie), kroki `pointer` w `play_run.inputs` |
| Build | `game_build` (opcjonalnie z uruchomieniem serwera i klientów, `background`: bez okien), `game_stop`, `game_log`, `build_client_status` / `_input` / `_ui` / `_screenshot` (klienci zbudowanej gry uruchomieni w tle) |
| Serwer | `list_instances`, `transfer_player`, `create_instance`, `close_instance`: instancje map trybu gry albo serwera dedykowanego, z którym połączone jest okno Instances ([Serwery](08-editor.md#serwery-mapy-i-instancje)) |
| Konta | `list_sessions`, `ban_account`, `unban_account`, `list_bans`: kto gra jakim kontem i bany tego samego serwera (pakiet me.auth) |
| Dokumentacja | `docs_list`, `docs_read` (ten podręcznik i strony pakietów); te same strony są też zasobami MCP (`multi-engine://docs/...`) |

Pakiety dokładają własne narzędzia z prefiksem: `git_*` (status, diff, historia, commit, push, pull), `db_*` (tabele, wiersze, zapytania tylko do odczytu, polecenia SQL), `physics_*` (kolizje i ciała z modelu jednym wywołaniem), `profiler_record` (kilka sekund nagrania jako podsumowanie), `shadergraph_*` i `material_create`, `model_import` (skala i rozmiar modelu), `modeler_*` (bryły graybox, edycja ich ścian, operacje boolowskie, edytowalne kopie zaimportowanych modeli). Wyłączony pakiet zabiera swoje narzędzia, a asystent dostaje powiadomienie, że lista się zmieniła.

## Mniej tokenów, mniej błędów

Narzędzia są zrobione tak, żeby asystent potrzebował mało wywołań i mało czytał:

- **Wyniki to zwięzły JSON** (bez wcięć; listy obiektów po jednym w linii), komunikaty kompilacji bez folderu projektu, powtarzające się linie logu zwinięte.
- **Najpierw spojrzeć, potem czytać**: `csharp_outline` pokazuje składowe pliku z liniami, `csharp_find` deklarację i użycia typu albo składowej, `files_search` dowolny tekst. Asystent czyta potem tylko potrzebne linie (`file_read` ze `startLine` / `maxLines`).
- **Zmieniać tylko to, co się zmienia**: `file_edit` podmienia dokładne fragmenty tekstu (wszystkie albo żaden) zamiast wysyłać cały plik od nowa.
- **Sprawdzać bez budowania**: `csharp_check` pyta serwer języka C# edytora kodu (Roslyn) o błędy kompilatora i reguły silnika (ME...) we wszystkich skryptach w około sekundę. `scripts_build` jest potrzebny tylko, żeby załadować kod.
- **Wiele naraz**: `scene_create_entities`, `scene_update_entities` i `scene_duplicate_entity` z `positions` zmieniają wiele encji jednym wywołaniem i jednym krokiem cofania; jedna błędna wartość nie zmienia niczego.
- **Test jednym wywołaniem**: `play_run` uruchamia tryb gry (budując skrypty, jeśli trzeba), puszcza go przez kilka sekund albo do warunku (linia w logu, pojawienie się komponentu, pierwszy błąd) i odpowiada błędami, ostrzeżeniami, ostatnimi liniami logu, liczbą encji w każdym świecie i komponentami serwera, które się pojawiły albo zniknęły.
- **Granie za gracza**: `play_input` wciska, przytrzymuje i puszcza akcje wejścia (`Player/Jump` albo samo `Jump`) albo ustawia wartość osi / gałki wybranemu klientowi, jakby zrobił to gracz (okno Gra nie musi mieć fokusu). `play_run` z listą `inputs` (`at` w sekundach + te same pola) odgrywa cały scenariusz, np. dojście do drzwi i przytrzymanie Interact, a na końcu wszystko puszcza. Silnik łączy to wejście z urządzeniami w `ClientHost::simulateAction` (`InputState.simulated`), więc kod gry nie wie, że to nie klawiatura.
- **Projekt sam się tłumaczy**: nowe projekty zawierają `AGENTS.md` (zasady silnika, foldery, jak używać narzędzi, start i zapis gry zależnie od typu gry) i `CLAUDE.md` (dołącza go dla Claude Code). Asystenci czytają je na starcie, więc mniej pytają i szukają. Dla starszego projektu: **Zapisz AGENTS.md i CLAUDE.md** w zakładce Connect. Własne uwagi o grze dopisz w sekcji „This project”.
- **AGENTS.md aktualny sam**: część pliku między znacznikami `<!-- multi-engine:generated:begin -->` i `<!-- multi-engine:generated:end -->` pisze edytor przy otwarciu projektu, zmianie pakietów i zmianie typu gry: wersja silnika, typ gry i tryb startu, włączone pakiety (do czego służą i id ich stron dokumentacji), gdzie jest mapa API i jak szukać API bez edytora, oraz zasada: nie zgaduj API silnika, sprawdź je przed użyciem. Wszystko poza znacznikami zostaje bez zmian. Starszy plik bez znaczników dostaje tę sekcję na końcu, nic nie jest usuwane, a plik jest zapisywany tylko wtedy, gdy coś się zmieniło.
- **Mapa API w pliku**: `Library/AI/api-overview.md` to to samo co `api_overview`: jedna linia na publiczny typ pakietów, których używa projekt, pogrupowane według pakietów i przestrzeni nazw (kilka tysięcy tokenów). Edytor odświeża go przy otwarciu projektu, zmianie pakietów i po aktualizacji silnika. `Library/` nie trafia do gita.
- **Gotowe prompty**: serwer udostępnia prompty MCP, które Claude Code pokazuje jako komendy: `/mcp__multi-engine__new_feature` (funkcja od planu do testu), `fix_errors`, `review_scene`, `test_play`. To pliki Markdown w `templates/prompts` silnika: własne dodasz tak samo (nagłówek `---` z liniami `title:`, `description:` i `arg nazwa: opis (required)`, potem tekst z `{{nazwa}}`).

Każda zmiana sceny z narzędzia to jeden krok cofania nazwany od narzędzia (Ctrl+Z w edytorze albo `scene_undo`); pliki zapisane, zmienione, przeniesione albo usunięte przez `file_write`, `file_edit`, `file_move` i `file_delete` to kroki okna Project (Ctrl+Z w nim albo `scene_undo` z `history` "files"; usunięty plik czeka w koszu projektu do jego zamknięcia). Pasek stanu pokazuje na chwilę „AI: nazwa_narzędzia”, gdy asystent czegoś używa. Kliknięcie otwiera okno AI.

## Praca w tle

Asystent może pracować, gdy Ty robisz coś innego: narzędzie `editor_start` mostu (`Engine.Tools mcp`) uruchamia edytor bez okna, bez fokusu i bez dźwięku, a stan edytora i jego interfejs asystent czyta jako dane i obsługuje wirtualną myszą. Szczegóły, przejmowanie edytora i ograniczenia: [Praca z asystentem AI w tle](ai-in-background.md).

## Bez edytora

API i dokumentację silnika asystent może czytać także wtedy, gdy edytor nie działa, np. w skompilowanym silniku bez źródeł. `Engine.Tools` (w `bin/tools` silnika) czyta pliki dokumentacji XML obok assembly (`bin/managed`) i strony Markdown. Narzędzia MCP edytora uruchamiają te same komendy, więc odpowiedzi są takie same:

```text
dotnet <silnik>/bin/tools/Engine.Tools.dll api World                  typ ze składowymi i przykładami
dotnet <silnik>/bin/tools/Engine.Tools.dll api "save slot"            składowe pasujące do słów (--all: też wyłączone pakiety)
dotnet <silnik>/bin/tools/Engine.Tools.dll api-overview [me.physics]  mapa API (całość albo pakiet / przestrzeń nazw)
dotnet <silnik>/bin/tools/Engine.Tools.dll docs list                  strony dokumentacji (--language pl)
dotnet <silnik>/bin/tools/Engine.Tools.dll docs read manual/02-scripting
```

Uruchomione w folderze projektu biorą jego pakiety (`ProjectSettings/Packages.json`), a folder silnika z `Library/Engine.props` (`MultiEngineDir`, zapisuje go edytor). Bez projektu (albo z `--project`, `--engine`) działają na podanych folderach. W `AGENTS.md` projektu ta instrukcja jest w sekcji generowanej.

## Bezpieczeństwo i kontrola

- Serwer przyjmuje połączenia tylko z tego komputera (127.0.0.1). Odrzuca też strony internetowe, które próbowałyby się do niego dostać z przeglądarki (sprawdza nagłówki `Origin` i `Host`).
- **Tylko do odczytu** w oknie AI: asystent widzi wszystko, ale dostaje tylko narzędzia, które niczego nie zmieniają.
- Zakładka **Narzędzia**: każde narzędzie można wyłączyć. Narzędzia są oznaczone *[read]*, *[changes]* albo *[changes/deletes]*. Klienci MCP (np. Claude Code) pytają przed użyciem narzędzi, które coś zmieniają.
- Zakładka **Aktywność**: każde wywołanie z godziną, klientem, argumentami, czasem i wynikiem. **Klienci** pokazuje podłączone programy.
- `file_write` i `file_delete` działają tylko w folderze projektu, nigdy w `Library/`, `Builds/` ani `.git/`. Usuwanie przenosi do kosza.
- Ustawienia (włączony, port, read-only, wyłączone narzędzia) są ustawieniami użytkownika edytora, nie projektu.

## Narzędzia własnego pakietu (C++)

Pakiet dokłada narzędzia w części edytorowej, w `EditorPackage::registerTools`. Serwer MCP nie jest do tego potrzebny: rejestr narzędzi (`me/editor/EditorTools.h`) nie wie nic o MCP, a pakiet nie zależy od żadnego innego. Narzędzia znikają, gdy projekt wyłączy pakiet.

```cpp
void registerTools(ToolRegistry& tools) override {
    tools.add({
        .name = "inventory_give",
        .title = "Give item",
        .description = "Gives an item to a player's inventory in play mode (server). Returns the new stack size.",
        .input = ToolSchema()
                     .integer("player", "Entity id of the player", true)
                     .string("item", "Item id, e.g. 'potion_small'", true)
                     .integer("count", "How many (default 1)"),
        .handler = [this](const ToolArgs& args, ToolCall&) {
            if (!context_->playSession()) throw ToolError("Start play mode first (play_start).");
            int stack = give(args.integer("player"), args.string("item"), args.integer("count", 1));
            return ToolResult::json({{"stack", stack}});
        },
    });
}
```

- Handlery działają w głównym wątku edytora, między klatkami, więc mogą używać wszystkiego z `EditorContext`. Wolne operacje (sieć, baza, git) ustawiają `.thread = ToolThread::Worker`.
- Narzędzie, które potrzebuje kilku klatek albo czeka na coś (build, nagranie), wywołuje `call.defer()` i odpowiada później przez `reply.finish(...)`. Ustaw wtedy `timeoutSeconds`.
- `readOnly = true` dla narzędzi, które niczego nie zmieniają, a `destructive = true` dla tych, które usuwają albo nadpisują pracę.
- Opis pisz dla AI, które nie zna silnika: co robi, jednostki, co zwraca, kiedy go użyć. Błędy zgłaszaj przez `ToolError("co jest źle i jak to naprawić")`.

## Narzędzia w C# (gra i pakiety C#)

Publiczna metoda statyczna z `[EditorTool]` w skryptach gry albo w assembly pakietu staje się narzędziem po każdym buildzie skryptów:

```csharp
using MultiEngine;
using MultiEngine.Editor;

public static class DebugTools
{
    [EditorTool("game_spawn_wave", "Spawns a wave of goblins around the player start (play mode).", World = ToolWorld.Server)]
    public static string SpawnWave([ToolParameter("How many goblins")] int count = 5)
    {
        var waves = CurrentWorld.Service<WaveState>();
        waves.Spawn(count);
        return $"Spawned {count} goblins.";
    }
}
```

Parametry stają się argumentami narzędzia. Obsługiwane typy to `string`, liczby, `bool`, enumy, `EntityId`, `Vector3` (`[x, y, z]`) i tablice tych typów. Parametry z wartością domyślną są opcjonalne. `World = ToolWorld.Server` uruchamia metodę w świecie serwera trybu gry (działa wtedy `CurrentWorld`), a `ToolWorld.Client` w świecie klienta. Zwrócony `string` trafia do asystenta jako tekst, inny obiekt jako JSON. Wyjątek staje się błędem z jego komunikatem.

## Gdy coś nie działa

- **Port zajęty**: edytor bierze następny wolny i pisze to w konsoli. Port ustawisz w oknie AI. Konfiguracje w zakładce Connect używają aktualnego portu.
- **Claude Code nie widzi narzędzi**: `/mcp` w Claude Code pokazuje stan połączenia. Edytor musi być uruchomiony.
- **Brak narzędzi gry z `[EditorTool]`**: skrypty muszą się skompilować (`scripts_build` pokaże błędy).
- **`csharp_check` / `csharp_outline` / `csharp_find` odpowiadają „not running”**: korzystają z serwera języka C# edytora kodu, który musi być włączony (Edycja → Ustawienia) i zbudowany (`build.bat`). Po otwarciu projektu potrzebuje kilku sekund.
- Okno AI → **Aktywność** pokazuje, co asystent wywołał i z jakim wynikiem.
