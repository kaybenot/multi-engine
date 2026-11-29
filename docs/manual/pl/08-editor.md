# Edytor i jego rozszerzanie

Okna edytora dokuje się i łączy w karty. Ta strona opisuje, jak pomagają utrzymać porządek w rosnącej grze (foldery w hierarchii, pola assetów z typem, układ plików projektu), jak zmienić wygląd edytora (motywy) i jak dodawać w C# własne okna, pozycje menu, przyciski na paskach narzędzi i inspektory.

## Otwieranie projektu

Otwarcie projektu (z Huba, z `--project` przy starcie, z menu File i przez narzędzie MCP `project_open`) pokazuje ekran ładowania: nazwę projektu, pasek postępu, bieżący krok i ostatnie linie logu. Okno przez cały czas reaguje: skanowanie plików, importery, start .NET i odczyt sceny idą w wątku w tle, a reszta na wątku głównym w kawałkach mieszczących się w klatce. Do końca ładowania menu, skróty i okna edytora są zablokowane, a wywołania narzędzi MCP czekają na otwarty projekt. **Anuluj** przerywa otwieranie na granicy kroku (kroki, których nie da się bezpiecznie przerwać, są tak oznaczone) i wraca do Huba; błąd zostaje na ekranie z przyciskiem powrotu. Czas każdego kroku trafia do konsoli („Projekt otwarty w ...”).

Pierwsze obrazy sceny też nie blokują klatek: meshe i tekstury są czytane w tle i pojawiają się, gdy są gotowe (obiekt, którego mesh jeszcze się wczytuje, po prostu się nie rysuje; tekstura do czasu wczytania pokazuje wartość domyślną właściwości).

## Hierarchia

Scena gry sieciowej jest płaska: encje z komponentami, bez transformów rodzic/dziecko (serwer porusza każdą encję osobno). Dlatego Hierarchia porządkuje encje **tylko w edytorze**; nic z tego nie trafia do gry.

Kiedy jedna encja ma się poruszać z inną (broń w ręce, koła pojazdu, części budynku), dodaj jej [Attachment](api:Attachment): rodzica, przesunięcie i obrót, a opcjonalnie kość szkieletu rodzica. Po symulacji serwer liczy jej Transform z transformu rodzica, a klienci rysują ją z interpolowanego transformu rodzica (także kości), więc nigdy nie zostaje w tyle. Skala nie jest dziedziczona. **Przeciągnij encję na inną** w Hierarchii, żeby przyczepić ją w miejscu, w którym stoi; Hierarchia pokazuje ją wtedy pod rodzicem (to tylko widok: zostaje w swoim folderze), gizmo przesuwa jej przesunięcie, a menu prawego przycisku ma **Odczep**. **Utwórz prefab** na rodzicu zabiera wszystko, co jest do niego przyczepione, a `World.Instantiate` tworzy całość i zwraca rodzica.

| Narzędzie | Co robi |
|---|---|
| **Foldery** | Nazwane, zagnieżdżane grupy (`Enemies/Goblins`). Utwórz przyciskiem folderu albo zaznacz encje i naciśnij **Ctrl+G**. Przeciągaj encje (i foldery) na folder; przeciągnięcie na pustą część listy wyjmuje je z folderu. Nowe encje trafiają do zaznaczonego folderu. Zapisane w pliku sceny pod `"editor"`. |
| **Pokaż** (przycisk filtra) | Foldery, **według prefabu** (wszystkie kopie `Goblin.prefab` razem, wypełniane samo), **według rodzaju** (kamery, światła, tylko serwer, tylko klient, modele, kopie prefabów) albo płaska lista. |
| **Szukaj** | Nazwa, `#12` dla id, `c:Health` dla komponentu. Kilka słów: każde musi pasować. Wyniki pokazują swój folder. |
| **Oko / kłódka** | Ukrywa encję w widoku Sceny albo sprawia, że nie da się jej tam kliknąć (tylko edytor: gra nadal ją ma). |
| **Kilka zaznaczonych** | Ctrl+klik dodaje, Shift+klik zaznacza zakres, Ctrl+A wszystko. Usuń, Duplikuj (Ctrl+D), Przenieś do folderu, Ukryj (H) i Zablokuj działają na wszystkie; Inspektor pokazuje ostatnią. |

Te same listy tworzenia są w **Encja** na pasku menu, pod przyciskiem **+** Hierarchii i w jej menu prawego przycisku: to jedna wspólna lista (pakiety i C# `[MenuItem("Entity/...")]` dopisują do niej swoje pozycje).

Asystenci AI używają narzędzia `scene_organize` (oraz `folder` w `scene_create_entities` i `scene_list_entities`).

## Inspektor

Każdy komponent to sekcja ze swoją ikoną; **…** (albo prawy przycisk na nagłówku) ma *Przywróć wartości*, *Kopiuj / Wklej wartości*, *Edytuj skrypt* (komponenty C#) i *Usuń komponent*. Pola są w dwóch kolumnach, nazwy po lewej. Kolorowy pasek przed nazwą mówi, jak pole trafia do klientów (zielony: niezawodnie, niebieski: zawodnie, żółty: tylko do właściciela, szary: tylko serwer); szczegóły po najechaniu na nazwę.

### Pola assetów

Pole z `AssetRef` przyjmuje tylko rodzaje plików, do których jest przeznaczone. Wybierak (kliknij pole albo lupę) pokazuje tylko je, z podglądami (modele, prefaby, materiały, tekstury); upuszczenie pliku innego rodzaju jest odrzucane z czerwoną ramką. Dwuklik na polu pokazuje plik w oknie Project.

Rodzaje deklaruje się w C#:

```csharp
[Component]
public partial struct Spawner : IComponent
{
    [AssetType(AssetKind.Prefab)] public AssetRef Prefab;
    [Range(1, 50)] [Tooltip("Ile może żyć naraz.")] public int MaxAlive;
    [Header("Obszar")] [Range(0, 100)] public float Radius;
    [InspectorReadOnly] public float Timer;
}
```

Bez `[AssetType]` edytor zgaduje po nazwie pola (`enemyPrefab` przyjmuje prefaby, `hitSound` eventy dźwiękowe, `material` materiały i shader graphy, `menu` / `hud` dokumenty UI, `font` czcionki).

| Atrybut | Efekt w Inspektorze |
|---|---|
| `[AssetType(AssetKind.Prefab, ...)]` | rodzaje plików, które przyjmuje `AssetRef` |
| `[Range(min, max)]` | suwak (`Slider = false`: pole liczbowe ograniczone do zakresu) |
| `[Tooltip("...")]` | tekst po najechaniu na nazwę |
| `[Header("...")]` | tytuł grupy nad polem |
| `[Label("...")]` | wyświetlana nazwa |
| `[HideInInspector]` | niewidoczne (nadal zapisywane i synchronizowane) |
| `[InspectorReadOnly]` | widoczne, bez edycji |
| `[ColorField]` | `uint` (RGBA) albo `Vector3` edytowany jako kolor |
| `[Degrees]` | `float` w radianach pokazywany w stopniach |

## Okno Project i układ plików projektu

Każdy projekt ma ten sam układ, a edytor go pilnuje:

| Folder | Co tam trafia |
|---|---|
| `Assets/` | **tylko zawartość**: sceny, prefaby, modele, tekstury, materiały, shader graphy, animacje, dokumenty UI (`.meui`, `.meuss`), czcionki, dane. Nigdy C# ani dźwięki. Sugerowane podfoldery według rodzaju: `Scenes`, `Prefabs`, `Models`, `Textures`, `Materials`, `Shaders`, `Animations`, `UI`, `Fonts`, `Data`. |
| `Audio/` | projekt dźwiękowy (pakiet `me.audio`): `Sources/` (wav, ogg, flac, mp3), `Events/` (`.audioevent`), `Mixer.json`, `audio.project.json` |
| `Scripts/Shared` | C# używany po obu stronach: komponenty, wiadomości (RPC), zdarzenia → `Game.Shared.dll` |
| `Scripts/Server` | systemy serwera (logika gry) → `Game.Server.dll` |
| `Scripts/Client` | systemy klienta (wejście, kamera, efekty, UI) → `Game.Client.dll` |
| `Scripts/Editor` | rozszerzenia edytora (niżej) → `Game.Editor.dll`, ładowane tylko przez edytor, nigdy w buildzie gry |
| `Packages/<id>/` | pakiet, z tymi samymi czterema obszarami w `Scripts/` |
| `ProjectSettings/` | ustawienia (okno Ustawienia projektu) |
| `Library/`, `Builds/` | generowane |

C# poza czterema obszarami w ogóle się nie kompiluje, więc edytor trzyma się zasady:

- pliki upuszczone do edytora trafiają tam, gdzie powinny (C# do właściwego obszaru `Scripts/`, zgadniętego z zawartości pliku; zawartość do `Assets/`, a upuszczona na samo `Assets/` do folderu swojego rodzaju — Preferencje; dźwięki do `Audio/Sources`);
- przeniesienia, które złamałyby układ, są odrzucane z podaniem powodu;
- narzędzia MCP dla asystentów AI (`file_write`, `file_move`) odrzucają złe miejsca i podają właściwe;
- **Narzędzia → Sprawdź układ projektu...** pokazuje pliki w złych miejscach (okno Projekt ma notkę, gdy takie są) i przenosi je jednym kliknięciem.

Okno Project ma drzewo folderów (obszary `Scripts` mówią, gdzie działają), pasek ścieżki, wyszukiwanie w całym projekcie, filtr rodzaju plików, obrazki albo listę (**Ctrl+kółko** zmienia rozmiar obrazków) oraz na dole ścieżkę, rodzaj i id zaznaczonego pliku.

## Widoki Scena i Gra

Ich narzędzia są na paskach na górze widoku: narzędzie transformacji (W/E/R), osie świata albo lokalne, przyciąganie (kroki w menu obok), **Gizmo** (co jest rysowane na scenie), kamera Sceny (prędkość, pole widzenia, reset), a po prawej, który świat jest pokazany. Pasek, który się nie mieści, przewija się kółkiem myszy. C# `[ToolbarItem("Scene")]` dodaje tu przyciski.

Rysowane jest tylko to, co ma komponent renderujący (`Model`; teren i woda rysują swoje pakiety). Encja bez niego (pusta, dźwięk, efekt, wolumen, sama logika gry) nie jest niczym dla renderera, ani w widoku Sceny, ani w Grze; w widoku Sceny ma małą ikonę w swoim położeniu (głośnik dla `AudioEmitter`, skrypt dla danych gry w C#, ogólna dla reszty), którą zaznacza się kliknięciem jak światła i kamery. Ikony ukryte w Hierarchii nie są rysowane; wyłącza je **Gizmo → Pokaż ikony encji** (i Preferencje). Encje `ServerOnly` bez modelu (spawnery, punkty startu) zostają fioletowym klockiem z nazwą (**Gizmo → Pokaż znaczniki tylko-serwera**).

Kliknięcie zaznacza to, co jest pod kursorem (ikony są nad sceną); przeciągnięcie z pustego miejsca zaznacza wszystko w prostokącie: modele według środka ich obrysu, pozostałe według ikony. Ctrl albo Shift dodaje do zaznaczenia, zablokowane encje są pomijane. **F** kadruje zaznaczoną encję, także taką bez modelu.

## Serwery: mapy i instancje

**Okno → Serwer → Instancje** pokazuje mapy serwera, ich uruchomione instancje (gracze, encje, obudzone komórki symulacji, czas ticku, pamięć) i graczy w każdej z nich. Przyciski otwierają instancję mapy, blokują lub zamykają instancję, przenoszą gracza do innej instancji albo go wyrzucają. Z pakietem me.auth każdy gracz pokazuje swoje konto (nazwę, id konta, dostawcę) i można go zbanować (na godzinę, dzień, tydzień, miesiąc, na zawsze). Lista **Serwer** na górze wybiera, czyj to serwer:

- **Tryb gry**: serwer trybu gry. **Pokaż** pokazuje instancję w Hierarchii, Inspektorze i widoku Sceny.
- **Serwer dedykowany**: serwer z builda gry uruchomiony z `--admin-port`. Podaj jego adres, port admina i token, potem **Połącz**; okno odświeża się co sekundę.

**Kanał admina** serwera dedykowanego to HTTP na osobnym porcie, a każde zapytanie niesie token (`Authorization: Bearer <token>`). Token to zmienna środowiskowa `ME_ADMIN_TOKEN`, a bez niej pierwsza linia pliku `admin.token` obok serwera (`--admin-token-file` wskazuje inny plik); gdy nie ma ani jednego, serwer zapisuje tam nowy, losowy token. Domyślnie połączyć się można tylko z tego komputera; `--admin-bind 0.0.0.0` wpuszcza inne maszyny, więc trzymaj token w tajemnicy.

```text
MyGameServer.exe --admin-port 7780
curl -H "Authorization: Bearer <token>" http://127.0.0.1:7780/admin
curl -H "Authorization: Bearer <token>" -d "{\"command\": \"create_instance\", \"map\": \"Arena\"}" http://127.0.0.1:7780/admin
```

**Konsola** serwera przyjmuje te same komendy: `status`, `transfer 3 Dungeon_Crypt` (albo `transfer 3 #4`: instancja), `open Arena`, `close #4`, `lock #4` / `unlock #4`, `kick 3 [powód]`, a z pakietem me.auth `sessions`, `ban 3 7d cheating` (gracz albo id konta: `ban steam:7656... griefing`; bez czasu: na zawsze), `unban steam:7656...`, `bans`; `help`, `quit`. To, co loguje kod instancji, zaczyna się od jej nazwy (`[Dungeon_Crypt#2] ...`), a w profilerze tick każdej instancji jest osobną strefą (`[Dungeon_Crypt#2] tick`). Asystenci AI mają to samo jako narzędzia: `list_instances`, `transfer_player`, `create_instance`, `close_instance`, `list_sessions`, `ban_account`, `unban_account`, `list_bans` ([Asystenci AI](06-ai-assistants.md)).

## Cofanie i ponawianie

**Ctrl+Z** cofa, **Ctrl+Y** (albo **Ctrl+Shift+Z**) ponawia, w każdym oknie, które coś edytuje. Każde ma własną historię: scena (widok Sceny, Hierarchia, Inspektor encji), każdy otwarty dokument (shader graph, graf VFX, animator, zdarzenie audio, dokument UI, skrypt w edytorze kodu), pliki w oknie Project, Project Settings (także Input Actions i Maps), Preferences (także AI Assistants), Play settings, Build Settings, Audio Mixer, okno Prefs i Inspektor zaznaczonego pliku. Klawisze trafiają do okna, które ma fokus; okno bez własnej historii (Console, widok Gry) przekazuje je scenie.

Krok to jedna zakończona edycja: puszczony suwak, zatwierdzone pole, upuszczony węzeł, puszczony gizmo — nie każda klatka przeciągania. **Edit → Undo / Redo** podaje nazwę następnego kroku („Undo Change “Position””, „Redo Delete Entity”) i jest wyszarzone, gdy nie ma czego cofać. **Edit → History** (także Window → General → History) pokazuje kroki historii okna z fokusem; kliknięcie kroku cofa (albo ponawia) do niego.

Podczas wpisywania w pole tekstowe Ctrl+Z cofa pisanie w tym polu; po zatwierdzeniu pola cała zmiana jest jednym krokiem okna.

W oknie Project zmiana nazwy, przeniesienie, utworzenie, powielenie i usunięcie plików to także kroki. Usunięty plik czeka w koszu projektu (`Library/Trash`), dopóki jego usunięcie da się cofnąć; przy zamknięciu projektu kosz trafia do systemowego kosza. Zmiany asystentów AI (narzędzia MCP) są krokami nazwanymi od narzędzia: zmiany sceny w historii sceny, pliki zapisane, przeniesione lub usunięte w historii okna Project.

Okna, które tylko pokazują albo uruchamiają (Console, widok Gry, Network, Events, Instances działającego serwera, Profiler, Package Manager, Version control, Database), nie mają historii: tego, co robią, się nie cofa.

## Motywy

**Edycja → Ustawienia → Wygląd**: motyw (domyślny **Multi**: ciemny, z niebieskim akcentem, całkowicie kanciasty; oraz Multi Dark, Graphite, Midnight, High Contrast, Light, Classic), rozmiar czcionki, skala interfejsu, kolor akcentu, zaokrąglenia, odstępy, kolumna nazw inspektora i każdy kolor. **Zaokrąglenie narożników** ustawia wszystkie naraz (0 = wszędzie kanciasto), a **Narożniki** każde osobno: okna, pola i przyciski, karty, menu / popupy / podpowiedzi, uchwyty suwaków, paski przewijania, chipy i plakietki (np. „Serwer + klienci”), węzły grafów (Shader Graph, VFX, Terrain Graph, Animator, Audio Designer) oraz karty i obrazki (Hub, miniatury w oknie Projekt, podglądy). Zmiany działają od razu; **Zapisz jako nowy motyw** zapisuje je jako własny motyw: plik JSON w folderze ustawień edytora (`Themes/`, otwiera go przycisk folderu). Skopiuj taki plik, żeby podzielić się motywem.

**Zasada dla rozszerzeń (C++):** każdy prostokąt rysowany przez edytor i pakiety bierze zaokrąglenie z motywu: `ui::rounding(ui::Shape::Frame | Window | Popup | Tab | Grab | Scrollbar | Pill | Node | Card)` z `me/editor/EditorUi.h` (chip: `ui::rounding(ui::Shape::Pill, wysokość)`, węzeł w kanwie: `ui::rounding(ui::Shape::Node) * zoom`) albo ze stylu ImGui, nigdy z liczby w kodzie. Pilnuje tego test `editor_tools_tests` („rounding comes from the theme”): wywołanie `AddRect`, `AddRectFilled`, `PathRect`, `AddImageRounded` albo `PushStyleVar(ImGuiStyleVar_*Rounding)` z liczbą różną od 0 w argumencie zaokrąglenia nie przejdzie. Świadomy wyjątek (np. kształt ikony) opisz komentarzem `rounding-ok` z powodem w tej samej albo poprzedniej linii. Okna w C# (`Gui`) rysują widżetami edytora, więc same dostają zaokrąglenia motywu.

To samo dotyczy **kolorów**: okna edytora i pakietów biorą je z motywu przez `me/editor/Colors.h`, nigdy z liczby w kodzie. `ui::color(ui::Role::...)` to znaczenia wspólne wielu oknom (błąd, ostrzeżenie, zaznaczenie, siatka, płótno), `ui::hueColor` / `ui::hueFill(ui::Hue::...)` to rodziny rozróżniane kolorem (typ zasobu, kategoria węzła), `ui::seriesColor(n)` kolejne serie, `ui::portColor` i `ui::syntaxColor` typy portów grafów i tokeny kodu, a `ui::overlayColor` to, co rysuje się na obrazie gry w widoku sceny (nie zależy od motywu, bo obraz gry też nie). Kolor, który jest daną (barwa światła, próbka materiału), zostaje tym, co mówi dana. Pilnuje tego test `editor_style_tests`, uruchamiany przy każdym buildzie: nowy `IM_COL32(...)` w `editor/` albo `packages/*/editor/` psuje build (dozwolone wyjątki są w `tests/editor_style_baseline.txt`).

## Rozszerzanie edytora w C#

Kod edytora trafia do `Scripts/Editor` (albo `Packages/<id>/Scripts/Editor` w pakiecie). Kompiluje się do `Game.Editor.dll`, które ładuje tylko edytor: może odwoływać się do wszystkiego w grze, a gra nigdy go nie zawiera. Plik utworzysz przez **Utwórz → Okno edytora C#** albo **Inspektor komponentu C#** w oknie Project (za pierwszym razem edytor tworzy `Scripts/Editor/Game.Editor.csproj`). API jest w przestrzeni nazw `MultiEngine.Editor`.

### Okna

```csharp
using MultiEngine;
using MultiEngine.Editor;

[EditorWindow("Tools/Level Tools", Width = 380, Height = 420)]
public sealed class LevelTools : EditorWindow
{
    AssetRef _prefab;
    int _count = 8;

    protected override WindowUndo UndoMode => WindowUndo.Scene;  // Ctrl+Z tutaj: scena (patrz Undo niżej)

    protected override void OnGui()
    {
        Gui.AssetField("Prefab", ref _prefab, AssetKind.Prefab);
        Gui.Slider("Ile", ref _count, 1, 50);
        if (Gui.Button($"Postaw {_count}", Icon.Plus) && EditorScene.World is { } world)
        {
            for (int i = 0; i < _count; i++) world.Instantiate(_prefab, new(i * 2, 0, 0));
            EditorScene.MarkChanged();  // jeden krok cofania
        }
    }
}
```

Okno dokuje się i łączy w karty jak okna edytora, używa motywu, otwiera się ze swojej ścieżki menu (albo `EditorWindow.Open<LevelTools>()`) i zostaje otwarte po przebudowie skryptów i po ponownym uruchomieniu edytora. Pierwsza część ścieżki to menu paska menu (File, Edit, Assets, Entity, Component, Window, Tools, Help) albo nowe, własne.

### Gui

`Gui` rysuje widżetami edytora w trybie natychmiastowym: wywołuj je w każdej klatce dla tego, co ma być widać; pola biorą wartość przez `ref` i zwracają `true`, gdy się zmieniła. Pola z nazwą układają się w dwie kolumny jak w inspektorze.

| Grupa | Funkcje |
|---|---|
| tekst | `Label`, `DimLabel`, `Paragraph` (zawija), `Hint`, `Header`, `HelpBox(tekst, MessageKind)`, `Tooltip` |
| układ | `Separator`, `Space`, `SameLine`, `BeginHorizontal`/`EndHorizontal`, `Indent`, `BeginDisabled`/`EndDisabled`, `BeginScroll`/`EndScroll`, `PushId`/`PopId`, `AvailableWidth` |
| przyciski | `Button(etykieta, ikona, szerokość)`, `ToggleButton`, `IconButton`, `Selectable`, `Foldout` (nagłówek sekcji) |
| pola | `Field` (bool, int, float, string, `Vector3`, enumy), `Slider`, `Dropdown`, `ColorField`, `AssetField(etykieta, ref asset, rodzaje)`, `EntityField` |
| obrazy | `AssetPreview(asset, rozmiar)` (miniatura), `ProgressBar` |

Ikony (`Icon.Plus`, `Icon.Prefab`, ...) są ikonami edytora.

### Undo

Każde okno, które edytuje dane, mówi, jak podąża za nim Ctrl+Z, a edycje jego pól same stają się krokami (jeden na zakończoną edycję, nazwany od pola). Trzy przypadki:

- **Okno edytuje scenę**: zwróć `WindowUndo.Scene` z `UndoMode` i po zmianie świata wywołaj `EditorScene.MarkChanged()` (jak `LevelTools` wyżej). Ctrl+Z w oknie cofa kroki sceny.
- **Okno edytuje własne dane** (lista w pliku, ustawienia narzędzia): nadpisz `CaptureUndoState` i `RestoreUndoState`. Edytor zapamiętuje stan po każdej zakończonej edycji i oddaje go przy Ctrl+Z / Ctrl+Y:

```csharp
using System.Text.Json;
using MultiEngine.Editor;

[EditorWindow("Tools/Waves")]
public sealed class WaveEditor : EditorWindow
{
    List<Wave> _waves = Wave.Load();
    string _filter = "";

    protected override void OnGui()
    {
        using (Undo.Ignore()) Gui.Field("Search", ref _filter);   // to nie dane: bez kroku undo
        foreach (var wave in _waves.Where(w => w.Name.Contains(_filter)))
            if (Gui.Field(wave.Name, ref wave.Count)) Wave.Save(_waves);   // krok po zatwierdzeniu pola
        if (Gui.Button("Add wave", Icon.Plus))
        {
            _waves.Add(new Wave());
            Wave.Save(_waves);
            Undo.MarkChanged("Add Wave");   // zmiana zrobiona przez kod: krok o tej nazwie
        }
    }

    protected override string? CaptureUndoState() => JsonSerializer.Serialize(_waves);

    protected override void RestoreUndoState(string state)
    {
        _waves = JsonSerializer.Deserialize<List<Wave>>(state)!;
        Wave.Save(_waves);   // cofnięcie działa jak edycja
    }
}
```

- **Okno nie edytuje niczego, co trzeba cofać** (podgląd, wyszukiwanie, przyciski uruchamiające akcje): zwróć `WindowUndo.None` z `UndoMode`.

Okno, które nic nie mówi, a zmienia wartość, jest zgłaszane przez edytor w buildzie Debug (ostrzeżenie w konsoli, raz na okno), a `build.bat test` otwiera każde okno, zmienia w nim wartość i sprawdza, że Ctrl+Z ją cofa, a Ctrl+Y ponawia.

### Stan edytora

| Klasa | Co |
|---|---|
| `EditorScene` | `World` (edytowana scena, null w trybie gry), `ViewedWorld`, `IsPlaying`, `MarkChanged()` (krok cofania + niezapisane), `CreateEntity(nazwa)`, `Instantiate(prefab, pozycja)` |
| `EditorSelection` | `Entity`, `Entities`, `Select(...)`, `AssetPath` |
| `EditorAssets` | `PathOf(asset)`, `Find(ścieżka)`, `All(rodzaje)`, `ProjectFolder`; pliki własnych danych gry w `Assets/`: `WriteText(ścieżka, treść, out błąd)` (tworzy albo nadpisuje, zwraca zasób), `Delete(ścieżka, out błąd)`, `Move(ścieżka, dokąd, out błąd)` (identyfikatory zostają), `Refresh()`, `Open(ścieżka)` (jak dwuklik w oknie Project), `Select(ścieżka)` |
| `EditorApplication` | `IsEditor`, `FocusWindow(id)` |
| `Undo` | `Ignore()` (pola, które nie są danymi), `MarkChanged(stepName)` (zmiana własnych danych okna zrobiona przez kod) |
| `AnimationPreview` (pakiet me.animation) | podgląd 3D w oknie: modele w pozie, modele na kościach, linie i kapsuły na wierzchu, `SaveImage` |

Komponenty silnika bez typu C# dodaje się po nazwie: `world.Add(entity, "MultiEngine.ServerOnly")`.

### Pozycje menu i przyciski pasków narzędzi

```csharp
public static class GameplayEntities
{
    // także w menu + Hierarchii i w jej menu prawego przycisku
    [MenuItem("Entity/Gameplay/Spawner", EditModeOnly = true)]
    public static void CreateSpawner()
    {
        var e = EditorScene.CreateEntity("Spawner");
        EditorScene.World!.Add(e, "MultiEngine.ServerOnly");
        EditorScene.World!.Add(e, new Spawner());
        EditorScene.MarkChanged();
    }

    // przycisk na pasku widoku Sceny ("Scene", "Game", "Hierarchy" albo "Project")
    [ToolbarItem("Scene")]
    public static void DropToGround()
    {
        if (Gui.IconButton("ground", Icon.Up, "Postaw zaznaczenie na ziemi") && EditorScene.World is { } world)
        {
            foreach (var e in EditorSelection.Entities) world.Get<Transform>(e).Position.Y = 0;
            EditorScene.MarkChanged();
        }
    }
}
```

### Inspektory

```csharp
public sealed class SpawnerInspector : ComponentInspector<Spawner>
{
    public override void OnGui()
    {
        ref var s = ref Component;        // zapisuj do niego: edytor zauważy zmianę (cofanie, zapis)
        Gui.AssetPreview(s.Prefab, 56);
        if (Gui.Button("Podwój")) s.MaxAlive *= 2;
    }
    // public override bool ReplaceDefaultFields => true;   // tylko OnGui, bez zwykłych pól
}
```

Inspektor jest rysowany nad zwykłymi polami komponentu, dla każdej encji z tym komponentem (sceny, prefaby, tryb gry).

### Strony Project Settings

Własne ustawienia gry (domyślny adres serwera, limity, zachowanie trybu gry) dostają stronę w Edit → Project Settings, za stronami silnika. Strona edytuje własną sekcję, `ProjectSettings/<Sekcja>.json`:

```csharp
// Scripts/Editor/GameSettingsPage.cs
[ProjectSettingsPage("Moja Gra", Section = "Game")]   // nazwa strony, plik ProjectSettings/Game.json
public sealed class GameSettingsPage : ProjectSettingsPage
{
    public override IReadOnlyCollection<string> ServerOnly => ["admin.password"];   // pomijane w buildzie klienta

    protected override void OnGui()
    {
        Gui.Header("Postacie");
        int max = Get("characters.maxPerAccount", 4);                 // ścieżka z kropkami w sekcji
        if (Gui.Slider("Postacie na konto", ref max, 1, 20)) Set("characters.maxPerAccount", max);
        string address = Get("server.defaultAddress", "127.0.0.1:7777");
        if (Gui.Field("Adres serwera", ref address)) Set("server.defaultAddress", address.Trim());
    }
}
```

- `Settings` to sekcja jako JSON; `Get`, `Set` i `Remove` czytają i zmieniają ją po ścieżce z kropkami. Edytor widzi zmianę po `OnGui`, zapisuje plik po zakończeniu edycji, a Edit → Undo ją cofa, jak na stronach silnika.
- Tę samą sekcję czytają i zmieniają `project_settings_get` / `project_settings_set` (asystenci AI), więc wartość można ustawić na oba sposoby.
- Strona znika na czas przebudowy skryptów i wraca z nowym kodem. Sekcje silnika (Player, Network, ...) nie mogą być sekcją strony.
- Gra czyta wartości w każdym procesie (tryb gry, serwer dedykowany, klient) przez `ProjectSettings`:

```csharp
int max = ProjectSettings.Get("Game", "characters.maxPerAccount", 4);   // wartość domyślna, gdy klucza brak
JsonObject? all = ProjectSettings.Section("Game");                       // kopia całej sekcji
```

Buildy gry niosą każdą sekcję do serwera i klienta. Kopia klienta pomija klucze, które strona wymienia w `ServerOnly` (klucz w obiekcie albo cały obiekt): sekrety i reguły serwera zostają na serwerze.

### Pakiety C++

Biblioteka edytora pakietu (`EditorPackage`, zob. Pakiety) ma te same możliwości w C++: menu, okna, widżety inspektora (`customizeField`, `drawComponentExtras`), rysowanie na scenie i importery assetów. `me/editor/EditorUi.h` zawiera klocki edytora (ikony, paski narzędzi, siatkę właściwości, nagłówki sekcji, ramki z komunikatami, motywy), więc okna pakietu wyglądają jak okna edytora.

**Undo.** `me/editor/Undo.h`: serwis undo edytora (`EditorContext::undo()`) obsługuje Ctrl+Z / Ctrl+Y w każdym oknie, więc pakiet nigdy sam nie sprawdza tych klawiszy. Okno wiąże stos undo podczas rysowania (między `ImGui::Begin` a `ImGui::End`, przed swoimi widżetami); edycje dowolnego widżetu w nim (ImGui, `ui::`) są zauważane same i stają się jednym krokiem, gdy interakcja się kończy. Najprostszy stos tylko zapisuje i przywraca dane okna:

```cpp
#include "me/editor/Undo.h"

class MixerWindow {
    Mixer mixer_ = Mixer::load();
    char filter_[64] = {};
    me::editor::SnapshotUndo undo_{"Mixer", [this] { return mixer_.toJson(); },
                                   [this](const nlohmann::json& j) { mixer_ = Mixer::fromJson(j); mixer_.save(); }};

public:
    void draw(me::editor::EditorContext& context) {
        if (ImGui::Begin("Mixer###Mixer")) {
            context.undo().bind(undo_);  // edycje tutaj i Ctrl+Z, gdy ma fokus: undo_
            {
                me::editor::UndoService::Ignore notData;  // pole wyszukiwania: bez kroku undo
                ImGui::InputText("Search", filter_, sizeof(filter_));
            }
            if (me::editor::ui::sliderFloat("Master", &mixer_.master, -40, 12)) mixer_.save();  // krok po puszczeniu
            if (ImGui::Button("Reset")) {
                mixer_ = Mixer{};
                mixer_.save();
                undo_.changed("Reset Mixer");  // zmiana zrobiona przez kod: krok o tej nazwie
            }
        }
        ImGui::End();
    }
};
```

Inne przypadki: `bindNone()` dla okna, które nie edytuje niczego do cofania (widoki, akcje); `bindShared("scene")`, `bindShared("projectSettings")` albo `bindShared("preferences")` dla okna edytującego te same dane co okna edytora; edytor dokumentów trzyma jeden `SnapshotUndo` na dokument (`AssetDocument` robi to dla jednego pliku assetu). Duże dane z własnymi, wydajnymi krokami (pociągnięcia pędzla terenu, modelowane siatki) dziedziczą z `UndoStack` albo dołączają do kroków sceny przez `addUndoParticipant`. Okno, które edytuje bez żadnego z nich, jest zgłaszane w buildzie Debug (raz na okno) i nie przechodzi testu undo edytora (`editor.exe --self-test undo`, część `build.bat test`). `wantsShortcuts()` dalej trzyma Ctrl+S, F2, ... z dala od sceny, gdy okno pakietu ma fokus, ale nie obejmuje już Ctrl+Z / Ctrl+Y; `JsonUndo` zostaje dla starszych pakietów (używaj `SnapshotUndo`).

**Importery w tle.** Przy otwieraniu projektu importery pakietów, które na to pozwalają, działają w wątku w tle. Pakiet zwraca `true` z `importsOnWorker()` i dzieli import na dwie części: `importAssetsWork(assets, force)` robi tylko pracę na plikach (bez renderera, UI i wywołań `EditorContext` poza `assets()`; w tym czasie edytor nie wywołuje niczego innego z pakietu), a `assetsImported(ids)` dostaje na wątku głównym identyfikatory, które zwróciła (podglądy, otwarte edytory). `importAssets()` zostaje wersją jednorazową używaną w innych chwilach. Pakiet bez tego podziału importuje na wątku głównym, jeden pakiet na klatkę.

**Długie operacje.** `me/editor/EditorTask.h` opisuje operację jako listę kroków: krok `Worker` działa w wątku w tle (tylko na danych, których wątek główny w tym czasie nie używa), krok `Main` na wątku głównym, kawałek po kawałku (zwraca `More`, dopóki ma pracę, albo `Wait`, gdy czeka na następną klatkę). `pump(budżet)` raz na klatkę wykonuje tyle, ile mieści się w budżecie; zadanie podaje postęp, bieżący krok, czasy kroków, błąd (`fail`) i obsługuje anulowanie. Tak działa otwieranie projektu; tego samego mechanizmu używaj w każdej operacji, która może trwać dłużej niż klatka (otwarcie dużej mapy, import, bake).

### Dlaczego sam edytor nie jest pakietem

Szkielet edytora — dokowanie, widoki Sceny i Gry, Hierarchia, Inspektor, okno Project, tryb gry — to to, do czego wszystko inne się podłącza, więc zostaje częścią silnika. Wszystko wokół jest otwarte: pakiety (C++ i C#) oraz `Scripts/Editor` gry dodają okna, menu, przyciski pasków, inspektory i motywy, a pakiet może nieść narzędzia edytora dla każdego projektu, który go zainstaluje.
