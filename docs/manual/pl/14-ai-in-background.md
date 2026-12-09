# Praca z asystentem AI w tle

Asystent AI (Claude Code, Claude Desktop, Cursor…) może pracować na projekcie i go testować, kiedy Ty robisz na komputerze coś innego, nawet grasz w grę na pełnym ekranie. Edytor asystenta działa wtedy **w tle**: bez okna, bez zabierania fokusu, bez dźwięku, z ograniczoną liczbą klatek i niższym priorytetem procesu. Asystent nie ogląda pulpitu ani nie rusza Twoją myszą: stan edytora i jego interfejs dostaje jako dane (JSON), a klika i pisze przez wirtualną mysz i klawiaturę edytora. Zrzuty ekranu robi tylko wtedy, gdy trzeba ocenić wygląd.

Opis techniczny: `docs/design/agent-mode.md` w repozytorium silnika.

## Uruchamianie

Najprościej przez most MCP (`Engine.Tools mcp`, opis podłączenia w [Asystenci AI (MCP)](ai-assistants.md)). Gdy żaden edytor nie działa, most i tak odpowiada i oferuje narzędzie **`editor_start`** z folderem projektu: uruchamia edytor w tle, czeka, aż otworzy projekt, i od razu łączy z nim sesję. Edytor, który już ma ten projekt otwarty (np. Twój), zostaje użyty bez uruchamiania drugiego.

Z wiersza poleceń:

```text
dotnet <silnik>/bin/tools/Engine.Tools.dll editor start --project D:\Gry\MojaGra   edytor w tle, wypisuje PID i adres MCP
dotnet <silnik>/bin/tools/Engine.Tools.dll editor list                             działające edytory
dotnet <silnik>/bin/tools/Engine.Tools.dll editor show --project D:\Gry\MojaGra    okno edytora na ekran i na wierzch
dotnet <silnik>/bin/tools/Engine.Tools.dll editor quit --project D:\Gry\MojaGra    zamknięcie (--discard: bez zapisu)
```

albo bezpośrednio: `editor.exe --project <folder> --background [--background-size 1920x1080] [--background-fps 30:8] [--eco] [--gpu=integrated]`.

Most wybiera edytor po projekcie (`Engine.Tools mcp --project <folder>` albo projekt z `editor_start`); bez projektu łączy się z Twoim edytorem, a gdy go nie ma — z najnowszym działającym.

## Co się dzieje z edytorem w tle

| | |
|---|---|
| Okno | ukryte; nigdy nie dostaje fokusu. Gra pełnoekranowa zostaje na wierzchu. |
| Rysowanie | poza ekranem, w stałym rozmiarze (domyślnie 1920×1080), więc zrzuty i narzędzia działają |
| Klatki | 30 na sekundę, gdy coś się dzieje (tryb Play, budowanie, wywołania narzędzi), 8 w bezczynności; zmiana w **Okno → AI Assistants → Tryb w tle** albo `--background-fps` |
| Procesor | priorytet „poniżej normalnego”, dziedziczony przez budowanie skryptów, kompilację shaderów i procesy gry; `--eco` dodaje tryb oszczędny Windows 11 (EcoQoS: wolniej, ale prawie niewidocznie dla Ciebie) |
| Karta graficzna | `--gpu=integrated` rysuje na karcie wbudowanej w procesor, gdy komputer ma dwie |
| Dźwięk | wyłączony (tryb Play i podglądy); asystent może go włączyć (`editor_window muted = false`) |
| Okna systemu | żadnych: natywne okna wyboru pliku, przeglądarka, Eksplorator i zewnętrzny edytor kodu się nie otwierają — asystent dostaje informację, co pominięto i którym narzędziem to zastąpić; brak komunikatów błędów systemu (raport awarii idzie tylko do pliku) |
| Schowek | edytor w tle używa własnego schowka: kopiowanie i wklejanie asystenta nie nadpisuje Twojego |
| Ustawienia | osobny folder ustawień i układu okien na projekt (`%APPDATA%\MultiEngine\Editor\agent\...`); Twój układ i preferencje zostają nietknięte |

**Jeden edytor na projekt**: otwarty projekt jest zablokowany (`Library/editor.lock`). Drugi edytor dostaje komunikat, kto go ma otwartego (numer procesu, czy w tle, adres MCP) — nigdy dwa edytory nie piszą jednocześnie do tego samego projektu.

## Co asystent może zrobić

| Cel | Narzędzia |
|---|---|
| zobaczyć stan edytora | `editor_state`: okna i karty, otwarte dialogi z treścią i przyciskami (np. „Unsaved changes”), trwające zadania z postępem, ostatnie ostrzeżenia i błędy, nowe błędy od poprzedniego wywołania |
| zobaczyć interfejs okna | `editor_ui_tree`: przyciski, pola z wartościami, przełączniki, combo, węzły drzew, karty, menu — każdy element ze ścieżką (`Inspector/Transform/Position[1]`), typem, prostokątem i stanem |
| klikać i pisać | `editor_ui_action`: `click`, `doubleClick`, `rightClick`, `hover` (z dymkiem), `drag`, `scroll`, `type`, `key` (`Ctrl+S`), `select` (opcja combo albo pozycja menu), `setValue`; odpowiada, co się zmieniło (wartość, otwarte i zamknięte okna, pytanie dialogu, nowe błędy) |
| poczekać | `editor_wait`: aż skończą się zadania, pojawi się albo zniknie dialog, pojawi się linia logu, minie N klatek |
| ocenić wygląd | `editor_screenshot` (całe UI albo jedno okno), `view_screenshot` (widok Scena / Gra) |
| okno edytora | `editor_window`: stan, pokaż (bez zabierania fokusu), ukryj, limity klatek, dźwięk |
| testować grę w edytorze | `play_run` (scenariusz akcji i kroków myszy), `play_input`, `play_pointer` (mysz w widoku Gra: kliknięcia w świat, przeciąganie, kółko), `ui_interact` (przycisk, przełącznik, suwak, pole tekstowe, lista rozwijana interfejsu gry po nazwie) |
| testować zbudowaną grę | `game_build` z `run` i `background`: serwer bez okna konsoli, klienci ukryci i wyciszeni; `build_client_status`, `build_client_input`, `build_client_ui`, `build_client_screenshot`, `game_log`, `game_stop` |

Wejście symulowane w trybie Play idzie tą samą drogą co gracza: akcje wejścia, `Input.MousePosition` w C# i interfejs gry (zdarzenia `UiClicked`, `UiValueChanged`, akcje `on`) widzą je bez fokusu okna. Narzędzia z zapisem wyniku (`writeTo`) zapisują JSON do `Library/Automation/` projektu — do raportów i porównań „przed / po”.

## Jak przejąć edytor

- `Engine.Tools editor show --project <folder>` (albo prośba do asystenta o `editor_window show`) pokazuje okno edytora. Od tej chwili możesz z niego normalnie korzystać.
- Gdy okno jest widoczne, a asystent akurat klika, na górze jest pasek **„Asystent AI używa edytora”** z przyciskiem **Stop**. Twoje kliknięcie albo klawisz w oknie edytora zawsze wygrywa: akcja asystenta kończy się błędem „użytkownik używa edytora”, a Ty masz mysz i klawiaturę dla siebie.
- `Engine.Tools editor quit` zamyka edytor asystenta (zmiany sceny zapisuje; `--discard` je porzuca).

## Ograniczenia

- Drzewo widżetów obejmuje to, co jest narysowane: karta schowana za inną nie ma widżetów (`editor_focus_window` wysuwa ją na wierzch), długie listy pokazują tylko widoczne wiersze (asystent przewija).
- Wartości pól są tekstem, który pole pokazuje (np. `-22.9°`); dokładne liczby dają narzędzia sceny.
- Zbudowany klient rysuje poza ekranem tylko z grafiką Vulkan; z WebGPU okno pokazuje się bez zabierania fokusu.
- Po zmianie silnika asystent wywołuje `engine_rebuild`: edytor się zamyka, rusza `build.bat` (w konfiguracji edytora, chyba że poproszono o inną) i edytor uruchamia się ponownie z projektem, dalej w tle. `project_info` edytora, który wrócił, ma `engineRebuild`: czy build przeszedł, a jeśli nie, to błędy kompilatora (działa wtedy poprzedni build). Narzędzie odmawia, gdy działa inny edytor tego samego silnika: build nadpisuje pliki, które tamten trzyma otwarte.
