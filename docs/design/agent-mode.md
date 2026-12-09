# Tryb agenta w tle: edytor bez fokusu, stan UI jako JSON, klikanie przez MCP

Dokument projektowy trybu, w którym asystent AI (przez MCP) pracuje na silniku i go testuje, a użytkownik w tym
czasie robi na komputerze coś innego, np. gra w grę na pełnym ekranie. Edytor nie kradnie fokusu, nie pokazuje
okien, nie gra dźwięków i oszczędza CPU/GPU. Zamiast zrzutów pulpitu agent dostaje stan edytora i drzewo widżetów
jako JSON i klika/pisze w UI edytora oraz gry przez wirtualne wejście, bez prawdziwej myszy i klawiatury. Zrzuty
ekranu zostają do oceny obrazu (renderowanie, wygląd UI).

Każdy etap to osobny commit („Tryb agenta, etap N: …”). Status: sekcja [Postęp](#9-postęp).

---

## 1. Stan wyjściowy (sprawdzony w kodzie)

| Obszar | Co jest | Gdzie |
|---|---|---|
| Serwer MCP | Streamable HTTP na `127.0.0.1:47100` (gdy zajęty: następne 9 portów), plik discovery `<user-dir>/mcp.json` (`url`, `engine`). JSON-RPC bez HTTP: `McpServer::handleMessage` (testy). Tryb read-only i lista wyłączonych narzędzi (okno AI Assistants). | `editor/src/mcp/McpServer.*`, `McpWindow.cpp` |
| Narzędzia | `ToolRegistry` (ok. 140 narzędzi edytora, pakietów i C#). Wywołania z wątku HTTP trafiają do kolejki; `tools_.pump()` w `EditorApp::update` uruchamia je między klatkami. Narzędzie wielo-klatkowe: `ToolCall::defer()` + `ToolReply::finish()`. | `EditorTools.h`, `ToolRegistryImpl.*` |
| Most stdio | `Engine.Tools mcp`: przekazuje stdin/stdout do adresu z `%APPDATA%/MultiEngine/Editor/mcp.json`; bez edytora odpowiada „not running” i co 2 s sprawdza, czy edytor wrócił. Nie umie go uruchomić. | `managed/Engine.Tools/Mcp/StdioBridge.cs` |
| Okno | `main.cpp`: `settings.maximized = true`, po `init` zawsze `window.show()`. `AppWindow` tworzy okno ukryte (`SDL_WINDOW_HIDDEN`) i pokazuje je dopiero w `show()`. Pętla: przy zminimalizowanym oknie `SDL_Delay(16)` i pominięcie `drawUi`/`renderScene`. | `editor/src/main.cpp`, `packages/me.graphics/src/AppWindow.cpp` |
| Klatki | Rysowanie do swapchaina (`VulkanContext::beginFrame/endFrame`: acquire, submit, present). Brak celu offscreen. Limit klatek tylko przez vsync (FIFO); bez fokusu edytor rysuje dalej 60 FPS. Brak obniżania priorytetu procesu. | `VulkanContext.cpp:637-797`, `VulkanWindow.cpp` |
| Zrzuty | `view_screenshot`: kopia celu koloru Scene/Game view po dwóch klatkach. Przy zminimalizowanym oknie narzędzie od razu zwraca błąd, a zadania czekające kończą się timeoutem. Zrzutu całego UI edytora nie ma (obrazy swapchaina nie mają `TRANSFER_SRC`). | `Screenshot.cpp`, `BuiltinToolsProject.cpp:1441` |
| Hooki ImGui | `me_imgui` (imgui.dll, wspólny dla edytora i pakietów) jest kompilowany z `IMGUI_ENABLE_TEST_ENGINE`; `cmake/imgui/ImGuiHooks.cpp` implementuje `ImGuiTestEngineHook_ItemAdd/ItemInfo` i przekazuje je do jednej pary funkcji ustawianej przez `meImGuiSetItemHooks`. Undo używa `ItemInfo` (zawsze włączone: `TestEngineHookItems = true`). | `cmake/imgui/ImGuiHooks.cpp`, `editor/src/Undo.cpp:283` |
| Stan edytora | Brak narzędzia opisującego otwarte okna, modale, popupy i trwające zadania. `editor_focus_window` przełącza kartę ImGui (nie okno systemu). Modale edytora: `drawModals` (`###mUnsaved` itd.), modale pakietów i kodu C# osobno. | `EditorApp.cpp:1503` |
| Gra w trybie Play | `play_input`/`play_run.inputs`: akcje wejścia symulowane bez fokusu (`ClientHost::simulateAction`, `InputState::simulated`, 8 slotów, najstarszy wypada po cichu). Mysz i klawiatura czytane tylko przy fokusie Game view (`InputState::focused`); C# (`Input.Evaluate`) i `me.ui` (`UiWorld::processInput`, C++) bez fokusu nie widzą wskaźnika. `ui_status` tylko czyta. | `core/include/me/core/Input.h`, `ClientHost.cpp:173-212`, `Input.cs:197`, `UiSystem.cpp:665` |
| Zbudowana gra | `runServer`: `ChildProcess::start(..., newConsole = true)` → `CREATE_NEW_CONSOLE` (okno konsoli na wierzchu). `runClient`: zwykłe okno gry (pokazane, z fokusem). Brak kanału automatyzacji w kliencie. | `BuildAndRun.cpp:170-225`, `Platform.cpp:135` |

### 1.1. Miejsca, które mogą ukraść fokus, wyskoczyć albo zablokować pracę

Przeszukane: `SDL_ShowWindow`, `SDL_RaiseWindow`, `SetForegroundWindow`, `ShellExecute`, `MessageBox`,
`SDL_Show*Dialog`, `CREATE_NEW_CONSOLE`, `std::system`, schowek, dźwięki.

| Miejsce | Co robi | Postępowanie w tle |
|---|---|---|
| `main.cpp:119` `window.show()` | pokazuje okno edytora | nie pokazujemy; `editor_window show` na wyraźne polecenie, domyślnie bez aktywacji |
| `AppWindow.cpp` `SDL_MaximizeWindow` | maksymalizacja (na ukrytym oknie odkładana do pokazania) | w tle okno ma stały rozmiar tła, bez maksymalizacji |
| `AppWindow.cpp:211`, `runtime/client/main.cpp:170,264` `SDL_ShowSimpleMessageBox` | okno błędu grafiki (z dźwiękiem systemowym) | `errorDialogs = false` w tle: tylko log i kod wyjścia |
| `CrashHandler.cpp:161` `MessageBoxW(MB_TOPMOST)` | okno „edytor się wysypał” na wierzchu | w tle tylko raport w pliku |
| `EditorApp.cpp:1045-1063` `SDL_ShowOpen*Dialog` | natywne dialogi (otwórz projekt, import, scena, pakiet) | w tle nie otwieramy; akcja agenta dostaje błąd „podaj ścieżkę w argumencie narzędzia …” |
| `me.profiler/editor/ProfilerWindow.cpp:100` | natywny dialog wczytania/zapisu nagrania | to samo (przez `EditorContext::nativeDialogsAllowed()`) |
| `Platform.cpp` `openUrl` (`ShellExecuteW(SW_SHOWNORMAL)`), `revealInFileManager`, `openWithDefaultApp`, `openInScriptEditor` | przeglądarka, Eksplorator, program domyślny, VS Code | w tle nie uruchamiamy; adres/ścieżka idzie do logu i do „zablokowanych akcji” w odpowiedzi narzędzia |
| `BuildAndRun.cpp:228` „Przebuduj edytor ze źródeł” | okno konsoli `start "Multi Engine build"`, czeka na zamknięcie *każdego* `editor.exe` | w tle bez okna konsoli (narzędzie `engine_rebuild`, `BuildTools.cpp`): skrypt czeka na zamknięcie każdego `editor.exe`, buduje do logu i uruchamia edytor ponownie z `--background`; narzędzie odmawia, gdy działa inny edytor |
| `ChildProcess::start(newConsole)` | serwer gry z oknem konsoli | etap 6: `CREATE_NO_WINDOW`, log przechwytywany |
| klient gry (`runClient`) | okno gry na wierzchu | etap 6: `--background` |
| `me.auth.oidc/Managed/OidcProvider.cs:39` `Process.Start(UseShellExecute)` | logowanie w przeglądarce (gra w trybie Play) | w tle (`ME_BACKGROUND=1`) adres tylko do logu |
| git (klonowanie, pull z HTTPS) | Git Credential Manager może pokazać okno logowania | w tle `GIT_TERMINAL_PROMPT=0`, `GCM_INTERACTIVE=Never` w środowisku procesu (dziedziczą dzieci) |
| `ImGui::SetClipboardText` (kopiuj ścieżkę, wartości komponentu, węzły grafów, …) i wklejanie | systemowy schowek użytkownika | w tle i w czasie akcji agenta prywatny schowek ImGui |
| `me.audio` w trybie Play | dźwięk gry | w tle wyciszony (`AudioEngine::setMuted`), do włączenia |
| `gameInput_.applyCursor` / `applyTextInput` (Game view) | tryb względny myszy, IME na oknie | w tle pomijane (prawdziwy kursor nietknięty) |
| dźwięki powiadomień | brak w kodzie (poza dźwiękiem systemowym okien `MessageBox`, wyżej) | — |

`SDL_RaiseWindow`, `SetForegroundWindow`: nie występują. Inne wywołania `CreateProcess` w edytorze
(`launchDetached`, `runCaptured`, `PipeProcess`) już mają `CREATE_NO_WINDOW`.

## 2. Architektura

```
 agent (Claude Code, …)
   │ stdio                      │ HTTP (Streamable)
   ▼                            ▼
 Engine.Tools mcp ──────► editor.exe --background --project P --user-dir U
 (most: editor_start,          │
  wybór instancji po P)        ├─ McpServer ── ToolRegistry ── pump() między klatkami
                               │                  ▲  wake (SDL user event) przy nowym wywołaniu
                               ├─ AgentMode       │
                               │   ├ limit klatek (aktywny / bezczynny), priorytet, cisza
                               │   ├ offscreen: AppWindow → VulkanContext::setOffscreen (bez swapchaina)
                               │   ├ UiRecorder: hooki ImGui + log tekstu ImGui przez 1 klatkę
                               │   ├ AgentInput: zdarzenia ImGuiIO przez N klatek, filtr prawdziwych zdarzeń
                               │   └ prywatny schowek, blokada dialogów / przeglądarki
                               └─ tryb Play: ClientHost (akcje, wskaźnik, klawiatura symulowane) → C# / me.ui
                                             zbudowany klient --background --automation → build_client_*
```

### 2.1. Tryby okna

| Tryb | Okno systemu | Rysowanie | Wejście ImGui |
|---|---|---|---|
| zwykły (bez zmian) | pokazane, zmaksymalizowane | swapchain, vsync | prawdziwe zdarzenia SDL |
| zwykły, zminimalizowany | zminimalizowane | nic — chyba że czeka zapytanie MCP potrzebujące klatki: wtedy offscreen w ostatnim rozmiarze okna | — |
| tło (`--background`) | ukryte, nigdy nie aktywowane | offscreen w stałym rozmiarze (`--background-size`, domyślnie 1920×1080), bez prezentacji | tylko wirtualne (agent) |
| tło, pokazane (`editor_window show`) | pokazane bez aktywacji (`SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN=0`) | swapchain, limit klatek tła | prawdziwe; akcja agenta przerywana, gdy użytkownik zaczyna używać okna |

Offscreen to obraz o formacie swapchaina (ImGui ma potoki pod ten format) z `COLOR_ATTACHMENT | TRANSFER_SRC`;
`VulkanContext::beginFrame` w trybie offscreen pomija acquire, `endFrame` wysyła bez semaforów i bez present.
Ten sam obraz służy `editor_screenshot` także w trybie zwykłym: jedna klatka jest wtedy rysowana offscreen
(niepokazana; na ekranie zostaje poprzednia).

### 2.2. Limit klatek i zasoby

- W tle: `activeFps` (domyślnie 30) gdy działa tryb Play, akcja agenta, zadanie edytora albo czeka wywołanie
  narzędzia; inaczej `idleFps` (domyślnie 8). Flagi `--background-fps <aktywny>[:<bezczynny>]`, ustawienie w
  Preferences > AI Assistants. Pętla nie śpi „na ślepo”: czeka na zdarzenie SDL z limitem czasu, a rejestr narzędzi
  budzi ją zdarzeniem użytkownika SDL, gdy przychodzi wywołanie, więc odpowiedź nie czeka na następną klatkę.
- Symulacja gry ma własny stały krok (serwer: `tickRate`, klient: komendy 60 Hz z akumulatorem); `dt` klatki edytora
  jest obcinany do 0,1 s, dlatego w trybie Play obowiązuje `activeFps` ≥ 10.
- Priorytet: `BELOW_NORMAL_PRIORITY_CLASS` (Windows). Procesy potomne (`dotnet build`, kompilator shaderów, serwer i
  klient gry) dziedziczą tę klasę automatycznie (`CreateProcess` bez flagi priorytetu przy rodzicu BELOW_NORMAL).
  Opcjonalnie `--eco` = EcoQoS (`ProcessPowerThrottling`, `PROCESS_POWER_THROTTLING_EXECUTION_SPEED`): Windows 11
  przenosi wątki na rdzenie energooszczędne i obniża zegar; build skryptów trwa wtedy wyraźnie dłużej, więc
  domyślnie wyłączone.
- GPU: `--gpu=auto|integrated|discrete` (`ContextSettings::gpuPreference`) — w laptopie z dwiema kartami edytor w
  tle może rysować na zintegrowanej i nie zabierać dedykowanej grze użytkownika.

### 2.3. Drzewo widżetów (`editor_ui_tree`)

Biblioteka Dear ImGui Test Engine ma własną licencję (darmowa tylko dla części zastosowań) — **nie dołączamy jej**.
Hooki z rdzenia ImGui (`IMGUI_ENABLE_TEST_ENGINE`) są już w `ImGuiHooks.cpp`; dokładamy drugą, niezależną od undo
parę funkcji („obserwator”), ustawianą tylko na czas nagrania. Hooki są w imgui.dll, więc obejmują okna edytora,
pakietów i C# (Editor API) bez rejestracji.

Nagranie trwa jedną pełną klatkę (`beginUiFrame` → koniec `drawUi`):

- `ItemAdd(id, bb)` — każdy element z ID: okno (`CurrentWindow`), prostokąt, flagi elementu (wyłączony), głębokość
  stosu ID; rodzic = węzeł drzewa / karta, której ID jest na szczycie stosu ID okna (TreePush i BeginTabItem
  wkładają ID węzła), sekcja = ostatni nagłówek (`CollapsingHeader`) w tym oknie.
- `ItemInfo(id, label, flags)` — etykieta i stan: `Checkable/Checked`, `Openable/Opened`, `Inputable`, `Edited`.
- Tekst: na czas klatki włączony jest log ImGui do bufora (`LogToBuffer(0)`: głębokość 0, więc log niczego nie
  rozwija). Każdy narysowany tekst trafia do `g.LogBuffer`; tekst między dwoma kolejnymi elementami należy do
  wcześniejszego. Z tego biorą się wartości pól (drag/slider/input: tekst przed etykietą), podgląd combo i teksty
  modali („Zapisać zmiany?”). Ograniczenie: tekst statyczny narysowany zaraz po elemencie dokleja się do niego.
- Typ elementu z flag i okna: `checkbox`, `menuItem` (element z flagą Checkable w oknie menu), `menu`
  (Openable w pasku menu / menu), `treeNode`, `tab` (element karty w `CurrentTabBar`), `field` (Inputable: input,
  drag, slider), `option` (element w popupie combo), `button` (pozostałe z etykietą: przycisk, selectable, radio,
  link), `item` (tylko ID i prostokąt: combo, obraz, własny widżet).
- Ścieżka: `Okno/Sekcja/…/Etykieta` (etykieta bez części `##`), plus `id` (hex ID ImGui). ID jest stabilne między
  klatkami (hasz etykiet i `PushID`), ścieżka jest czytelna; akcje przyjmują jedno albo drugie.

### 2.4. Wirtualne wejście (`editor_ui_action`)

Akcja to lista kroków po jednym na klatkę, wykonywana w `update()` przed `NewFrame`: `AddMousePosEvent`, (klatka)
sprawdzenie, czy cel jest pod kursorem (`HoveredId`), `AddMouseButtonEvent(down)`, (klatka) `up`, (1–2 klatki)
zebranie zmian. Klawisze: `AddKeyEvent` z modyfikatorami (`ImGuiMod_Ctrl` …), tekst: `AddInputCharactersUTF8`.
`setValue`: dwuklik (Ctrl+klik dla slidera/draga) aktywuje edycję tekstu, Ctrl+A, wpisanie, Enter.

Prawdziwe zdarzenia myszy/klawiatury SDL w czasie akcji nie trafiają do ImGui (`AppWindow::setEventFilter`). W tle
zawsze. W oknie widocznym ruch myszy, klik albo klawisz użytkownika kończy akcję błędem „użytkownik używa
edytora” i oddaje mu wejście; pasek „Agent AI steruje edytorem” (z przyciskiem Zatrzymaj) jest widoczny w czasie
akcji i 3 s po niej.

Odpowiedź akcji: czy cel znaleziono i był aktywny, oraz różnica stanu: nowe/zamknięte popupy i okna, wartość
elementu przed/po, nowe błędy w konsoli, zablokowane działania (dialog pliku, przeglądarka).

### 2.5. Wskaźnik i UI w grze

`InputState` dostaje pole `simulatedDevices` (bity: wskaźnik, klawiatura). `ClientHost` trzyma kolejkę kroków
wskaźnika (pozycja w jednostkach widoku, przyciski, kółko, w czasie klienta) i przed każdą klatką klienta wpisuje
je do pól `mouse*` jego `InputState` oraz ustawia bit. C# (`Input`) i `me.ui` (`UiWorld::processInput`) czytają
mysz, gdy `focused || bit wskaźnika`, klawiaturę, gdy `focused || bit klawiatury`. Dzięki temu działa i UI, i kod
gry (click-to-move: ekran → świat), bez fokusu Game view.

`ui_interact` (pakiet me.ui) zamienia polecenie na kroki wskaźnika/klawiatury (klik w środek elementu, przeciągnięcie
suwaka do wartości, focus + wpisanie tekstu + Enter, wybór opcji dropdownu), więc przechodzi tą samą ścieżką co
prawdziwe kliknięcie (`processInput` → akcje elementu → EventBus, bindingi).

Sloty akcji: 8 jednocześnie trzymanych akcji wystarcza na typowe scenariusze (ruch, skok, sprint, atak,
celowanie, interakcja); przepełnienie nie jest już ciche — `play_input` zwraca błąd z listą trzymanych akcji.

### 2.6. Zbudowana gra

Serwer dedykowany: `CREATE_NO_WINDOW`, stdout/stderr przez potok do bufora w edytorze (`game_log`). Klient:
`--background` (jak edytor: okno ukryte, offscreen, limit klatek, wyciszenie, niższy priorytet) i
`--automation <plik discovery>`: serwer HTTP na `127.0.0.1:0` z tokenem (plik discovery z portem i tokenem w
`Saved/`), JSON: `status`, `input`, `pointer`, `ui_status`, `ui_interact`, `screenshot`, `log`. Edytor udostępnia to
jako narzędzia `build_client_*`. Kanał jest w każdym buildzie klienta, ale bez flagi nie otwiera niczego (koszt:
jedno sprawdzenie argumentu); gra wydana bez flagi nie słucha na żadnym porcie.

### 2.7. Uruchamianie przez MCP i wiele instancji

- Edytor zapisuje, oprócz `<user-dir>/mcp.json`, plik instancji `%APPDATA%/MultiEngine/Editor/instances/<pid>.json`
  (`url`, `pid`, `project`, `background`, `userDir`). Most wybiera instancję z danym projektem (`--project` mostu albo
  projekt z `editor_start`), w przeciwnym razie zwykły edytor użytkownika (`mcp.json`), w ostateczności najnowszą
  osiągalną instancję. Pliki martwych procesów są usuwane.
- Edytor w tle: port automatyczny (`0`), domyślnie osobny katalog użytkownika
  `%APPDATA%/MultiEngine/Editor/agent/<hasz ścieżki projektu>` (układ okien i ustawienia użytkownika nietknięte).
- Blokada projektu: `Library/editor.lock` otwarty na wyłączność na czas pracy (system zwalnia go po awarii). Drugi
  edytor dostaje czytelny błąd z PID-em i trybem pierwszego.
- `editor_start` (most) i `Engine.Tools editor start --background --project <ścieżka>`.

## 3. Narzędzia (nowe i zmienione)

| Narzędzie | Argumenty | Zwraca | Read-only |
|---|---|---|---|
| `editor_window` | `action`: `status` \| `show` \| `hide` \| `restore` \| `minimize`; `activate` (bool, dom. false); `idleFps`, `activeFps`; `muted` | tryb okna, rozmiar, limity klatek, wyciszenie | nie |
| `editor_state` | `writeTo` | tryb okna, projekt, scena + niezapisane, zaznaczenie, Play, okna/karty (widoczne na wierzchu), modale i popupy (tytuł, tekst, przyciski), zadania z postępem, ostatnie ostrzeżenia/błędy, liczba nowych błędów od poprzedniego wywołania | tak |
| `editor_ui_tree` | `window` (tytuł albo id), `maxDepth`, `maxItems`, `visibleOnly`, `writeTo` | okna z elementami: `path`, `id`, `type`, `label`, `rect`, `value`, `checked`, `open`, `disabled`, `hovered`, `active` | tak |
| `editor_screenshot` | `window` (opcjonalnie), `maxWidth` | PNG całego UI albo wycięte okno | tak |
| `editor_wait` | `until`: `tasksDone` \| `popupOpen` \| `popupClosed` \| `log` \| `frames`; `text`, `frames`, `timeoutSeconds` | co zaszło, czas, stan | tak |
| `editor_ui_action` | `action`: `click` \| `doubleClick` \| `rightClick` \| `hover` \| `drag` \| `scroll` \| `type` \| `key` \| `select` \| `setValue`; cel: `target` (ścieżka/ID/etykieta) albo `x`,`y` (piksele UI); `to` / `toX`,`toY` (drag), `text`, `keys` (`Ctrl+S`; przy `scroll` i `drag`: modyfikatory trzymane w trakcie, np. `Ctrl`, `Shift`), `option`, `value`, `dy` | znaleziony cel, czy aktywny, zmiany (popupy, okna, wartość, błędy, zablokowane działania) | nie |
| `play_pointer` | `client`, `x`,`y` (0..1 albo `pixels: true`), `action`: `move` \| `click` \| `down` \| `up` \| `drag` \| `scroll`; `button`, `toX`,`toY`, `seconds`, `wheel` | wykonany krok, pozycja | nie |
| `play_run.inputs` | kroki z `pointer: {...}` obok akcji | jak dotąd | nie |
| `ui_interact` | `element` (nazwa/ścieżka z `ui_status`), `entity`, `client`, `action`: `click` \| `toggle` \| `setValue` \| `setText` \| `select` \| `focus` \| `navigate`; `value`, `text`, `option`, `direction`, `submit` | stan elementu po akcji, zdarzenia UI (UiClicked …) | nie |
| `game_build` | `background` (dom. true, gdy edytor w tle) | jak dotąd + procesy | nie |
| `game_log` | `process`, `lines` | log serwera/klientów zbudowanej gry | tak |
| `build_client_status`, `build_client_input`, `build_client_pointer`, `build_client_ui`, `build_client_screenshot` | `client` + jak odpowiedniki w Play | | |
| most: `editor_start` | `project`, `background` (dom. true), `userDir` | instancja, adres, czas startu | nie |

Wszystkie z `writeTo` zapisują wynik jako JSON w `Library/Automation/` (ścieżka względna, bez wychodzenia poza
folder). Akcje respektują tryb read-only serwera (niedostępne) i listę wyłączonych narzędzi.

## 4. Decyzje

1. **Offscreen w `VulkanContext`, nie osobny renderer.** ImGui ma potoki pod format swapchaina; obraz offscreen o tym
   samym formacie pozwala użyć tej samej ścieżki rysowania bez drugiej inicjalizacji backendu. WebGPU (tylko klienci
   gier) nie ma offscreen — `--background` klienta na WebGPU pokazuje okno bez aktywacji (otwarte sprawy).
2. **Okno SDL zostaje** (ukryte), bo SDL3 i backend ImGui potrzebują okna (zdarzenia, DPI, IME). Edytor zupełnie bez
   okna — poza zakresem.
3. **Tekst przez log ImGui** zamiast łatania źródeł ImGui: log jest częścią publicznego (wewnętrznego) API, działa
   dla każdego widżetu, a włączony jest tylko w klatce nagrania.
4. **Wirtualne wejście przez kolejkę `ImGuiIO`**, nie przez `SDL_PushEvent`: nie dotyka kursora systemu, nie
   wymaga fokusu i nie miesza się ze stanem klawiatury SDL.
5. **„Użytkownik wygrywa”**: w oknie widocznym pierwsze prawdziwe zdarzenie wejścia przerywa akcję agenta.
6. **Kanał automatyzacji klienta tylko na flagę**, w każdym buildzie (deweloperskim i wydaniowym): bez flagi nie ma
   gniazda ani wątku; z flagą słucha tylko `127.0.0.1` i wymaga tokenu z pliku. Osobny wariant builda
   „deweloperski” nie istnieje dziś w silniku; jego dodanie opisane w otwartych sprawach.
7. **Blokada projektu** dotyczy też trybu zwykłego (dwa zwykłe edytory na jednym projekcie też się psuły: `Library/`,
   autosave), komunikat mówi, który proces trzyma projekt.

## 4a. Etapy

| Etap | Zakres |
|---|---|
| 0 | rozpoznanie, ten dokument |
| 1 | `--background`, offscreen, limit klatek, priorytet, GPU, cisza, brak okien, prywatny schowek, `editor_window` |
| 2 | `editor_start` w moście, `Engine.Tools editor start`, osobny user-dir, port automatyczny, pliki instancji, blokada projektu |
| 3 | `editor_state`, `editor_ui_tree`, `editor_screenshot`, `editor_wait`, `writeTo` |
| 4 | `editor_ui_action`, filtr zdarzeń, pasek agenta, odpowiedź ze zmianami |
| 5 | `play_pointer`, wskaźnik/klawiatura w `InputState`, `ui_interact`, sloty |
| 6 | serwer bez konsoli + `game_log`, klient `--background --automation`, `build_client_*` |
| 7 | `--self-test agent` w `build.bat test`, pomiary, instrukcje MCP, dokumentacja PL/EN |

## 5. Pomiary

Windows 11, RTX 3070, build Debug, projekt z szablonu (scena z kamerą i dokumentem UI), 10 s na pomiar; CPU to procent
jednego rdzenia procesu edytora (`TotalProcessorTime`), FPS i czasy z `performance_stats`.

| Edytor | FPS | CPU (1 rdzeń) | CPU wątku głównego / klatkę | GPU / klatkę |
|---|---|---|---|---|
| zwykły, okno na ekranie z fokusem, bezczynny (2560×1369) | 196 | 84,7% | 3,9 ms | 0,55 ms |
| w tle, bezczynny (1920×1080 offscreen) | 8,1 | 7,3% | (czeka) | 2,3 ms |
| w tle, tryb Play, 1 klient | 29,3 | 17,8% | (czeka) | 2,3 ms |
| zbudowany klient `--background` | 29 (limit 30) | — | — | — |

- Edytor w tle zużywa około 12× mniej CPU niż zwykły w bezczynności; w trybie Play limit 30 klatek trzyma grę płynną dla
  narzędzi. Czas GPU jednej klatki w tle jest większy niż na ekranie, bo przy 8 klatkach na sekundę karta schodzi
  z zegarami (mniej klatek, każda wolniej) — łączny czas GPU na sekundę jest ok. 5× mniejszy.
- Self-test (`--self-test agent`) sprawdza limit: 16 klatek w 2 s bezczynności przy limicie 8 FPS.
- Tryb zwykły: wszystkie nowe rzeczy na klatkę są stałe i tanie (`planFrame`: kilka flag okna; hooki ImGui: jeden
  dodatkowy test wskaźnika obserwatora na element, który i tak przechodził przez hook undo; `ui::logItemText`: jeden
  test `LogEnabled`; `UiRecorder::beginFrame`: test pustej kolejki). Pomiar A/B ze stanem sprzed zmian w Release
  nie został zrobiony (otwarte sprawy).

## 6. Jak to jest zrobione (etapy 1–2)

- `VulkanContext::setOffscreen(on, w, h)`: obraz `rhi::Texture` w formacie swapchaina (`ColorAttachment |
  TransferSrc | Sampled`), `beginFrame` bez acquire, `endFrame` z barierą do `TRANSFER_SRC` i `vkQueueSubmit` bez
  semaforów; `readOffscreen` kopiuje go do RGBA8. Interfejs `WindowBackend::setOffscreen/readOffscreen` (WebGPU:
  domyślnie „nie umiem”). `AppWindow::setOffscreen(on, w, h, scale)` nadpisuje `io.DisplaySize` po
  `ImGui_ImplSDL3_NewFrame`, więc ImGui układa UI dla rozmiaru tła także przy ukrytym oknie.
- `EditorApp::planFrame()` (AgentMode.cpp) przed każdą klatką: okno czy offscreen, blokady (dialogi, programy
  zewnętrzne, schowek) i limit klatek; `waitForWork()` czeka na `condition_variable`, którą budzi
  `EditorToolRegistry::setWake` przy każdym wywołaniu narzędzia na wątek główny.
- `--background`: `lowerProcessPriority` (BELOW_NORMAL, `--eco`: EcoQoS), `suppressErrorDialogs` (`SetErrorMode`,
  asserty CRT na stderr — w Debug assert VMA otwierał okno i wieszał zamykanie), `ME_BACKGROUND=1`,
  `GIT_TERMINAL_PROMPT=0`, `GCM_INTERACTIVE=Never`; `AppWindowSettings::errorDialogs = false`;
  `setCrashMessageQuiet(true)`; `ImGuiConfigFlags_NoMouseCursorChange`.
- Dźwięk: `AudioEngine::setMuted` (głośność silnika miniaudio 0, urządzenie działa dalej), pakiet me.audio pyta
  `EditorContext::audioMuted()` co klatkę.
- Dialogi: `EditorContext::nativeDialogsAllowed()` / `blockedAction()`; `showOpenDialog` edytora i dialog Profilera
  zamiast okna zapisują, czego nie otwarto i czym to zastąpić (narzędzie z argumentem ścieżki). `openUrl`,
  `revealInFileManager`, `openWithDefaultApp`, `openInScriptEditor`: `setExternalWindowsBlocked`.
- Etap 2: `FileLock` (`Library/editor.lock`, `FILE_FLAG_DELETE_ON_CLOSE` / `flock`) przed otwarciem projektu;
  `McpServer::setDiscoveryFiles` zapisuje `mcp.json` i `instances/<pid>.json` (z projektem, trybem, katalogiem
  użytkownika; podmiana pliku przez rename); w tle port 0. `Engine.Tools`: `EditorInstances` (lista, wybór po
  projekcie, start z czekaniem na plik instancji, log edytora czytany asynchronicznie, żeby pełny potok go nie
  zatrzymał), `StdioBridge` (`--project`, `editor_start` zawsze na liście), `editor start|list`.

## 7. Jak to jest zrobione (etapy 3–4)

- `UiRecorder` (editor/src/UiRecorder.*): na żądanie nagrywa jedną klatkę. W `beginUiFrame` (zaraz po `NewFrame`)
  ustawia obserwatora hooków (`meImGuiSetItemObserver`, druga para w `ImGuiHooks.cpp`, niezależna od undo) i włącza
  `ImGui::LogToBuffer(0)`; w `endUiFrame` (przed `Render`) wyłącza oba i składa wynik. Bez żądania: zero pracy (jedno
  porównanie wskaźnika na element, jak dotąd dla undo).
- Typy z flag statusu i dekoracji logu ImGui: `[...]` przycisk, `[x]`/`[ ]` checkbox, `(x)` radio, `{...}` pole lub
  combo (wartość), `>...` węzeł drzewa, `###...###` nagłówek, `/...\` karta; okno `##Menu_*` / `##Combo_*` /
  popup / modal z flag okna. Otwierający popup: `ImGuiPopupData::PopupId` (menu i menu kontekstowe mają id elementu,
  combo `ImHashStr("##ComboPopup", 0, id)`).
- Etykiety: część widoczna etykiety ImGui; w siatce właściwości (`ui::propertyRow`) etykieta wiersza z serwisu undo
  (`ui::undoRowLabelNow()`, kolumna wartości tabeli) z indeksem `[0]`, `[1]`… dla kilku pól w wierszu; potem tekst
  z logu; na końcu ukryta część `##nazwa`. Widżety rysujące tekst przez `ImDrawList` (`ui::iconButton`, `ui::button`,
  `toolbarDropdown`, `sectionHeader`, wiersze Hierarchii, kafelki okna Project, wybór assetu) wpisują swoją etykietę do
  logu przez `ui::logItemText` (działa tylko w klatce nagrania).
- Rodzic: węzeł/karta, której id jest na szczycie stosu id (ImGui wkłada id otwartego węzła przed raportem), inaczej
  ostatni otwarty nagłówek w oknie aż do nagłówka na tym samym poziomie lub elementu płycej na stosie id.
- Tekst modalu: tekst narysowany po elemencie paska tytułu trafia do okna (`text`).
- `editor_ui_action` (AgentInput.cpp): kolejka operacji, jedna na klatkę (`AgentService::uiFrames`), nagrania asynchroniczne. `scroll` i `drag` przyjmują `keys` z samymi modyfikatorami (Ctrl + kółko powiększa oś czasu, Shift + przeciąganie omija przyciąganie): tak sprawdza się skróty wspólnej osi czasu.
  Ruch, wciśnięcie i puszczenie w osobnych klatkach; `AppWindow::setBeforeNewFrame` ponawia pozycję wirtualnej myszy
  po `ImGui_ImplSDL3_NewFrame` (backend przy oknie z fokusem i myszą poza nim dokłada globalną pozycję).
  `hovered` sprawdzane dwa razy (widżety `AllowOverlap` dostają hover klatkę później), a gdy cel nie dostał myszy —
  `mouseWasOver`: okno, które go przykrywa. `setValue` pola: Ctrl+klik (drag/slider przyjmują wtedy tekst), Ctrl+A,
  tekst, Enter. `select`: klik, nagranie otwartej listy, klik w opcję (brak opcji: Escape i lista opcji w błędzie).
- Filtr zdarzeń `AppWindow::setUiEventFilter`: w czasie akcji ruch prawdziwej myszy nie dochodzi do ImGui; klik,
  klawisz, kółko lub tekst użytkownika kończą akcję błędem i przechodzą dalej. Pasek „Asystent AI używa edytora”
  z przyciskiem Stop — tylko przy oknie na ekranie, w czasie akcji i 3 s po niej.
- W czasie akcji: prywatny schowek i blokada natywnych dialogów także w trybie zwykłym (agent nie obsłuży dialogu
  systemowego; odpowiedź mówi, czego nie otwarto i czym to zastąpić).

## 7a. Jak to jest zrobione (etapy 5–6)

- `InputState::simulatedDevices` (bity `kSimulatedPointer`, `kSimulatedKeyboard`; rozmiar 2236 → 2240, lustro C#
  `NativeInput.SimulatedDevices`). `ClientHost::queueSimulated` trzyma kolejkę kroków (`Move`, `Button`, `Wheel`, `Key`,
  `Text`, `Wait`, `Release`), `update()` wykonuje jeden na klatkę, `writeSimulated` (przy każdym `input()`) nadpisuje pola
  myszy / klawiszy wartościami symulowanymi; `Release` daje zbocza puszczenia, a klatkę później oddaje urządzenia graczowi.
- Odbiorcy: C# `Input.Update` traktuje `simulatedDevices != 0` jak fokus (urządzenia mają wtedy tylko wartości
  symulowane), `UiWorld::processInput` czyta wskaźnik przy `focused || bit wskaźnika`, klawisze przy `focused || bit
  klawiatury`.
- `play_pointer` / `play_run.inputs[].pointer` (editor), `ui_interact` (me.ui editor): punkt elementu = `Doc::origin +
  rect * Doc::scale` razy `UiWorld::inputScale()`. Suwak: jedno wciśnięcie, potem do dwóch korekt, gdy wartość odbiega
  o więcej niż 1% zakresu (uchwyt suwaka przesuwa trafienie). `UiWorld::signalLog` (ostatnie 64 sygnały) mówi, jakie
  zdarzenia UI poszły do gry.
- Zbudowana gra: `ChildProcess::start(..., onLine)` — bez okna (`CREATE_NO_WINDOW`), stdout/stderr linia po linii do
  bufora (serwer: `game_log`). Klient: `--background` (`prepareBackgroundProcess`: BELOW_NORMAL, `SetErrorMode`,
  `ME_BACKGROUND=1`; okno nie jest pokazywane, `AppWindow::setOffscreen`, limit klatek, `input.focused = 0`, bez kursora i IME
  systemu), `--log-file`, `--automation <plik>` (`runtime/client/Automation.*`: `HttpServer` na `127.0.0.1:0`, token z
  pliku, żądania wykonywane na wątku głównym między klatkami, zrzut po klatce). Operacje pakietów:
  `ClientAutomation.h` (me.netcode) — me.ui rejestruje `ui_status`, `ui_interact`, `ui_events`.
- `AudioEngine` startuje wyciszony, gdy `ME_BACKGROUND=1` (edytor i tak ustawia wyciszenie co klatkę). OIDC w tle loguje
  adres logowania zamiast otwierać przeglądarkę.
- Decyzja o kanale automatyzacji: jest w każdym buildzie klienta, ale bez `--automation` nie ma gniazda ani wątku (jedno
  porównanie argumentu przy starcie). Silnik nie ma dziś osobnego wariantu „development build”; gdy powstanie, kanał
  powinien przejść tylko tam (otwarte sprawy).

## 8. Otwarte sprawy

- **WebGPU bez offscreen.** `WindowBackend::setOffscreen` jest tylko w backendzie Vulkan. Klient gry na WebGPU z
  `--background` (etap 6) pokazuje okno bez aktywacji zamiast rysować poza ekranem. Propozycja: tekstura docelowa
  w `me.graphics.webgpu` analogicznie do Vulkan (Dawn ma `wgpu::Texture` z `RenderAttachment | CopySrc`).
- **Zrzut UI przy widocznym oknie** (`editor_screenshot`, etap 3) rysuje jedną klatkę offscreen w rozmiarze okna —
  ta klatka nie trafia na ekran (na ekranie zostaje poprzednia). Niewidoczne dla użytkownika przy 60 FPS.
- **„Przebuduj edytor ze źródeł”** czeka na zamknięcie każdego `editor.exe`, bo build nadpisuje pliki, które trzyma
  też edytor agenta. Dlatego `engine_rebuild` (i przycisk w Narzędzia → Narzędzia budowania) odmawia, gdy działa inny
  edytor. Propozycja na później: build do osobnego katalogu i podmiana po zamknięciu.
- **Katalog użytkownika agenta** dostaje kopię `settings.json` użytkownika przy pierwszym starcie (język, edytor
  kodu); później się rozjeżdżają. Układ okien jest zawsze osobny.
- **Limit klatek bez fokusu w trybie zwykłym** (Preferences > AI Assistants > Tryb w tle) jest opcją, domyślnie
  wyłączoną — tryb zwykły bez zmian.
- **Kanał automatyzacji w buildach wydaniowych.** Bez flagi nic nie słucha, ale kod jest w każdym kliencie. Propozycja:
  wariant „development build” w Build Settings (jak `--frame-capture` / remote profiler) i kanał tylko tam.
- **`select` w zbudowanym kliencie** to dwa wywołania endpointu (otwarcie listy, potem opcja), bo prostokąt listy jest
  znany dopiero po jej otwarciu; `build_client_ui` robi to sam. W edytorze `ui_interact` czeka na otwarcie w jednej akcji.
- **Fokus Game view w edytorze w tle**: po `play_start` karta Game ma fokus ImGui (`gameFocused_`), więc gra widzi
  `HasFocus = true`; prawdziwe zdarzenia i tak nie przychodzą do ukrytego okna. Narzędzia nie zależą od tego (bity
  symulacji).
- **Log klienta** bez `--log-file` idzie do wspólnego `client.log` w folderze builda (dwa klienty piszą do jednego
  pliku — stan sprzed tej zmiany). Klienci uruchamiani z edytora w tle dostają osobne pliki.
- **Granice sekcji w drzewie widżetów** są heurystyką (ImGui nie zna końca treści nagłówka bez `TreePush`): element
  narysowany po ostatniej sekcji okna na tym samym poziomie stosu id dostaje ją w ścieżce (np. `Inspector/Camera/Add
  Component`). Akcje działają (cel jest jednoznaczny), myli się tylko opis. Propozycja: `ui::endSection()` w miejscach,
  gdzie treść nagłówka się kończy.
- **Wartości pól** pochodzą z tekstu, który pole narysowało (np. `0.000`, `-22.9°`): sformatowane, nie surowa liczba.
  Surowe wartości komponentów dają narzędzia sceny (`scene_get_entity`).
- **Listy z `ImGuiListClipper`** nagrywają tylko widoczne wiersze (reszta nie jest rysowana): agent przewija (`scroll`).
- **Combo bez etykiety ImGui** (`BeginCombo` nie raportuje etykiety) dostaje ją z tekstu albo z wiersza właściwości.
- **Okna pływające zasłaniające cel**: akcja kliknie w okno na wierzchu; odpowiedź mówi to (`hovered: false`,
  `mouseWasOver`). Agent może przesunąć je (`drag` paska tytułu) albo zamknąć.
- **Pomiar A/B czasu klatki trybu zwykłego** (przed / po tych zmianach, Release, ta sama scena) nie został zrobiony: wymaga
  drugiego pełnego builda starszej wersji. Uzasadnienie braku regresji jest analityczne (sekcja 5); do potwierdzenia
  przy następnym pomiarze wydajności edytora.
- Poza zakresem: nagrywanie makr/testów UI z ręcznych działań użytkownika i odtwarzanie ich jako testów regresji;
  edytor całkowicie bez okna SDL; sterowanie innymi programami poza silnikiem.

## 9. Postęp

| Etap | Stan |
|---|---|
| 0 | gotowe |
| 1 | gotowe: `--background`, offscreen, limit klatek (zmierzone w Debug: 7,9 FPS bezczynnie przy limicie 8, GPU 0,8 ms/klatkę), priorytet BelowNormal, `--eco`, `--gpu`, cisza, blokady okien, prywatny schowek, `editor_window` |
| 2 | gotowe: `editor_start` w moście, `Engine.Tools editor start/list`, katalog użytkownika agenta per projekt, port automatyczny, pliki instancji, blokada projektu z PID-em i adresem MCP właściciela |
| 3 | gotowe: `editor_state`, `editor_ui_tree`, `editor_screenshot` (całe UI / okno, offscreen), `editor_wait`, `writeTo` |
| 4 | gotowe: `editor_ui_action` (click, doubleClick, rightClick, hover z tooltipem, drag, scroll, type, key, select, setValue), filtr wejścia użytkownika, pasek agenta |
| 5 | gotowe: `InputState::simulatedDevices`, `ClientHost::queueSimulated`, `play_pointer`, wskaźnik w `play_run.inputs`, `ui_interact` (click, toggle, setValue z korektą, setText, select, focus, navigate), błąd zamiast cichego wypchnięcia przy 8 akcjach |
| 6 | gotowe: serwer bez konsoli z logiem (`game_log`), klient `--background --automation --log-file`, `build_client_status/input/ui/screenshot`, `game_build(background)`, `game_stop` |
| 7 | gotowe: `--self-test agent` w `build.bat test` (12 sprawdzeń przez `McpServer::handleMessage`), pomiary, instrukcje MCP i prompt `work_in_background`, `Engine.Tools editor show/quit`, dokumentacja PL/EN „Praca z asystentem AI w tle” |
