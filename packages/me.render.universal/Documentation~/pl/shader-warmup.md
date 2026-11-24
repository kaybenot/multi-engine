# Rozgrzewanie shaderów i pamięć podręczna pipeline'ów

## Skąd biorą się przycinki na nowym sprzęcie

Shadery gry są kompilowane wcześniej (Slang → SPIR-V / WGSL, przy budowaniu albo w edytorze), więc gra nie kompiluje shaderów ze źródeł. Ostatni krok robi jednak sterownik karty gracza: zamienia SPIR-V na kod maszynowy *tej* karty, osobno dla każdego **pipeline'u** (shader + formaty celów + MSAA + stan głębi, cull, blendingu). Dzieje się to przy pierwszym użyciu i trwa od kilku do kilkudziesięciu milisekund — dłużej niż cała klatka. Stąd przycinka, gdy pierwszy raz pojawia się nowy materiał, efekt czy kaskada cieni.

U autora gry zwykle tego nie widać: sterownik ma własną pamięć skompilowanych shaderów, wypełnioną podczas tworzenia gry. Gracz z nową kartą, po aktualizacji sterownika albo po zmianie MSAA ma ją pustą. Kodu maszynowego nie da się dołączyć do gry, bo zależy od karty i wersji sterownika gracza. Silnik robi więc dwie rzeczy:

- **Rozgrzewanie**: tworzy pipeline'y, zanim będą potrzebne — przy pierwszym uruchomieniu, pod ekranem ładowania każdej mapy albo w tle — na kilku wątkach naraz.
- **Trwała pamięć podręczna**: wynik trafia na dysk gracza (`%LOCALAPPDATA%\<firma>\<gra>\ShaderCache` na Windows, `~/.cache/<firma>/<gra>/ShaderCache` na Linuksie; w edytorze `Library/ShaderCache`), więc następne uruchomienie tylko go wczytuje.

## Ustawienia (Project Settings → Rendering → Shader Warmup)

| Ustawienie | Co robi |
|---|---|
| **At first launch** | ekran „Przygotowywanie shaderów” przy starcie, gdy pamięć podręczna jest pusta albo nieważna (pierwsze uruchomienie, nowa karta, sterownik, wersja gry): pipeline'y silnika dla bieżącej jakości, zapisane klucze i „Always warm” |
| **On map load** | pod ekranem ładowania każdej mapy: materiały, shader graphy i efekty wizualne z jej scen, komórek streamingu i prefabów (także tych, które gra tworzy z kodu: zapisane w Play), potem dwie klatki z kamery gracza (po cięciu kamery i następna) kompilujące resztę |
| **In the background** | to samo co przy pierwszym uruchomieniu, przy każdym starcie, bez ekranu (gra działa) |
| **Missing pipeline** | co, gdy w trakcie gry pipeline'u jednak brakuje: *Wait* — kompilacja od razu (poprawny obraz, możliwa przycinka); *Skip until ready* — kompilacja w tle, obiekt nie jest rysowany przez kilka klatek. Materiał może to nadpisać (`"missingPipeline": "wait" \| "skip"` w pliku `.mat`). Efekty wizualne zawsze pojawiają się dopiero, gdy są gotowe |
| **Record keys in Play** | tryb Play zapisuje pipeline'y materiałów utworzone w trakcie gry do `ProjectSettings/PipelineKeys.txt` (warianty, których nie da się ustalić z ustawień), a prefaby, które serwer tworzy z kodu (`World.Instantiate`), do `ProjectSettings/SpawnedPrefabs.txt` — osobno dla każdej mapy, wiersz `<prefab> <mapa>`, można dopisywać ręcznie. Build gry dołącza oba pliki do `Content/`: klucze rozgrzewa przy pierwszym uruchomieniu, materiały i efekty prefabów razem z ich mapą |
| **Always warm** | materiały, shader graphy, efekty albo foldery (np. `Assets/UI`), do których nie odwołuje się żadna mapa |
| **Compile threads**, **Cache size limit** | wątki kompilacji (0 = automatycznie), limit pliku pamięci podręcznej |
| **Built-in screen** | wbudowany ekran z paskiem postępu (EN/PL według języka systemu); wyłączony: gra rysuje własny |

Domyślnie: *At first launch* + *On map load*, *Wait*. Ta sama sekcja pokazuje stan pamięci podręcznej edytora i przyciski **Clear cache**, **Warm up now** i **Simulate first launch** (czas w logu).

## Poradnik: ekran przygotowania shaderów przy pierwszym uruchomieniu

Wbudowany ekran wystarcza większości gier. Żeby narysować własny (logo, wskazówki, animacja), wyłącz **Built-in screen** i w systemie klienta:

```csharp
using MultiEngine;

public sealed class PreparingShadersScreen : ClientSystem
{
    public override void OnTick(float dt)
    {
        // pierwsze uruchomienie (nowa karta, sterownik, wersja gry) i trwa rozgrzewanie
        bool preparing = ShaderWarmup.IsFirstLaunch && ShaderWarmup.IsRunning;
        float progress = ShaderWarmup.Progress;   // 0..1
        // z tych dwóch wartości pokaż / ukryj własny ekran gry (np. dokument UI z paskiem postępu)
    }

    [Handler]
    void OnWarmupDone(in ShaderWarmupCompleted e) =>
        Log.Info($"shaders ready: {e.Pipelines} pipelines in {e.Seconds:0.0} s");
}
```

Gdy gra chce rozgrzać coś więcej (poziom, do którego gracz zaraz wejdzie, shader używany tylko ze skryptu):

```csharp
WarmupHandle h = ShaderWarmup.Begin(WarmupScope.Map("Crypt") | WarmupScope.Recorded);
ShaderWarmup.Prewarm(myEffectMaterial);
...
if (h.IsDone) EnterLevel();   // h.Progress, h.Cancel()
```

`ShaderWarmup.Progress` i `h.Progress` nigdy się nie cofają (także gdy krok znajdzie więcej pipeline'ów do skompilowania albo dojdzie następne rozgrzewanie), więc pasek może pokazywać je wprost.

W opcjach gry warto dać przycisk „Wyczyść pamięć shaderów” (`ShaderWarmup.ClearCache()`): następne uruchomienie przygotuje shadery od nowa. Statystyki do nakładki debug: `Graphics.PipelineStats` (ile pipeline'ów, ile w trakcie gry, trafienia w pamięć podręczną). Na serwerze dedykowanym (bez grafiki) całe API jest bezpieczne i nic nie robi.

## Renderer features

Feature, który rysuje obiekty z innym testem głębi, cullingiem albo materiałem (Render Objects, obrys, „widzenie przez ściany”) albo materiał pełnoekranowy, używa pipeline'ów, których nie da się wyliczyć z ustawień jakości: każda taka kombinacja to osobny pipeline, kompilowany przy pierwszym rysowaniu. Feature deklaruje je w `Prewarm` (C#) / `prewarm` (C++) tymi samymi ustawieniami, co w `Record`; rozgrzewanie woła to po `Create`, a wariant bez materiału zastępczego dostaje każdy materiał kolejki — załadowany teraz i ładowany później przez rozgrzewanie mapy. Wbudowane Full Screen Pass i Render Objects robią to same.

```csharp
public override void Prewarm(PrewarmContext ctx)
{
    ctx.DrawRenderers(new DrawRenderersSettings(RenderQueue.Opaque) { DepthTest = DepthTest.Greater, DepthWrite = false });
    ctx.FullScreen(_effect!);   // materiał z Create
}
```

C++: `void prewarm(FeaturePrewarm& warm) override` z `warm.drawRenderers(settings)` i `warm.fullScreen(material)`; własne pipeline'y feature'a utworzone tutaj kompilują się w tle (zakres `rhi::AsyncPipelines`).

## Jak to sprawdzić

- Log klienta (z **Debug HUD in builds** albo `--pipeline-warnings`): `pipeline '<nazwa>' (<klucz>) created during gameplay (X ms) at <plik:linia>: add it to the shader warm-up`.
- Profiler: strefy „Pipeline compile” (z nazwą pipeline'u), wątki „Pipelines N”, licznik „Pipelines created” na osi czasu.
- Frame Debugger: przy pipeline'ie wybranego draw / dispatch — „Created in this frame (X ms)”, jeśli klatka go kompilowała.
- Asystent AI: narzędzie MCP `shader_warmup_status` (stan, liczby, ostatnie pipeline'y utworzone w trakcie gry).
- `--record-pipelines <plik>` w buildzie gry dopisuje klucze z sesji testowej (format `PipelineKeys.txt`).

## W C++

`SceneRenderer::prewarmEngine()`, `prewarmMaterial(asset)`, `prewarmEffect(asset)`, `prewarmRecipe(...)`, `setMissingPipelinePolicy(...)`; kroki i postęp: `me/render/ShaderWarmup.h`; całość dla widoku gry (tryby z ustawień, ekran, most dla C#): `me/render/GameWarmup.h`. Rozszerzenia renderera (`RendererExtension`) zgłaszają swoje pipeline'y w `prewarm(const ExtensionPrewarm&)`: wołają swoje gettery, a zakres `rhi::AsyncPipelines` przenosi kompilację na wątki. Moduł bez `prewarm` działa, ale test `pipeline_cache_tests` (w `build.bat test`) to wykryje. Mechanizm RHI: [Grafika](package:me.graphics).
