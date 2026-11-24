# Prekompilacja shaderów: trwała pamięć podręczna pipeline'ów i rozgrzewanie

Dokument projektowy i dziennik prac. Strony pakietów: `me.graphics` (RHI, pamięć podręczna, wątki kompilacji) i `me.render.universal` (rozgrzewanie, polityki, C# API).

## 1. Problem (sprawdzony w kodzie)

- Shadery silnika, Shader Graph i VFX Graph są kompilowane do SPIR-V / WGSL wcześniej (slangc przy budowaniu albo w edytorze). W grze Slang nie działa i nie jest źródłem przycinek.
- Przycinki biorą się z kompilacji SPIR-V do kodu maszynowego GPU w sterowniku, w `vkCreateGraphicsPipelines` / `vkCreateComputePipelines`:
  - pipeline'y powstają leniwie, w trakcie budowania klatki, na wątku renderera: `SceneRenderer::pipelineFor` (warianty: format koloru/głębi, depth test/write, cull, MSAA), `shadowPipelineFor`, `prepassPipelineFor`, `createShaderPipeline` (główny pipeline shadera przy pierwszym użyciu materiału), oraz moduły z mapami pipeline'ów według formatu / klucza: `Sky` (`backgroundPipeline`, `compositePipeline`), `Fog::applyPipeline`, `Clouds::applyPipeline`, `PostProcess` (`graphicsPipeline(entry, format, depth, writeColor)`, `computePipeline(entry)` — używane też przez `Sky`, `ScreenEffects`, `ScreenSpaceGI`, teren i wodę), `ScreenEffects::screenPipeline`, `ScreenSpaceGI::pipeline`, `Vfx` (jądra przy starcie, `init`/`update` każdego efektu przy jego wczytaniu), `TerrainRenderer::pipeline(kind, color, depth, samples, depthClamp)`, `Water::surfacePipeline` / `underwaterPipeline`, `TexturePreview` (profiler);
  - `VulkanContext` przekazywał `VK_NULL_HANDLE` jako `VkPipelineCache`, więc nic nie przetrwało między uruchomieniami (maskowała to pamięć sterownika).
- Otwarta sprawa nr 2 w [editor-fixes-2026-11.md](editor-fixes-2026-11.md) (pierwsza klatka 140 ms) dotyczy tego samego.

Kodu maszynowego GPU nie da się zrobić przy budowaniu gry (zależy od GPU i sterownika gracza), więc „prekompilacja” to: utworzenie potrzebnych pipeline'ów u gracza, zanim będą potrzebne, na wątkach roboczych, plus trwały zapis wyniku.

## 2. Co pokazało rozpoznanie (różnice wobec planu)

1. **Jedno miejsce tworzenia już jest.** Każdy pipeline w silniku (wszystkie moduły, teren, woda, VFX, podglądy) powstaje przez niewirtualne `rhi::Device::createGraphicsPipeline` / `createComputePipeline` (`RhiDebug.cpp`), które prowadzą rejestr debugowania. Tam trafiają klucz, statystyki, strefa profilera, ostrzeżenia i tryb tworzenia — bez zmian w modułach. Nowy moduł jest objęty automatycznie. Nie robimy osobnego `getOrCreate(key, desc)` z drugą mapą: leniwe mapy modułów zostają (to one dają O(1) w gorącej ścieżce), a ich tworzenie i tak idzie przez to jedno miejsce.
2. **Moduły niszczą moduły shaderów zaraz po utworzeniu pipeline'u** (`SceneRenderer::pipelineFor` itd.). Kompilacja w tle nie może więc dostać samego uchwytu modułu: backend przytrzymuje `VkShaderModule` i `VkPipelineLayout`, dopóki zadanie kompilacji ich używa (zniszczenie jest odkładane do końca zadania).
3. **Uchwyt pipeline'u Vulkana był natywnym `VkPipeline`.** Teraz (jak bufory i tekstury) wskazuje rekord: status (gotowy / w kompilacji / błąd) + natywny uchwyt. Dzięki temu pipeline z kompilacji w tle ma uchwyt od razu (moduł wkłada go do swojej mapy), a natywny obiekt dochodzi później. Koszt w gorącej ścieżce: przy tłumaczeniu `bindPipeline` jeden odczyt atomowy statusu (O(1), bez blokady, gdy pipeline jest gotowy); przy draw/dispatch sprawdzenie jednej flagi (pomijanie rysowań pipeline'u, którego kompilacja się nie udała).
4. **Nie ma wspólnej puli wątków klienta.** `WorkerPool` należy do `me.netcode` (mapy serwera), `EditorTask` do edytora, a `me.graphics` nie może zależeć od żadnego z nich. Decyzja: `rhi::Device` ma własną, małą pulę „wątków pipeline'ów” (domyślnie liczba wątków CPU − 2, 1..8, ustawienie projektu), startowaną leniwie przy pierwszym zadaniu i zatrzymywaną z urządzeniem. Te same wątki zapisują plik pamięci podręcznej w tle. Nie ma innych wątków „na boku”.
5. **WebGPU tworzy natywne pipeline'y dopiero przy pierwszym rysowaniu** (`WebGpuDevice::variant`: wariant na kombinację układów grup zasobów, które wynikają z powiązanych zestawów). `createGraphicsPipeline` zapisuje tylko opis. Rozgrzewanie przez prośby modułów nic tam więc nie kompiluje; kompiluje dopiero „render rozgrzewający” (§6.3). Kompilacja w tle (`wgpuDeviceCreateRenderPipelineAsync`) i trwały cache Dawn: „Otwarte sprawy”.
6. **Mapa nie ma listy assetów.** Klient wczytuje sceny mapy (`loadMapScenes`) i komórki streamingu (`CellStreamer`), a renderer ładuje assety leniwie przy pierwszym `materialFor`. Materiały mapy zbieramy z plików mapy (sceny + komórki), patrząc na identyfikatory assetów i ich typ w bazie assetów (§6.2).
7. **Ekran ładowania klienta** to prostokąt ImGui rysowany, dopóki `ClientHost::mapReady()` jest fałszywe (`runtime/client/main.cpp`). Nie ma zdarzenia „początek gry”; za początek gry uznajemy chwilę, gdy mapa jest gotowa i rozgrzewanie się skończyło.
8. **Nie ma flagi „build deweloperski”.** Ostrzeżenia o pipeline'ach tworzonych w trakcie gry: zawsze w edytorze; w kliencie, gdy włączony jest `debugHudInBuilds` albo podano `--pipeline-warnings`.
9. **Katalog danych gracza** to dziś `%APPDATA%/<firma>/<gra>` (Windows) i `$XDG_CONFIG_HOME` / `~/.config` (Linux), liczony w C# (`PrefsLocation.UserFolder`) i w kliencie C++ (`playerPrefsFile`). Pamięć podręczna pipeline'ów to dane do wyrzucenia, więc idzie do katalogu cache: `%LOCALAPPDATA%/<firma>/<gra>/ShaderCache` (Windows), `$XDG_CACHE_HOME` / `~/.cache/<firma>/<gra>/ShaderCache` (Linux), `~/Library/Caches/<firma>/<gra>/ShaderCache` (macOS). `--user-data <dir>` i `prefsInGameFolder` przenoszą ją do `<dir>/ShaderCache` / `Saved/ShaderCache`.

### 2.1. Decyzje w trakcie prac

10. **Moduły zgłaszają pipeline'y, wołając własne gettery w zakresie `rhi::AsyncPipelines`.** Nie było potrzeby rozdzielać kodu modułów na „opis” i „utworzenie”: getter wkłada do swojej mapy uchwyt z kompilacji w tle. `prewarm` mają: `PostProcess`, `Sky`, `Fog`, `Clouds`, `ScreenEffects` (+ MSAA), materiały wbudowane i każdy załadowany shader (MSAA, prepass, cienie), rozszerzenia (`RendererExtension::prewarm`: teren, woda). Jądra wołane w `init()` (`Fog`, `Clouds`, `ScreenSpaceGI`, `Vfx`, skinning, motion) kompilują się obok siebie, bo cały `SceneRenderer::init` jest w zakresie asynchronicznym.
11. **Polityka `SkipUntilReady` jest po stronie renderera, nie w tłumaczeniu poleceń.** `SceneRenderer` pomija partię materiału, którego pipeline nie jest gotowy (`rhi::pipelineReady`, tylko dla materiałów z tą polityką), VFX pomija cały efekt do gotowości wszystkich jego pipeline'ów. Tłumaczenie listy poleceń zawsze czeka na pipeline w kompilacji (jedyna poprawna semantyka dla passów piszących pośrednie cele), a pomija rysowania tylko pipeline'u, którego kompilacja się nie udała.
12. **Klucz haszuje pola, nie struktury.** `BlendState` ma bajty wyrównania; haszowanie surowej pamięci dawało inne klucze w każdym uruchomieniu (wyłapał to test stabilności kluczy).
13. **Edytor zmienia katalog cache w locie** (`Device::setPipelineCacheDirectory`): urządzenie powstaje przed otwarciem projektu; po otwarciu dotychczasowy cache jest zapisywany do starego katalogu, a plik projektu jest wczytywany i scalany (`vkMergePipelineCaches`).
14. **C# API w pakiecie `me.rendering`** (jest też na serwerze): eksporty idą przez most (`ShaderWarmupBridge`), który wypełnia proces z rendererem (`GameWarmup`). Bez mostu wszystko jest no-opem. `WarmupScope` to struktura (`WarmupScope.Map("Crypt")` niesie nazwę mapy), `Graphics.PipelineStats` zwraca `PipelineStatistics`.
15. **Rozgrzewanie mapy nie potrzebuje kamery do kroku materiałów**; klatka rozgrzewająca czeka na pierwszy stan mapy i kamerę najwyżej 5 s, potem jest pomijana.
16. **WebGPU / Dawn nie jest budowany na Linuksie** (gotowe binaria Dawn tylko dla Windows), więc zmiany backendu WebGPU (rekord pipeline'u ze statusem, liczenie pipeline'ów tworzonych przy rysowaniu) nie zostały skompilowane w tym środowisku — do sprawdzenia `build.bat` na Windows.

## 3. Architektura

```
moduły renderera (bez zmian w tworzeniu)        ShaderWarmup (me.render.universal)
   pipelineFor / Sky / Fog / Vfx / ...             kroki: silnik, materiały mapy, zapisane klucze,
          │ createGraphicsPipeline(desc)            „zawsze rozgrzewaj”, render rozgrzewający
          ▼                                              │ rhi::AsyncPipelines (zakres)
rhi::Device (me.graphics) ── klucz z treści, statystyki, strefa profilera, dziennik,
          │                  faza (Loading / Gameplay / Editing), ostrzeżenia
          ├─ Immediate: kompilacja teraz (jak dotąd)
          └─ Background: rekord „w kompilacji” + zadanie na wątkach pipeline'ów
                         │
VulkanContext ── jeden VkPipelineCache z pliku (walidacja nagłówka) ── zapis atomowy
```

### 3.1. Klucz pipeline'u

`Device::pipelineKey(desc)`: 64-bitowy skrót (FNV-1a) wszystkiego, co wyznacza skompilowany kod: skróty kodu shaderów (liczone raz przy `createShader`), nazwy punktów wejścia, skrót układu (zestawy: wiązania, typy, liczby, etapy; zakresy push constants), stan grafiki (wierzchołki, topologia, cull, głębia, bias, MSAA, formaty, blending, maski), poziom Full/Compat. Stały między uruchomieniami; widać go w logach, profilerze i narzędziu MCP. Tożsamość niezmiennego samplera w układzie nie wchodzi do klucza (nie zmienia kodu).

### 3.2. Tryby tworzenia

`GraphicsPipelineDesc::mode` / `ComputePipelineDesc::mode` (`rhi::PipelineMode`):

- `Default` — `Immediate`, a wewnątrz zakresu `rhi::AsyncPipelines` — `Background`;
- `Immediate` — kompilacja w wywołaniu (jak dotąd);
- `Background` — rekord w stanie „w kompilacji”, zadanie na wątkach pipeline'ów. `rhi::pipelineReady(p)` (jeden odczyt atomowy) mówi, kiedy jest gotowy. Klatka, która go zwiąże wcześniej, czeka przy wysyłce (tłumaczenie `bindPipeline`): jeśli zadanie jeszcze nie ruszyło, wykonuje się na wątku klatki, jeśli trwa — wątek czeka (strefa „Pipeline compile (waiting)”). Niepowodzenie kompilacji w tle: rysowania z tym pipeline'em są pomijane (jak dziś pusty uchwyt).

Zniszczenie pipeline'u w kompilacji: zadanie samo zniszczy wynik. Moduły shaderów i układy używane przez zadanie są niszczone po jego końcu.

### 3.3. Fazy, statystyki, ostrzeżenia

`Device::setPipelinePhase(Loading | Gameplay | Editing)`. Pipeline skompilowany na wątku klatki (albo taki, na który klatka czekała) w fazie `Gameplay` to „pipeline w trakcie gry”: licznik `PipelineStats::duringGameplay`, wpis w dzienniku ostatnich 64 (`Device::recentPipelines(true)`) z nazwą, kluczem, czasem, klatką i miejscem w kodzie (`std::source_location` wywołania), oraz ostrzeżenie:

```
pipeline 'Rock (variant)' (3f2a…) created during gameplay (23.4 ms) at SceneRenderer.cpp:753: add it to the shader warm-up
```

Na klatkę: metryki wydajności „Pipelines created”, „Pipeline compile time”, „Pipelines compiling” (grupa Rendering), licznik profilera „Pipelines created”, strefa „Pipeline compile” z nazwą pipeline'u (także na wątkach „Pipelines N”). Trafienia w pamięć podręczną: `VkPipelineCreationFeedback` (Vulkan 1.3, bit `APPLICATION_PIPELINE_CACHE_HIT`), inaczej „nieznane”.

## 4. Trwała pamięć podręczna (Vulkan)

- `VulkanContext` tworzy przy starcie jeden `VkPipelineCache` (wczytany z pliku) i przekazuje go do każdego `vkCreate*Pipelines`. Synchronizacja wewnętrzna (bez `EXTERNALLY_SYNCHRONIZED`), więc wątki pipeline'ów i wątek klatki używają go równocześnie.
- Plik: `ContextSettings::pipelineCache.directory / vulkan-<vendor>-<device>-<uuid>-<full|compat>.pcache` — osobny na GPU i poziom (laptop z dwiema kartami ma dwa pliki).
- Format (`me/rhi/PipelineCacheFile.h`): nagłówek własny 80 B (magia, wersja formatu, backend + poziom, vendorID, deviceID, driverVersion, pipelineCacheUUID, skrót silnika, skrót zawartości gry, rozmiar i skrót FNV danych), potem dane `vkGetPipelineCacheData`. Przy wczytaniu sprawdzamy nasz nagłówek i nagłówek Vulkana w danych (`VkPipelineCacheHeaderVersionOne`). Brak pliku, inny GPU, sterownik, wersja gry/silnika, uszkodzenie albo odmowa sterownika → pusty cache bez błędu (`PipelineCacheInfo::firstLaunch`), a następny zapis zastępuje plik.
- Zapis: atomowy (plik `.tmp` + zamiana), po rozgrzewaniu (`Device::savePipelineCache`), w tle (zadanie na wątkach pipeline'ów) najwyżej co 30 s, gdy przybyło pipeline'ów, i przy zamykaniu urządzenia.
- Limit rozmiaru (`maxBytes`, ustawienie projektu): `VkPipelineCache` nie da się przyciąć, więc gdy dane go przekraczają, plik jest usuwany i następne uruchomienie zaczyna nowy cache (zawierający tylko to, czego użyje).
- `Device::clearPipelineCache()`: usuwa plik i od tej chwili używa pustego cache (to, co skompilowano wcześniej w tej sesji, nie wraca na dysk) — „Wyczyść pamięć shaderów” w ustawieniach gry i „Zasymuluj pierwsze uruchomienie” w edytorze.
- Gra: katalog cache gracza (§2 p. 9), nigdy katalog instalacji. Edytor: `Library/ShaderCache/`.
- Skrót zawartości gry: wersja gry (`PlayerSettings::version`, jeśli jest, i data buildu) — nowa wersja gry to „pierwsze uruchomienie” (stare wpisy nie rosną bez końca).

## 5. WebGPU

- Natywnie (Dawn): pipeline'y powstają przy pierwszym rysowaniu (§2 p. 5); są liczone jako tworzone na wątku klatki (`Device::noteLatePipeline`), więc statystyki, ostrzeżenia i test pokrycia działają tak samo. Rozgrzewanie działa przez render rozgrzewający (§6.3).
- Trwały cache Dawn i kompilacja w tle: „Otwarte sprawy”.
- Przeglądarka: pamięć podręczna pipeline'ów należy do przeglądarki (jej cache shaderów); silnik nic nie zapisuje.

## 6. Rozgrzewanie (`ShaderWarmup`, me.render.universal)

Rozgrzewanie to kroki na wątku głównym w budżecie czasu na klatkę; same kompilacje idą na wątki pipeline'ów (zakres `rhi::AsyncPipelines`). Postęp = ukończone kroki + skompilowane pipeline'y / wszystkie.

### 6.1. Pipeline'y silnika

`SceneRenderer::prewarmEngine()` prosi każdy moduł o pipeline'y potrzebne przy bieżących ustawieniach jakości (MSAA, efekty, cienie, chmury, mgła, woda, SSGI, VFX) — moduły wołają swoje leniwe gettery (`backgroundPipeline(kHdr, kDepth)`, `computePipeline("post.csTaa")`, ...) wewnątrz zakresu asynchronicznego: mapa modułu dostaje uchwyt od razu, kompilacja idzie w tle. Rozszerzenia renderera (`RendererExtension`: teren, woda) mają `prewarm()`.

### 6.2. Materiały mapy

`collectMapAssets(map)` (klient i edytor): sceny mapy i komórki streamingu (także prefaby, do których się odwołują) → identyfikatory assetów typu Material / ShaderGraph / VisualEffect. `SceneRenderer::prewarmMaterial(asset)`: wczytuje materiał (główny pipeline), prepass dla bieżącego MSAA (gdy jest prepass), pipeline cieni (gdy cienie są włączone); efekt VFX: jego shadery i jądra.

### 6.3. Render rozgrzewający

Na koniec jedna klatka sceny wewnątrz zakresu asynchronicznego (klient: kamera gracza po wczytaniu mapy): łapie wszystko, czego statycznie nie da się ustalić (funkcje renderera, warianty zależne od widoku, natywne pipeline'y WebGPU). Klatka czeka przy wysyłce na swoje pipeline'y — dlatego robimy ją po kroku 6.1/6.2, gdy niewiele zostało.

### 6.4. Zapisane klucze

W trybie Play edytora (i w kliencie z `--record-pipelines`) `SceneRenderer` dopisuje „przepisy” pipeline'ów materiałów utworzonych w trakcie gry do `ProjectSettings/PipelineKeys.txt` (wiersz: asset shadera, rodzaj main/variant/prepass/shadow, formaty, depth test/write, cull, MSAA). Build gry kopiuje plik do `Content/`. Rozgrzewanie odtwarza je przez `pipelineFor` / `prepassPipelineFor` / `shadowPipelineFor`. Nieaktualne (usunięty shader) są pomijane bez błędu.

### 6.5. Tryby (Project Settings > Rendering > Shader Warmup)

- `FirstLaunch` — przy pustym / nieważnym cache: ekran „Przygotowywanie shaderów” przy starcie (silnik + zapisane klucze + „zawsze rozgrzewaj”), potem zapis cache.
- `OnMapLoad` — pod ekranem ładowania każdej mapy: materiały mapy + render rozgrzewający.
- `Background` — po starcie, w tle (gra działa; pipeline potrzebny wcześniej jest kompilowany od razu).
- `Off`.

Domyślnie `FirstLaunch` + `OnMapLoad`. Do tego: polityka brakującego pipeline'u, zapis kluczy, lista „Zawsze rozgrzewaj”, liczba wątków, limit rozmiaru cache, wbudowany ekran przygotowania (albo własny ekran gry przez C# API).

### 6.6. Zmiana ustawień jakości

`SceneRenderer::setQuality` porównuje to, co zmienia pipeline'y (MSAA, efekty); przy zmianie ustawia „rozgrzej nowe warianty” — `ShaderWarmup` robi krok silnika i materiałów załadowanych w rendererze (zdarzenie dla gry: `ShaderWarmup.Started`).

## 7. Brakujący pipeline w trakcie gry

Polityka (`MissingPipelinePolicy`): ustawienie projektu, C# (`Graphics.MissingPipelinePolicy`), per materiał (`.mat`: `"missingPipeline": "wait" | "skip"`):

- `Wait` (domyślna) — jak dotąd: kompilacja od razu, obraz poprawny, możliwa przycinka (po rozgrzaniu nie powinna wystąpić);
- `SkipUntilReady` — pipeline materiału kompiluje się w tle, a jego obiekty nie są rysowane, dopóki nie jest gotowy (kilka klatek).

Domyślne per moduł: materiały — polityka projektu; VFX — `SkipUntilReady` (efekt nie jest symulowany ani rysowany, dopóki wszystkie jego pipeline'y nie są gotowe: nie ma połowicznego stanu cząsteczek); pozostałe moduły silnika (niebo, mgła, chmury, post-process, SSGI, cienie, teren, woda) — `Wait`: pominięcie passa, który pisze pośredni cel, zostawiłoby śmieci na ekranie, a po rozgrzaniu te pipeline'y istnieją.

## 8. C# API

`MultiEngine.Rendering.ShaderWarmup` (stan, postęp, `Begin`, `Prewarm`, `ClearCache`, `IsFirstLaunch`, zdarzenia), `Graphics.MissingPipelinePolicy`, `Graphics.PipelineStats`. Na serwerze bez GPU wszystko jest bezpieczne (no-op, `IsRunning == false`, `Progress == 1`). Szczegóły w dokumentacji pakietu `me.render.universal`.

## 9. Edytor

- Cache w `Library/ShaderCache/`; faza `Editing` poza Play, `Gameplay` w Play.
- Project Settings > Rendering > Shader Warmup: ustawienia, liczba zapisanych kluczy, rozmiar cache, „Wyczyść cache”, „Rozgrzej teraz”, „Zasymuluj pierwsze uruchomienie”.
- Narzędzie MCP `shader_warmup_status`: stan, statystyki, ostatnie pipeline'y utworzone w trakcie gry.
- Profiler: strefy „Pipeline compile” (z nazwą), wątki „Pipelines N”, licznik i metryki na klatkę.

## 10. Etapy i postęp

| etap | zakres | stan |
|---|---|---|
| 0 | rozpoznanie, ten dokument, pomiar wyjściowy | zrobione (pomiar: §11) |
| 1 | trwały `VkPipelineCache`, format pliku, katalogi gry i edytora, test pliku | zrobione; Dawn: otwarta sprawa 2 |
| 2 | klucze, rejestr, statystyki, ostrzeżenia, strefa profilera, kompilacja w tle | zrobione |
| 3 | rozgrzewanie: moduły, materiały mapy, klatka rozgrzewająca, tryby, ekran, zmiana jakości | zrobione |
| 4 | polityki brakujących pipeline'ów (globalna, per materiał, VFX), zapis kluczy w Play i `--record-pipelines`, `Content/PipelineKeys.txt` | zrobione |
| 5 | C# API, Project Settings, inspektor materiału, Frame Debugger, MCP, test pokrycia, dokumentacja | zrobione |

Testy: `pipeline_cache_tests` (w `build.bat test` / `build.sh test`): plik cache (poprawny, uszkodzony, ucięty, inny GPU / sterownik / wersja / poziom), zapis atomowy, przepisy, ustawienia; z GPU: cache między uruchomieniami (pierwsze uruchomienie, wczytanie, uszkodzony plik, inny sterownik, wyczyszczenie), stabilność kluczy, kompilacja w tle i niszczenie w trakcie, kroki `ShaderWarmup` (postęp, klatka rozgrzewająca, anulowanie), **pokrycie**: sceny simple, many, outdoor, interior, crowd × domyślna jakość, MSAA 4x, FXAA bez post-processingu, SMAA + GI + contact shadows — po rozgrzaniu 12 klatek gry bez ani jednego pipeline'u, a samo jawne rozgrzewanie (bez klatki rozgrzewającej) pokrywa wszystko (moduł bez `prewarm` oblewa test), plus kontrola: bez rozgrzewania te same klatki tworzą pipeline'y.

## 11. Pomiary

Środowisko tej pracy: kontener Linux bez karty graficznej — Vulkan przez Mesa llvmpipe (CPU, LLVM). Kompilacja pipeline'u na llvmpipe to JIT LLVM, więc czasy są wyższe niż na prawdziwej karcie, ale proporcje zimno / ciepło i liczby pipeline'ów są miarodajne. Pamięć sterownika Mesa wyłącza `MESA_SHADER_CACHE_DISABLE=true`; NVIDIA: `__GL_SHADER_DISK_CACHE=0` (Vulkan na Windows: `__GL_SHADER_DISK_CACHE=0` działa też dla Vulkana w sterownikach 5xx+); AMD (Windows): brak udokumentowanej zmiennej — trzeba wyczyścić `%LOCALAPPDATA%\AMD\VkCache`.

Kontener: 4 rdzenie, Mesa 25.2.8 llvmpipe (LLVM 20.1.2), Vulkan 1.3 (poziom Full), Release, Xvfb. Rozdzielczość testu: 320×180 (`pipeline_cache_tests --measure`: 60 klatek na scenę, świeży `SceneRenderer`; czas ściany na klatkę — na llvmpipe „GPU” to też CPU, więc pierwsza klatka zawiera i kompilację, i rasteryzację). Wątki pipeline'ów: automatycznie (2 przy 4 rdzeniach).

### 11.1. Punkt wyjścia (etap 0) i zimny start (`MESA_SHADER_CACHE_DISABLE=true`)

Wiersze „bez rozgrzewania” to zachowanie sprzed zmian: pipeline'y powstają leniwie w pierwszej klatce, na jej wątku. Liczba pipeline'ów na scenę: 15–27 w pierwszej klatce (po starcie renderera, który sam tworzy ~110 jąder i pipeline'ów wbudowanych).

| scena | rozgrzewanie | czas rozgrzewania (ms) | pipeline'y rozgrzewania | pierwsza klatka (ms) | najdłuższa klatka (ms) | pipeline'y w trakcie gry |
|---|---|---|---|---|---|---|
| simple | nie | — | — | 2479 | 2479 | 15 |
| simple | tak | 2270 | 35 | 45 | 59 | 0 |
| many | nie | — | — | 5296 | 5296 | 17 |
| many | tak | 4867 | 35 | 2370 | 2678 | 0 |
| outdoor | nie | — | — | 6358 | 6358 | 27 |
| outdoor | tak | 5772 | 35 | 330 | 330 | 0 |
| interior | nie | — | — | 2211 | 2211 | 17 |
| interior | tak | 2419 | 35 | 70 | 70 | 0 |
| crowd | nie | — | — | 2715 | 2715 | 17 |
| crowd | tak | 2919 | 35 | 453 | 732 | 0 |

Rozgrzewanie przenosi kompilację z pierwszej klatki gry pod ekran ładowania: najdłuższa klatka gry spada z 2,2–6,4 s do kosztu samego rysowania (w „many” i „crowd” to koszt sceny na llvmpipe: 6000 obiektów i 400 świateł, skinning — ani jednego pipeline'u w tych klatkach). Rozgrzewanie robi więcej pipeline'ów (35: wszystkie warianty, na które pozwalają ustawienia), niż scena używa (15–27), stąd czas podobny do zimnej pierwszej klatki; na prawdziwej karcie kompilacja jest kilka razy szybsza, a 6+ wątków robi różnicę (tu 2).

### 11.2. Ciepły start (pamięć sterownika włączona)

| scena | rozgrzewanie | czas rozgrzewania (ms) | pierwsza klatka (ms) | najdłuższa klatka (ms) | pipeline'y w trakcie gry |
|---|---|---|---|---|---|
| simple | nie | — | 240 | 240 | 15 |
| simple | tak | 445 | 49 | 53 | 0 |
| many | nie | — | 2937 | 3197 | 17 |
| many | tak | 3096 | 2481 | 2737 | 0 |
| outdoor | nie | — | 734 | 734 | 27 |
| outdoor | tak | 624 | 201 | 215 | 0 |
| interior | nie | — | 243 | 243 | 17 |
| interior | tak | 467 | 83 | 83 | 0 |
| crowd | nie | — | 677 | 718 | 17 |
| crowd | tak | 975 | 580 | 773 | 0 |

Z ciepłą pamięcią utworzenie pipeline'u to kilka–kilkanaście ms zamiast ~150 ms, ale wciąż w klatce, jeśli nie ma rozgrzewania.

### 11.3. Własny cache na llvmpipe

llvmpipe zapisuje w `VkPipelineCache` tylko 32-bajtowy nagłówek (kod trzyma we własnej pamięci dyskowej Mesy), więc „drugie uruchomienie z zimną pamięcią sterownika, ale ciepłym własnym cache” nie da się tu pokazać: `pipeline_cache_tests` sprawdza wczytanie pliku, wykrycie pierwszego uruchomienia, uszkodzenia i innego sterownika, a trafienia (`VkPipelineCreationFeedback`) sprawdza tylko wtedy, gdy sterownik coś w cache trzyma (NVIDIA, AMD, Intel — tak). Pomiar na prawdziwej karcie: otwarta sprawa 9.

### 11.4. Czas klatki: A/B

`render_bench` (1920×1080, 10 klatek rozgrzania + 30 mierzonych), wersja odniesienia (A: commit 820ece1, sprzed zmian) i nowa (B, bez rozgrzewania i bez cache na dysku — tak jak `render_bench` tworzy urządzenie), na przemian A, B w trzech rundach; najlepszy wynik z trzech. CPU = nagranie klatki (`SceneRenderer::render`), p10 jak w [profiler-benchmark.md](profiler-benchmark.md); „klatka” = czas passów GPU (na llvmpipe: CPU, bardzo szumny).

| scena | CPU A (ms) | CPU B | Δ | CPU p10 A | CPU p10 B | Δ | klatka A (ms) | klatka B | Δ |
|---|---|---|---|---|---|---|---|---|---|
| simple | 0.609 | 0.596 | −2.1% | 0.585 | 0.555 | −5.1% | 98.5 | 94.2 | −4.4% |
| interior | 0.710 | 0.690 | −2.8% | 0.675 | 0.642 | −4.9% | 70.4 | 73.7 | +4.7% |
| outdoor | 1.374 | 1.300 | −5.4% | 1.217 | 1.206 | −0.9% | 440.5 | 434.0 | −1.5% |
| crowd | 1.877 | 1.837 | −2.1% | 1.724 | 1.697 | −1.6% | 570.1 | 579.3 | +1.6% |
| many | 4.385 | 4.330 | −1.3% | 4.234 | 3.984 | −5.9% | 2342.1 | 2219.4 | −5.2% |

Bez regresji nagrywania (różnice w granicach szumu, raczej na korzyść B); gorąca ścieżka zyskała tylko odczyt statusu przy tłumaczeniu `bindPipeline`, flagę przy draw / dispatch i sprawdzenie polityki materiału (tylko dla materiałów `SkipUntilReady`). Pomiar na Vulkanie 1.3 z prawdziwą kartą: otwarta sprawa 9.

### 11.5. Edytor

Krok otwierania projektu „Preparing shaders”: 511 ms (Release, llvmpipe, nowy projekt), najdłuższy kawałek na wątku głównym 95 ms; 146 pipeline'ów edytora kompiluje się w tle, 0 w trakcie Play (narzędzie MCP `shader_warmup_status` po `play_run`).

## 12. Otwarte sprawy

1. **WebGPU (Dawn): kompilacja w tle** — `wgpuDeviceCreateRenderPipelineAsync` z wywołaniem zwrotnym; wymaga przeniesienia tworzenia wariantów z tłumaczenia listy poleceń do chwili, gdy znane są układy grup (dziś zależą od zestawów powiązanych przy rysowaniu). Zysk: rozgrzewanie WebGPU bez blokowania klatki.
2. **WebGPU (Dawn): trwały cache.** Sprawdzone w źródłach Dawn z `cmake/Dependencies.cmake` (commit 7daf3b0, `src/dawn/dawn.json`): C API ma `WGPUDawnCacheDeviceDescriptor` (łańcuch `WGPUDeviceDescriptor`) z `isolationKey` i wywołaniami `WGPUDawnLoadCacheDataCallbackInfo` / `WGPUDawnStoreCacheDataCallbackInfo` (klucz → blob). Plan: `WebGpuDevice` dokłada deskryptor przy `RequestDevice`, klucz izolacji = adapter + wersja silnika + `contentVersion`, bloby w jednym pliku `webgpu-<adapter>.pcache` (ten sam nagłówek co Vulkan, mapa klucz → dane, zapis atomowy jak w `VulkanPipelineCache.cpp`). Nie zrobione tutaj: backend WebGPU buduje się tylko na Windows (gotowe binaria Dawn), a w tym środowisku nie dało się go skompilować ani uruchomić — wpięcie bez sprawdzenia byłoby zgadywaniem nazw pól generowanego nagłówka.
3. **`VK_EXT_graphics_pipeline_library`** — warianty (formaty, MSAA, cull) łączone z gotowych części (vertex input, shadery, fragment output) w ułamku czasu pełnej kompilacji. Zysk: duży dla wariantów materiałów i przy zmianie MSAA; koszt: drugi tor tworzenia w backendzie, nie wszędzie dostępne (brak na części mobilnych / starszych sterownikach).
4. **`VK_EXT_shader_object`** — bez pipeline'ów, stan dynamiczny. Zysk: koniec wariantów stanu; koszt: inne wiązanie w całym backendzie, słabsze wsparcie sterowników, czasem wolniejsze GPU. Niezalecane teraz.
5. **Gotowe cache dla popularnych GPU w paczce gry** — dane `VkPipelineCache` są ważne tylko dla dokładnie tego samego sterownika (UUID), więc przy częstych aktualizacjach sterowników zysk jest mały; lepiej rozgrzewanie przy pierwszym uruchomieniu.
6. **Prefaby tworzone w trakcie gry z kodu** (spawn przez serwer, nie z plików mapy) nie są w zbiorze „materiały mapy”: pokrywa je klatka rozgrzewająca tylko wtedy, gdy są już w świecie. Propozycja: pakiet `me.netcode` zbiera prefaby, które serwer może spawnować (lista w ustawieniach mapy albo zapis spawnów z sesji testowych, jak klucze pipeline'ów).
7. **Warianty renderer features** (`pipelineFor` z nadpisanym depth / cull / formatem) nie wynikają z ustawień: rozgrzewa je klatka rozgrzewająca i zapisane klucze. Propozycja: `RendererFeature::prewarm()` z deklaracją używanych wariantów.
8. **Postęp rozgrzewania może się chwilowo cofnąć**, gdy krok dokłada nowe pipeline'y do kompilacji (mianownik rośnie). Wbudowany ekran tego nie maskuje; gra może pokazywać maksimum z dotychczasowych wartości.
9. **Pomiar na prawdziwej karcie (NVIDIA / AMD, Vulkan 1.3, Windows)** — zimny start bez i z rozgrzewaniem, ciepły start z własnym cache przy wyłączonej pamięci sterownika (`__GL_SHADER_DISK_CACHE=0`), A/B czasu klatki według [profiler-benchmark.md](profiler-benchmark.md) — do zrobienia `build.bat release` + `pipeline_cache_tests --measure` i `render_bench`. Tu był tylko llvmpipe, którego `VkPipelineCache` jest pusty (§11).

