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
5. **WebGPU tworzy natywne pipeline'y dopiero przy pierwszym rysowaniu** (`WebGpuDevice::variant`: wariant na kombinację układów grup zasobów, które wynikają z powiązanych zestawów). `createGraphicsPipeline` zapisuje tylko opis. Rozgrzewanie przez prośby modułów nic tam więc nie kompilowało; kompilował dopiero „render rozgrzewający” (§6.3). Etap 6: rozgrzewają je klatki rozgrzewające (z wariantem przewidywanym, §5) i trwały cache Dawn; kompilacja w tle przez Dawn okazała się wolniejsza (§12 p. 1).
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
16. **WebGPU / Dawn nie jest budowany na Linuksie** (gotowe binaria Dawn tylko dla Windows). Sprawdzone na Windows (MSVC, RTX 3070): backend WebGPU kompiluje się bez ostrzeżeń, `pipeline_cache_tests --rhi=webgpu` przechodzi.
17. **Układ grup zasobów da się przewidzieć dla większości rysowań.** Na WebGPU wariant natywny zależy od tego, co jest powiązane: tekstury bez filtrowania (głębia, `R32F` bez `float32-filterable`), samplery bez filtrowania, bufor tylko do odczytu, który ten sam pipeline zapisuje. Gdy nic z tego nie zachodzi, układ wynika z samej refleksji WGSL (`groupLayout(p, g, nullptr, 0)`, `predictedLayouts`). Pierwsza klatka po wczytaniu często wiąże coś innego niż następne (np. atrapę zamiast bufora historii), więc klatka rozgrzewająca robi oprócz wariantu, którego użyła, także przewidywany.
18. **Kompilacji w tle na WebGPU nie ma — pomiar.** Zrobiona i zmierzona: pipeline z zakresu `rhi::AsyncPipelines` liczył przewidywane układy, a wątek pipeline'ów oddawał go `wgpuDeviceCreate*PipelineAsync` (urządzenie z `ImplicitDeviceSynchronization`) i czekał na wynik. Pokrycie było pełne, ale Dawn (7daf3b0) kompiluje tak kilka razy wolniej niż synchronicznie, na D3D12 i na Vulkanie, niezależnie od sposobu czekania (`WaitAny`, wywołania spontaniczne) i od tego, ile pipeline'ów naraz dostaje (liczby: §12 p. 1). Usunięta; zostało to, co się przydało: wspólny opis natywny (`describe`, `nativeLayout`) i wariant przewidywany.
19. **Rozgrzewanie renderuje dwie klatki.** Pierwsza po cięciu kamery, druga ją kontynuuje: passy, które potrzebują poprzedniej klatki (wektory ruchu obiektów, historia TAA), biegną dopiero w drugiej (na WebGPU bez niej `object motion` sceny crowd powstawał w grze).
20. **Trwały cache Dawn to bloby klucz → dane, nie jeden obiekt sterownika.** Dawn pyta o rozmiar (bufor pusty), potem o dane; zapisuje z dowolnego wątku. Plik ma nagłówek jak Vulkan (backend 1; „sterownik” = skrót opisu sterownika z `WGPUAdapterInfo`, bo WebGPU nie podaje numeru; wersja Dawn w skrócie silnika). W przeciwieństwie do `VkPipelineCache` bloby można odrzucać pojedynczo: ponad limitem odpadają najpierw te nieużyte w tym uruchomieniu.
21. **Prefaby tworzone z kodu zapisuje serwer, nie klient.** `scene::instantiatePrefab` (C#: `World.Instantiate`) mówi obserwatorowi (`setPrefabSpawnObserver`) o każdym spawnie; `MapInstance` rejestruje swój świat pod nazwą mapy (`mapOfWorld`). Klient nie wie, z jakiego prefabu powstała replikowana encja. Zapis prefabu (a nie materiałów, które pojawiły się w Play) jest odporny na zmiany prefabu: nowy materiał prefabu trafia do rozgrzewania bez ponownego Play.
22. **Warianty renderer features deklaruje feature, a nie zapisane klucze.** `RendererFeature::prewarm` dostaje te same wywołania co `RenderContext` (formaty zamiast tekstur klatki). Wariant bez materiału zastępczego zależy od materiałów, których jeszcze nie ma (mapa wczytuje się później), więc renderer trzyma listę wariantów feature'ów i dokłada je w `prewarmShader` każdemu rozgrzewanemu materiałowi kolejki.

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

- Natywnie (Dawn): wariant pipeline'u na kombinację układów grup (§2 p. 5, 17). Warianty robione przy rysowaniu są liczone jako tworzone na wątku klatki (`Device::noteLatePipeline`, z trafieniem w cache z liczników blobów Dawn), więc statystyki, ostrzeżenia i test pokrycia działają tak samo.
- **Rozgrzewanie** przez klatki rozgrzewające (§6.3): kompilują warianty tego, co rysują, a w zakresie `rhi::AsyncPipelines` także wariant przewidywany każdego z nich (§2.1 p. 17). Test pokrycia na WebGPU: klatka rozgrzewająca może robić natywne warianty pipeline'ów zamówionych wcześniej (bez klucza, `noteLatePipeline`), nigdy pipeline'u, o który nikt wcześniej nie prosił; w grze 0.
- **Bez kompilacji w tle** (`Caps::backgroundPipelines` = false): zmierzona i odrzucona (§2.1 p. 18, §12 p. 1).
- **Trwały cache Dawn** (`WebGpuPipelineCache.cpp`): `WGPUDawnCacheDeviceDescriptor` w łańcuchu `WGPUDeviceDescriptor`; klucz izolacji = wersja silnika + `contentVersion` + vendor:device + API. Plik `webgpu-<vendor>-<device>-<adapter>-compat.pcache` w katalogu cache Vulkana: nagłówek z `PipelineCacheFile.h` (backend 1) + `u32` liczba, potem `u32` rozmiar klucza, `u32` rozmiar danych, klucz, dane. Wczytanie przed `wgpuAdapterRequestDevice` (Dawn może pytać już przy tworzeniu urządzenia), zapis atomowy po rozgrzewaniu, w tle najwyżej co 30 s, gdy Dawn zapisał nowe bloby, i przy zamykaniu. `clearPipelineCache` usuwa plik i bloby w pamięci (to, co Dawn trzyma w pamięci tej sesji, nie wraca na dysk); `setPipelineCacheDirectory` zapisuje stary katalog i scala plik nowego. Co Dawn tam trzyma: na D3D12 shadery przetłumaczone z WGSL i skompilowane FXC (najdroższa część), na Vulkanie dane `VkPipelineCache`.
- Przeglądarka: pamięć podręczna pipeline'ów należy do przeglądarki (jej cache shaderów); silnik nic nie zapisuje (kod cache i kompilacji w tle jest poza `__EMSCRIPTEN__`).

## 6. Rozgrzewanie (`ShaderWarmup`, me.render.universal)

Rozgrzewanie to kroki na wątku głównym w budżecie czasu na klatkę; same kompilacje idą na wątki pipeline'ów (zakres `rhi::AsyncPipelines`). Postęp = ukończone kroki + skompilowane pipeline'y / wszystkie.

### 6.1. Pipeline'y silnika

`SceneRenderer::prewarmEngine()` prosi każdy moduł o pipeline'y potrzebne przy bieżących ustawieniach jakości (MSAA, efekty, cienie, chmury, mgła, woda, SSGI, VFX) — moduły wołają swoje leniwe gettery (`backgroundPipeline(kHdr, kDepth)`, `computePipeline("post.csTaa")`, ...) wewnątrz zakresu asynchronicznego: mapa modułu dostaje uchwyt od razu, kompilacja idzie w tle. Rozszerzenia renderera (`RendererExtension`: teren, woda) mają `prewarm()`.

### 6.2. Materiały mapy

`mapAssetReferences(map)` (klient i edytor): sceny mapy i komórki streamingu (także prefaby, do których się odwołują) → identyfikatory assetów typu Material / ShaderGraph / VisualEffect. Do tego prefaby, które gra tworzy z kodu na tej mapie (`SpawnedPrefabs.txt`, §6.4): `prefabAssetReferences`. `SceneRenderer::prewarmMaterial(asset)`: wczytuje materiał (główny pipeline), prepass dla bieżącego MSAA (gdy jest prepass), pipeline cieni (gdy cienie są włączone), warianty renderer features (§6.7); efekt VFX: jego shadery i jądra.

### 6.3. Render rozgrzewający

Na koniec dwie klatki sceny wewnątrz zakresu asynchronicznego (`ShaderWarmup::kWarmupFrames`; klient: kamera gracza po wczytaniu mapy): pierwsza po cięciu kamery, druga ją kontynuuje (passy z poprzednią klatką: wektory ruchu, historia TAA). Łapią wszystko, czego statycznie nie da się ustalić (warianty zależne od widoku, natywne pipeline'y WebGPU). Klatka czeka przy wysyłce na swoje pipeline'y — dlatego robimy ją po kroku 6.1/6.2, gdy niewiele zostało.

### 6.4. Zapisane klucze

W trybie Play edytora (i w kliencie z `--record-pipelines`) `SceneRenderer` dopisuje „przepisy” pipeline'ów materiałów utworzonych w trakcie gry do `ProjectSettings/PipelineKeys.txt` (wiersz: asset shadera, rodzaj main/variant/prepass/shadow, formaty, depth test/write, cull, MSAA). Build gry kopiuje plik do `Content/`. Rozgrzewanie odtwarza je przez `pipelineFor` / `prepassPipelineFor` / `shadowPipelineFor`. Nieaktualne (usunięty shader) są pomijane bez błędu.

Tym samym przełącznikiem (Record Keys) Play zapisuje prefaby tworzone z kodu (`scene::setPrefabSpawnObserver` na wątkach serwera, mapa z `mapOfWorld`) do `ProjectSettings/SpawnedPrefabs.txt` (wiersz `<prefab> <mapa>`, można dopisywać ręcznie); build kopiuje plik do `Content/`, a `GameWarmup::mapRequest` dokłada assety tych prefabów do rozgrzewania ich mapy. Klient w buildzie z serwerem zdalnym prefabów nie zapisuje (serwer nie jest w jego procesie): źródłem są sesje Play.

### 6.5. Tryby (Project Settings > Rendering > Shader Warmup)

- `FirstLaunch` — przy pustym / nieważnym cache: ekran „Przygotowywanie shaderów” przy starcie (silnik + zapisane klucze + „zawsze rozgrzewaj”), potem zapis cache.
- `OnMapLoad` — pod ekranem ładowania każdej mapy: materiały mapy + render rozgrzewający.
- `Background` — po starcie, w tle (gra działa; pipeline potrzebny wcześniej jest kompilowany od razu).
- `Off`.

Domyślnie `FirstLaunch` + `OnMapLoad`. Do tego: polityka brakującego pipeline'u, zapis kluczy, lista „Zawsze rozgrzewaj”, liczba wątków, limit rozmiaru cache, wbudowany ekran przygotowania (albo własny ekran gry przez C# API).

### 6.6. Zmiana ustawień jakości

`SceneRenderer::setQuality` porównuje to, co zmienia pipeline'y (MSAA, efekty); przy zmianie ustawia „rozgrzej nowe warianty” — `ShaderWarmup` robi krok silnika i materiałów załadowanych w rendererze (zdarzenie dla gry: `ShaderWarmup.Started`).

### 6.7. Renderer features

`RendererFeature::prewarm(FeaturePrewarm&)` (C#: `RendererFeature.Prewarm(PrewarmContext)`), wołane z `prewarmEngine` po `create()`: feature deklaruje to, czym rysuje `record()` — `drawRenderers(ustawienia[, formaty])` i `fullScreen(materiał[, format])`. Z materiałem zastępczym: jego wariant od razu. Bez: wariant (kolejka, formaty, depth test / write, cull) trafia do `featureVariants_` i dostaje go każdy materiał kolejki — załadowany teraz i rozgrzewany później (`prewarmShader`). Formaty kamery widziane przez features: `kHdrFormat` / `kDepthFormat`, 1 próbka (MSAA jest rozwiązywane przed nimi). `fullScreen` rozgrzewa też kopię źródła (wbudowany Copy). Full Screen Pass i Render Objects mają `prewarm`; test pokrycia ma wariant „Full Screen, Render Objects”.

### 6.8. Postęp

`ShaderWarmup::progress(id)` = (kroki + skompilowane) / (kroki + w kolejce), ale pokazywane jest maksimum dotąd: krok, który dokłada pipeline'y, powiększa mianownik i pasek czeka, aż praca dogoni. `progress()` liczy „serię” żądań od chwili, gdy kolejka była pusta (zakończone w całości, bieżące jego postępem, dołożone w trakcie powiększają mianownik), też z maksimum. Test: dwa żądania w kolejce, oba postępy niemalejące w każdej klatce.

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
| 1 | trwały `VkPipelineCache`, format pliku, katalogi gry i edytora, test pliku | zrobione (Dawn: etap 6) |
| 2 | klucze, rejestr, statystyki, ostrzeżenia, strefa profilera, kompilacja w tle | zrobione |
| 3 | rozgrzewanie: moduły, materiały mapy, klatka rozgrzewająca, tryby, ekran, zmiana jakości | zrobione |
| 4 | polityki brakujących pipeline'ów (globalna, per materiał, VFX), zapis kluczy w Play i `--record-pipelines`, `Content/PipelineKeys.txt` | zrobione |
| 5 | C# API, Project Settings, inspektor materiału, Frame Debugger, MCP, test pokrycia, dokumentacja | zrobione |
| 6 | Windows / prawdziwe GPU: build MSVC, testy (Vulkan, Vulkan compat, WebGPU), pomiary §11; trwały cache Dawn, prefaby z kodu, `RendererFeature::prewarm`, postęp bez cofania, dwie klatki rozgrzewające; kompilacja w tle na WebGPU zmierzona i odrzucona (§12 p. 1) | zrobione |

Testy: `pipeline_cache_tests` (w `build.bat test` / `build.sh test`; na Windows przechodzi też z `--tier=compat` i `--rhi=webgpu`): plik cache (poprawny, uszkodzony, ucięty, inny GPU / sterownik / wersja / poziom), zapis atomowy, przepisy, plik prefabów tworzonych z kodu, ustawienia; z GPU: cache między uruchomieniami (pierwsze uruchomienie, wczytanie, uszkodzony plik, inny sterownik, wyczyszczenie), stabilność kluczy, kompilacja w tle i niszczenie w trakcie, kroki `ShaderWarmup` (postęp, klatka rozgrzewająca, anulowanie), **pokrycie**: sceny simple, many, outdoor, interior, crowd × domyślna jakość, MSAA 4x, FXAA bez post-processingu, SMAA + GI + contact shadows, Full Screen Pass + Render Objects — po rozgrzaniu 12 klatek gry bez ani jednego pipeline'u, a samo jawne rozgrzewanie (bez klatek rozgrzewających) pokrywa wszystko na Vulkanie (moduł bez `prewarm` oblewa test); na WebGPU klatki rozgrzewające robią natywne warianty, ale tylko pipeline'ów zamówionych wcześniej, plus kontrola: bez rozgrzewania te same klatki tworzą pipeline'y.

## 11. Pomiary

### 11.1. Środowisko

Windows 11 Pro 10.0.26200, NVIDIA GeForce RTX 3070, sterownik NVIDIA 616.92, Vulkan 1.3 (poziom Full; Compat: `--tier=compat`), WebGPU: Dawn 7daf3b0 na D3D12. Release (MSVC). `pipeline_cache_tests`: okno 320×180, vsync wyłączony, czas ściany na klatkę (z oczekiwaniem na GPU przy prezentacji), wątki pipeline'ów: automatycznie (6).

Zimna pamięć sterownika NVIDIA: `__GL_SHADER_DISK_CACHE=0` i pusty katalog w `__GL_SHADER_DISK_CACHE_PATH` (działa też dla Vulkana: pierwsza klatka `outdoor` 1,5 s zamiast 0,09 s). AMD: brak zmiennej, trzeba wyczyścić `%LOCALAPPDATA%\AMD\VkCache`. Sterownik trzyma skompilowane shadery także w pamięci procesu (przy wyłączonej pamięci dyskowej), więc zimny pomiar to jedna scena i jeden tryb na proces: `pipeline_cache_tests --measure-mode no-warmup|warmup --scenes <scena>`; tabele to dwa takie procesy na wiersz (oba wyniki).

### 11.2. Zimny i ciepły start, z rozgrzewaniem i bez (Vulkan)

„Start renderera” to `SceneRenderer::init` (~110 wbudowanych pipeline'ów i jąder, obok siebie na wątkach pipeline'ów); „rozgrzewanie” to `prewarmEngine` + dwie klatki rozgrzewające; „ms / pipeline” to czas kompilacji jednego pipeline'u na wątku pipeline'ów; potem 60 klatek gry.

Zimna pamięć sterownika:

| scena | rozgrzewanie | start renderera (ms) | rozgrzewanie (ms) | pipeline'y | ms / pipeline | pierwsza klatka (ms) | najdłuższa klatka (ms) | pipeline'y w trakcie gry |
|---|---|---|---|---|---|---|---|---|
| simple | nie | 470 / 470 | — | — | — | 305 / 302 | 305 / 302 | 15 |
| simple | tak | 470 / 459 | 985 / 875 | 35 | 56 / 49 | 3,9 / 3,0 | 4,4 / 4,3 | 0 |
| many | nie | 494 / 437 | — | — | — | 383 / 411 | 383 / 411 | 17 |
| many | tak | 499 / 445 | 966 / 957 | 35 | 53 / 51 | 3,8 / 4,4 | 18,2 / 17,8 | 0 |
| outdoor | nie | 490 / 471 | — | — | — | 1517 / 1557 | 1517 / 1557 | 27 |
| outdoor | tak | 436 / 471 | 919 / 920 | 35 | 50 / 51 | 4,2 / 4,2 | 4,3 / 4,3 | 0 |
| interior | nie | 448 / 438 | — | — | — | 398 / 384 | 398 / 384 | 17 |
| interior | tak | 513 / 468 | 890 / 1131 | 35 | 49 / 58 | 4,8 / 3,5 | 4,8 / 4,4 | 0 |
| crowd | nie | 473 / 477 | — | — | — | 385 / 451 | 385 / 451 | 17 |
| crowd | tak | 499 / 488 | 917 / 1018 | 35 | 52 / 55 | 2,4 / 1,8 | 13,4 / 6,2 | 0 |

Ciepła pamięć sterownika:

| scena | rozgrzewanie | start renderera (ms) | rozgrzewanie (ms) | ms / pipeline | pierwsza klatka (ms) | najdłuższa klatka (ms) | pipeline'y w trakcie gry |
|---|---|---|---|---|---|---|---|
| simple | nie | 44 / 43 | — | — | 40 / 44 | 40 / 44 | 15 |
| simple | tak | 52 / 43 | 56 / 52 | 6,9 / 6,5 | 3,2 / 3,7 | 4,6 / 4,3 | 0 |
| many | nie | 45 / 46 | — | — | 56 / 51 | 56 / 51 | 17 |
| many | tak | 38 / 42 | 115 / 73 | 11,5 / 6,7 | 5,0 / 4,0 | 17,3 / 14,3 | 0 |
| outdoor | nie | 46 / 54 | — | — | 86 / 91 | 86 / 91 | 27 |
| outdoor | tak | 47 / 40 | 66 / 73 | 7,0 / 7,2 | 4,1 / 4,2 | 4,4 / 4,4 | 0 |
| interior | nie | 43 / 41 | — | — | 47 / 47 | 47 / 47 | 17 |
| interior | tak | 41 / 43 | 55 / 60 | 6,6 / 7,0 | 3,6 / 3,2 | 4,5 / 4,4 | 0 |
| crowd | nie | 42 / 41 | — | — | 45 / 47 | 45 / 47 | 17 |
| crowd | tak | 41 / 46 | 56 / 55 | 6,1 / 6,0 | 2,0 / 3,5 | 9,0 / 8,2 | 0 |

Bez rozgrzewania pierwsza klatka gry kompiluje 15–27 pipeline'ów na wątku klatki: 0,3–1,6 s przy zimnej pamięci sterownika, 40–90 ms przy ciepłej — to przycinka, którą gracz widzi. Rozgrzewanie przenosi to pod ekran ładowania (0,9–1,1 s zimno, 50–115 ms ciepło, 35 pipeline'ów obok siebie na 6 wątkach), a pierwsza klatka gry kosztuje tyle co następne (2–5 ms; najdłuższe klatki `many` i `crowd` to koszt sceny, ani jednego pipeline'u w nich).

### 11.3. Drugi start: zimna pamięć sterownika, ciepły własny cache (Vulkan)

Test trwałego cache (`pipeline_cache_tests --scenes <scena>`: dwa uruchomienia renderera z 3 klatkami sceny, w jednym procesie, plik cache w katalogu tymczasowym); w kolumnie „zimny sterownik” oba uruchomienia mają wyłączoną pamięć sterownika, więc drugie korzysta tylko z naszego pliku.

| scena | zimny sterownik: 1. start (ms) | 2. start z naszym cache (ms) | ciepły sterownik: 1. start | 2. start | pipeline'y | trafienia w 2. starcie |
|---|---|---|---|---|---|---|
| simple | 615 | 86 | 96 | 84 | 52 | 52 / 52 |
| many | 712 | 120 | 156 | 134 | 54 | 54 / 54 |
| outdoor | 2160 | 271 | 285 | 232 | 64 | 64 / 64 |
| interior | 722 | 87 | 109 | 84 | 54 | 54 / 54 |
| crowd | 675 | 86 | 128 | 89 | 54 | 54 / 54 |

Plik `vulkan-….pcache` ma 1,1–1,5 MB. Drugi start z własnym cache przy zimnej pamięci sterownika jest tak szybki jak start z ciepłą pamięcią sterownika: gracz po aktualizacji sterownika albo wyczyszczeniu jego pamięci (albo na sterowniku, który pamięci dyskowej nie ma) nie kompiluje drugi raz. `VkPipelineCreationFeedback` zgłasza trafienie dla każdego pipeline'u.

### 11.4. WebGPU (Dawn, D3D12)

| scena | rozgrzewanie | start renderera (ms) | rozgrzewanie (ms) | pipeline'y w rozgrzewaniu | pierwsza klatka (ms) | pipeline'y w trakcie gry |
|---|---|---|---|---|---|---|
| simple | nie | 882 | — | — | 4357 | 35 |
| simple | tak | 884 | 4407 | 55 | 13,7 | 0 |
| outdoor | nie | 867 | — | — | 11030 | 53 |
| outdoor | tak | 888 | 10824 | 68 | 3,9 | 0 |

Natywne pipeline'y powstają przy rysowaniu, więc na WebGPU kompilują je klatki rozgrzewające (synchronicznie, pod ekranem ładowania; z wariantem przewidywanym, §5); koszt to tłumaczenie WGSL → HLSL i kompilacja FXC. Trwały cache Dawn (test trwałego cache): `simple` 5,1–5,7 s → 0,10–0,13 s (114 blobów, 1,3 MB), `outdoor` 12,1–14,6 s → 0,33–0,40 s (152–199 blobów, 2,3–2,9 MB).

### 11.5. Warianty MSAA (ocena `VK_EXT_graphics_pipeline_library`)

Ostatnie kolumny `--measure`: po rozgrzaniu przełączenie na MSAA 4x (`prewarmEngine` + wszystkie załadowane materiały): 9 nowych pipeline'ów (warianty MSAA materiałów, prepass, cienie, rozwiązywanie MSAA). Zimna pamięć sterownika: 8–12 ms łącznie, **2,4–3,6 ms na pipeline**, przy **49–58 ms** na pipeline kompilowany od zera (§11.2). Ciepła: 2–3 ms łącznie, 0,6–0,8 ms na pipeline. Sterownik NVIDIA sam trzyma skompilowane moduły shaderów i dla wariantu stanu kompiluje tylko resztę — to, co dałaby biblioteka pipeline'ów (§12 p. 2).

### 11.6. Czas klatki: A/B

`render_bench --scene all --runs 3 --frames 300 --vfx <MultiShowcase>/Library/Imported --no-images` (1920×1080, 120 klatek rozgrzania + 300 mierzonych, 3 przebiegi), wersje na przemian A, B w trzech rundach; w tabeli mediana z rund wartości p10 (jak w [profiler-benchmark.md](profiler-benchmark.md)). A: `main` (820ece1, `build/prof-baseline`), B: ta gałąź (bez rozgrzewania i bez cache na dysku — tak jak `render_bench` tworzy urządzenie). CPU = nagranie klatki + tłumaczenie listy poleceń.

| scene | CPU p10 A (ms) | CPU p10 B | Δ CPU | GPU p10 A (ms) | GPU p10 B | Δ GPU | rounds |
|---|---|---|---|---|---|---|---|
| simple | 0.211 | 0.201 | -4.7% | 0.759 | 0.762 | +0.4% | 3 / 3 |
| many | 3.322 | 3.352 | +0.9% | 6.171 | 6.119 | -0.8% | 3 / 3 |
| outdoor | 0.621 | 0.625 | +0.6% | 3.166 | 3.192 | +0.8% | 3 / 3 |
| vfx | 0.647 | 0.663 | +2.5% | 1.357 | 1.360 | +0.2% | 3 / 3 |
| interior | 0.359 | 0.360 | +0.3% | 1.294 | 1.296 | +0.2% | 3 / 3 |
| forest | 5.427 | 5.533 | +2.0% | 2.507 | 2.536 | +1.2% | 3 / 3 |
| crowd | 0.934 | 0.941 | +0.7% | 2.525 | 2.545 | +0.8% | 3 / 3 |

Bez regresji: CPU p10 od −4,7% do +2,5%, GPU p10 od −0,8% do +1,2% (warunek ±3% / ±2%). Gorąca ścieżka zyskała tylko odczyt statusu przy tłumaczeniu `bindPipeline`, flagę przy draw / dispatch i sprawdzenie polityki materiału (tylko materiały `SkipUntilReady`); na WebGPU nic (warianty i tak są szukane przy rysowaniu).

### 11.7. Edytor i gra

- **Edytor** (kopia MultiShowcase, Release, ciepła pamięć sterownika): otwarcie projektu 1664 ms, krok „Preparing shaders” 48 ms (najdłuższy kawałek na wątku głównym 20,6 ms), plik `Library/ShaderCache/vulkan-10de-2488-…-full.pcache` 1,6 MB. Play (2 klienty, mapa Hub): „shader warm-up (map Hub): done after 0.46 s, 16 pipelines”, 0 pipeline'ów w trakcie gry (`shader_warmup_status` przez MCP); po Stop `ProjectSettings/SpawnedPrefabs.txt` z prefabem bohatera spawnowanym przez serwer (`PipelineKeys.txt` nie powstał: nic nie powstało w trakcie gry). Project Settings > Shader Warmup: „Warm up now” (0 pipeline'ów: wszystko już jest), „Simulate first launch” (usuwa plik, rozgrzewa; pipeline'y tej sesji nie są robione drugi raz — jak mówi podpowiedź), „Clear cache” (usuwa plik).
- **Gra** (build tej kopii przez `game_build`, klient Windows, zimna pamięć sterownika): pierwszy start — „pipeline cache: no file (%LOCALAPPDATA%\MultiShowcase\ShaderCache\vulkan-…-full.pcache)”, ekran przygotowania: „shader warm-up (first launch): done after 1.13 s, 37 pipelines”, plik 1,8 MB; drugi start (też zimny sterownik) — „pipeline cache: loaded (1.7 MB)”, bez rozgrzewania pierwszego uruchomienia i bez ekranu. Build kopiuje `SpawnedPrefabs.txt` do `Content/`.

### 11.8. llvmpipe (etapy 0–5)

Pomiary z kontenera Linux bez karty graficznej (Mesa 25.2.8 llvmpipe, LLVM 20.1.2, 4 rdzenie, Vulkan 1.3, Release, Xvfb, `MESA_SHADER_CACHE_DISABLE=true` dla zimnego startu), 60 klatek na scenę w jednym procesie. Na llvmpipe „GPU” to też CPU, a kompilacja pipeline'u to JIT LLVM (~150 ms); proporcje są takie jak wyżej.

| scena | rozgrzewanie | rozgrzewanie (ms) | pierwsza klatka zimno (ms) | najdłuższa klatka zimno (ms) | pierwsza klatka ciepło (ms) | pipeline'y w trakcie gry |
|---|---|---|---|---|---|---|
| simple | nie | — | 2479 | 2479 | 240 | 15 |
| simple | tak | 2270 | 45 | 59 | 49 | 0 |
| many | nie | — | 5296 | 5296 | 2937 | 17 |
| many | tak | 4867 | 2370 | 2678 | 2481 | 0 |
| outdoor | nie | — | 6358 | 6358 | 734 | 27 |
| outdoor | tak | 5772 | 330 | 330 | 201 | 0 |
| interior | nie | — | 2211 | 2211 | 243 | 17 |
| interior | tak | 2419 | 70 | 70 | 83 | 0 |
| crowd | nie | — | 2715 | 2715 | 677 | 17 |
| crowd | tak | 2919 | 453 | 732 | 580 | 0 |

llvmpipe zapisuje w `VkPipelineCache` tylko 32-bajtowy nagłówek (kod trzyma w pamięci dyskowej Mesy), więc tam własny cache nic nie zmienia; na NVIDIA — §11.3. Edytor na llvmpipe: krok „Preparing shaders” 511 ms, 146 pipeline'ów edytora w tle, 0 w trakcie Play.

## 12. Otwarte sprawy

Rozstrzygnięte w etapie 6 (i usunięte z tej listy): trwały cache Dawn (§5), prefaby tworzone z kodu (§6.4), warianty renderer features (§6.7), postęp, który się cofał (§6.8), pomiar na prawdziwej karcie (§11), build i testy na Windows.

1. **WebGPU: kompilacja w tle — zrobiona, zmierzona i usunięta.** `wgpuDeviceCreate*PipelineAsync` dla wariantu przewidywanego, zlecany z wątku pipeline'ów (urządzenie z `ImplicitDeviceSynchronization`), klatka czekała jak na Vulkanie; pokrycie było pełne. Ale Dawn 7daf3b0 kompiluje tak kilka razy wolniej niż wywołaniem synchronicznym (RTX 3070, scena simple, bez cache Dawn, jeden proces na pomiar):

   | | start renderera (ms) | rozgrzewanie (ms) | na pipeline (ms) | MSAA 4x: 9 pipeline'ów (ms) |
   |---|---|---|---|---|
   | D3D12, async (zlecane przy tworzeniu, `WaitAny`) | 3775 / 3892 | 7251 / 7668 | 994 / 1024 | 6930 / 6514 |
   | D3D12, async (wywołania spontaniczne) | 3744 / 3939 | 7720 / 6910 | 1048 / 992 | 6419 / 6278 |
   | D3D12, async (zlecane przez wątek, najwyżej 6 naraz) | 3448 / 3558 | 8087 / 6916 | 606 / 585 | 6168 / 5589 |
   | D3D12, synchronicznie | 888 / 877 | 4431 / 4905 | 78 / 87 | (przy rysowaniu) |
   | Vulkan (Dawn), async | 957 | 1610 | 135 | 148 |
   | Vulkan (Dawn), synchronicznie | 125 | 467 | 2,6 | (przy rysowaniu) |

   W pełnym przebiegu (start + klatki sceny) oba tryby wychodziły podobnie (`outdoor`: 12,1–14,6 s async, 13,0 s synchronicznie), bo async kompiluje też to, czego scena nie rysuje, a synchronicznie tylko to, co narysowane. Zysk (klatka ekranu ładowania nie stoi w czasie kompilacji) nie równoważy dłuższego ładowania. Do ponownej oceny przy nowszym Dawn: `pipeline_cache_tests --rhi=webgpu --measure-mode warmup --scenes simple` — kod był w commicie 80f591e (`startBackground`).
2. **`VK_EXT_graphics_pipeline_library` — nie robione, bo pomiar nie pokazuje zysku.** Biblioteka składa wariant (inne MSAA, formaty, cull, depth) z gotowych części w ułamku pełnej kompilacji. Pomiar (§11.5): wariant MSAA kosztuje 2,4–3,6 ms przy zimnej pamięci sterownika (0,6–0,8 ms przy ciepłej), pipeline od zera 49–58 ms — sterownik NVIDIA sam trzyma skompilowane moduły shaderów i dla wariantu stanu kompiluje tylko resztę, a warianty i tak idą w tle (rozgrzewanie po zmianie jakości). Drugi tor tworzenia pipeline'ów w backendzie (części, linkowanie, osobne klucze cache) nie miałby tu czego skrócić. Do ponownej oceny, gdy pojawi się karta / sterownik, na którym wariant kosztuje tyle co pełna kompilacja (kolumny „MSAA 4x” w `--measure-mode warmup` z zimną pamięcią sterownika).
3. **`VK_EXT_shader_object` — poza zakresem.** Bez pipeline'ów (cały stan dynamiczny), więc warianty stanu znikają, ale: inne wiązanie w całym backendzie (render graph, Frame Debugger, przechwytywanie i odtwarzanie passów), słabsze wsparcie sterowników (brak na części kart mobilnych i starszych), na niektórych kartach wolniejsze GPU, a i tak potrzebny tor z pipeline'ami dla urządzeń bez rozszerzenia i dla WebGPU. Problem, który miałby rozwiązać (przycinki od wariantów), rozwiązuje rozgrzewanie: po nim 0 pipeline'ów w trakcie gry we wszystkich scenach i wariantach testu pokrycia, na Vulkanie, Vulkanie Compat i WebGPU.
4. **Gotowe cache dla popularnych GPU w paczce gry — poza zakresem.** Dane `VkPipelineCache` są ważne tylko dla dokładnie tego samego sterownika (`pipelineCacheUUID`, sprawdzane w nagłówku), a sterowniki zmieniają się co kilka tygodni: plik z paczki przestałby działać po pierwszej aktualizacji. Pierwsze uruchomienie z rozgrzewaniem kosztuje ok. 1,1 s (MultiShowcase, zimna pamięć sterownika, RTX 3070; ekran przygotowania), drugie już nic (§11.3, §11.7). Bloby Dawn mają ten sam problem (klucz zawiera adapter i sterownik).
5. **WebGPU: warianty innych układów grup** (tekstury i samplery bez filtrowania, bufory promowane do zapisu) powstają przy pierwszym rysowaniu; klatki rozgrzewające łapią je (z wariantem przewidywanym), w grze 0 w teście pokrycia. Gra, która w trakcie wiąże coś innego niż przy rozgrzewaniu, zrobi wariant w klatce; można by zapisywać napotkane układy razem z kluczem pipeline'u (jak `PipelineKeys.txt`). Trwały cache Dawn skraca taki wariant przy następnym starcie.
6. **Prefaby spawnowane przez serwer zdalny** w buildzie gry nie są zapisywane (serwer nie działa w procesie klienta): źródłem `SpawnedPrefabs.txt` są sesje Play w edytorze i ręczne wpisy. Serwer dedykowany mógłby zapisywać plik tak samo (`setPrefabSpawnObserver` + `mapOfWorld`), ale plik musiałby trafić z serwera do paczki klienta — do zrobienia, gdy będzie taka potrzeba.
