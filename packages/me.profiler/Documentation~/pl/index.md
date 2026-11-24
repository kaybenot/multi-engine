# Profiler

Nagrywa, co silnik robi w każdej klatce - w edytorze, w serwerze i klientach trybu gry i w buildach gry - i pokazuje, gdzie idzie czas i pamięć; Frame Debugger pokazuje klatkę krok po kroku. Jak użyć obu do znalezienia problemu: rozdział podręcznika *Szukanie problemów z wydajnością i renderowaniem*.

| Widok | Co pokazuje |
|---|---|
| **Wykres klatek** | klatki jako słupki (czas albo dowolny licznik); klik wybiera klatkę, przeciągnięcie zaznacza zakres dla tabel; dymek rozbija CPU / GPU / czekanie; znaczniki odśmiecania C# i skoków |
| **Oś czasu** | każdą klatkę jako zagnieżdżone strefy per wątek (tick serwera, sieć, rozgrywka, każdy system C#, passy renderowania, czekanie na GPU / vsync), z plikiem i linią, tekstem albo liczbą i alokacjami C#; klik zaznacza strefę i pokazuje jej szczegóły, podwójny klik przybliża; tory **GPU** każdego render graphu z grupami passów renderera, passami i grupami etykiet na zegarze CPU (szczegóły passa otwierają go we Frame Debuggerze) |
| **Funkcje** | drzewo wywołań zakresu klatek (całkowity, własny, wywołania, GC Alloc, maks., % klatki), płaska lista z wywołującymi i wywoływanymi albo widok odwrócony; ze stref albo z *próbkowania C++* (Windows: każda funkcja C++ wątków silnika, symbole z plików PDB); wyszukiwanie, próg, najwolniejsze klatki |
| **Porównanie** | dwa zakresy klatek albo dwa nagrania, strefa po strefie |
| **Moduły** | grupy, w których pakiety rejestrują swoje metryki (renderowanie, pamięć, sieć, fizyka, nawigacja, audio, animacja, assety, UI, skrypty, twoje pakiety), jako wykresy; liczniki zaznaczonej klatki |
| **Pamięć** | migawki: sterty GPU i budżety, każda tekstura i bufor po nazwie, rozmiarze, rodzaju i twórcy, pula render graphu, sterta C#, proces; porównanie dwóch |
| **Frame Debugger** (osobne okno, Ctrl+F11) | przechwycona klatka jako drzewo grafów, grup passów, passów, grup etykiet i poleceń z czasami GPU; tekstury przed i po każdym kroku (linki Pokaż, przypinanie), stan potoku, bufory, odtworzenie do dowolnego polecenia w tle, historia piksela; *Przechwyć w RenderDoc*, gdy edytor działa pod nim |

Strefy kosztują jedno sprawdzenie globalnego wskaźnika, gdy nic nie nagrywa. [Statystyki wydajności](api:Performance) silnika (czas klatki, CPU, GPU, czekanie, pamięć, sieć, metryki pakietów i gier) działają zawsze, także bez tego pakietu; nagranie dostaje je jako liczniki.

## Przykład użycia

**W edytorze:** Okno → Analiza → **Profiler** (Ctrl+7) → **Nagrywaj**, używaj edytora albo naciśnij Graj, potem **Stop**. Kliknij klatkę na wykresie, żeby ją obejrzeć. *Plik → Zapisz...* zachowuje nagranie jako `.meprof`; *Eksportuj dla Perfetto...* zapisuje ślad Chrome dla [ui.perfetto.dev](https://ui.perfetto.dev) albo `chrome://tracing` (z torem GPU jako osobnym procesem). *Próbkowanie C++* i *Głębokie profilowanie C#* w menu *Opcje* dodają stosy wywołań kodu C++ i strefę w każdej metodzie skryptów gry.

**W buildach gry:** klient nagrywa po **F9** (drugie naciśnięcie zatrzymuje) do `Profiles/client-*.meprof`; serwer dedykowany z `--profile [sekundy]` do `Profiles/server-*.meprof`. Z `--remote-profiler [port]` (albo Ustawienia projektu → Player → *Zdalny profiler w buildach*) przycisk **Zdalnie...** w edytorze nagrywa działającą grę i czyta jej statystyki; słucha tylko na tym komputerze i wymaga tokenu, który gra wypisuje przy starcie. `--benchmark <sekundy> <plik.csv>` zapisuje statystyki każdej klatki i kończy grę.

**Własne strefy w C#** - `OnTick` każdego systemu, handlery i zdarzenia są już mierzone (z pamięcią C#, którą alokują); części wewnątrz nich mierzy [Profiler.Zone](api:Profiler.Zone):

```csharp
public sealed class AiSystem : ServerSystem
{
    static readonly Metric Decisions = Performance.Metric("AI: decisions", Unit.Milliseconds);

    public override void OnTick(float dt)
    {
        using (Profiler.Zone("AI: paths").Arg(agents.Count))   // liczba pokazywana ze strefą
            UpdatePaths();
        using (Decisions.Measure())                             // strefa i metryka w statystykach
            Decide();
    }
}
```

**W C++** (pakiety, kod silnika) makra z `me/core/Profiler.h` i metryki z `me/core/Performance.h` (część rdzenia, więc każdy pakiet może ich używać bez zależności od tego pakietu):

```cpp
#include "me/core/Performance.h"
#include "me/core/Profiler.h"

void Pathfinder::update() {
    ME_PROFILE_SCOPE("Pathfinding");                       // strefa do końca bloku (plik, linia)
    ME_PROFILE_SCOPE_TEXT("Load navmesh", file.string());  // z tekstem
    { ME_PROFILE_WAIT("Wait for jobs"); jobs.wait(); }     // pokazywane jako czekanie
    static const perf::MetricId searched = perf::metric("Pathfinding: searched", perf::Unit::Count, perf::Kind::PerFrame, "Navigation");
    perf::add(searched, count);                            // widok Moduły, statystyki, bindingi Chart
}
```

**Grupy passów** dla drzewa Frame Debuggera i toru GPU: `RGGroup group(graph, "Outline");` w C++, `using (ctx.Group("Outline")) { ... }` w funkcji renderera w C# (rozdział podręcznika, *Grupuj passy*).

`ME_PROFILE_FRAME("Editor" / "Server" / "Client")` oznacza klatki w każdej pętli głównej; zdefiniowanie `ME_PROFILING=0` usuwa wszystkie strefy z kompilacji.

**Asystenci AI (MCP):** `profiler_record`, `profiler_start` / `profiler_stop`, `performance_stats`, `frame_capture`, `frame_debugger_inspect`.
