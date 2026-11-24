# 8. Własna nakładka wydajności w grze

Licznik klatek w rogu, wykres czasów klatki z kolorowymi słupkami, ping i wykres wartości twojej gry: najpierw kilkoma linijkami C#, potem jako dokument UI, który gracz otwiera skrótem. Wszystko czyta [statystyki wydajności](api:Performance) silnika, które każda gra ma przez cały czas (bez profilera, także w buildach gry i na serwerze dedykowanym).

| Pojęcie | Co to jest |
|---|---|
| **statystyka** | wartość, którą silnik mierzy co klatkę: `Stat.FrameTime`, `Stat.Fps`, `Stat.Ping`, `Stat.GpuFrame`, ... |
| **metryka** | wartość twojej gry, mierzona tak samo: `Performance.Metric("Enemies")` |
| **DebugHud** | tekst i wykresy w rogu widoku gry bez dokumentu UI: do szybkich sprawdzeń |
| **Chart** | element dokumentów UI (`.meui`): linie, słupki, histogramy, powiązane ze statystyką albo wypełniane z kodu |

## Licznik klatek w kilku linijkach

Utwórz system klienta (Projekt → Utwórz → Skrypt C# → System klienta) i wywołuj `DebugHud` co klatkę:

```csharp
using MultiEngine;

namespace Game;

public sealed class FpsCounter : ClientSystem
{
    public override void OnTick(float dt)
    {
        var fps = Performance.Stats(Stat.Fps, 60);             // ostatnie 60 klatek
        DebugHud.Value("FPS", fps.Average);
        DebugHud.Value("1% low", fps.Low1Percent);
        DebugHud.Graph("Frame time", Stat.FrameTime, ChartKind.Bars, max: 33.3f, warn: 16.7f, bad: 33.3f);
        DebugHud.Value("Ping", Performance.Value(Stat.Ping), "ms");
    }
}
```

Naciśnij Graj: w rogu widać średnie FPS, „1% low” (najwolniejsze klatki: to, co gracz czuje jako przycięcia), słupek na każdą klatkę, zielony poniżej 16,7 ms (60 FPS), żółty do 33,3 ms, czerwony powyżej, i ping do serwera. Odczyt statystyk nic nie alokuje, więc może iść co klatkę.

## Wykres własnej wartości

Metrykę rejestruje się raz i ustawia (albo mierzy) co klatkę. Tutaj: ilu przeciwników żyje i ile trwa ich AI.

```csharp
using MultiEngine;

namespace Game;

public sealed class EnemyStats : ClientSystem
{
    static readonly Metric Enemies = Performance.Metric("Enemies");
    static readonly Metric Ai = Performance.Metric("Enemy AI", Unit.Milliseconds);

    public override void OnTick(float dt)
    {
        Enemies.Set(World.Query<Enemy>().Length);
        using (Ai.Measure())
            ThinkAboutEnemies();

        DebugHud.Graph("Enemies", Enemies);
        DebugHud.Metric(Ai);                                    // Enemy AI 0.4 ms  avg 0.38  p99 0.9
    }

    void ThinkAboutEnemies() { /* AI gry */ }
}

[Component]
public partial struct Enemy : IComponent
{
    public int Hp;
}
```

Ta sama metryka jest też strefą w nagraniach profilera, licznikiem w jego widoku Moduły (grupa *Game*) i serią, którą każdy `Chart` pokaże po nazwie „Enemy AI”.

## Nakładka jako dokument UI

Dla czegoś, co widzą gracze, zrób dokument UI (Projekt → Utwórz → Dokument UI) i otwórz go w Kreatorze UI:

1. Dodaj **Text** o nazwie `Fps` w prawym górnym rogu (preset kotwic: góra, prawo).
2. Dodaj pod nim **Chart** (Dodaj → Chart). Nowy wykres to od razu wykres czasu klatki: rodzaj *Słupki*, jedna seria ze źródłem *Frame time*, zakres *Automatyczny, co najmniej* 33,3, progi 16,7 (60 FPS) i 33,3 (30 FPS), *Kolor według progów*. W Kreatorze UI pokazuje czasy klatki samego edytora.
3. Dodaj drugi **Chart**, rodzaj *Linia*, seria *Ping* ze źródłem *Ping*, *Legenda* włączona.

Wykresy nie potrzebują kodu: serie ze źródłem wypełniają się same co klatkę. Tekst i skrót to kilka linijek:

```csharp
// wygenerowane stałe dokumentu: UiDocuments.PerfOverlay.Asset, UiDocuments.PerfOverlay.Fps
public sealed class PerfOverlaySystem : ClientSystem
{
    EntityId _overlay;
    bool _shown;

    public override void OnStart() =>
        _overlay = Ui.Open(UiDocuments.PerfOverlay.Asset, order: 100, flags: UiFlags.PassThrough | UiFlags.Hidden);

    public override void OnTick(float dt)
    {
        if (Input.Action("Debug/PerformanceOverlay").WasPressed)
        {
            _shown = !_shown;
            Ui.Show(_overlay, _shown);
        }
        if (_shown)
            Ui.SetText(_overlay, UiDocuments.PerfOverlay.Fps, $"{Performance.Stats(Stat.Fps, 60).Average:0} FPS");
    }
}
```

Dodaj akcję `PerformanceOverlay` do mapy akcji `Debug` w Ustawieniach projektu → Wejście i przypisz jej klawisz (gracz może go zmienić jak każdej akcji).

Wartości gry na wykresie bez metryki: zostaw serię bez źródła i podawaj wartości z kodu:

```csharp
var chart = Ui.Chart(_overlay, UiDocuments.PerfOverlay.Economy);
chart.Series("Gold").Push(player.Gold);          // jedna wartość na klatkę albo tick
chart.Series("Prices").SetData(lastHourPrices);   // albo cała tablica
```

## Gotowa nakładka

Menedżer pakietów → UI → Przykłady → **Performance Overlay** importuje kompletną nakładkę do przerobienia: poziomy (wyłączona, FPS, kompaktowa, pełna), skrót, róg (Shift + skrót), słupki czasu klatki, rozbicie klatki (CPU i czekanie skumulowane), ping i utrata pakietów, pamięć i ostatnie skoki z przyczynami.

## W buildach gry

`DebugHud` i nakładka z przykładu działają w edytorze. W buildzie gry tylko z włączonym Ustawienia projektu → Player → **Nakładka debug w buildach** albo gdy gra startuje z `--debug-hud`: ty decydujesz, czy gracze mogą ją otworzyć (np. żeby zgłosić problem z konkretnymi liczbami). Samo `Performance` jest zawsze.

Porównanie dwóch wersji gry: `MojaGra.exe --benchmark 30 wyniki.csv` gra 30 sekund, zapisuje statystyki każdej klatki i kończy; `wyniki.summary.csv` ma średnie i percentyle.
