# Profiler

Nagrywa, co silnik robi w każdej klatce - w edytorze, w serwerze i klientach trybu Play oraz w buildach gry - i pokazuje, gdzie ucieka czas:

- **Timeline**: każda klatka jako zagnieżdżone strefy na każdym wątku (tick serwera, sieć, rozgrywka, każdy system C#, passy renderowania...), z przybliżaniem;
- **Hierarchy**: strefy jednej albo kilku klatek jako tabela do sortowania: wywołania, czas całkowity, własny, maksymalny, % klatki;
- **Counters**: wartości zapisywane co klatkę (encje, wysłane bajty, zdarzenia, draw calle, czas GPU);
- **Frame Debugger** (osobne okno): render graph ostatniej klatki - passy po kolei, odrzucone passy, tekstury, czas GPU każdego passa.

Nic nie kosztuje, gdy nie nagrywa: każda strefa w silniku to jedno sprawdzenie globalnego wskaźnika, dopóki nagrywanie się nie zacznie.

## Przykład użycia

**W edytorze:** Okno → Analysis → **Profiler** (Ctrl+7) → **Record**, używaj edytora albo naciśnij Play, potem **Stop**. Kliknij klatkę na wykresie, żeby ją obejrzeć. *Save...* zapisuje nagranie jako `.meprof`; *Export for Perfetto...* zapisuje ślad Chrome dla [ui.perfetto.dev](https://ui.perfetto.dev) albo `chrome://tracing`.

**W buildach gry:** klient nagrywa po naciśnięciu **F9** (ponowne naciśnięcie kończy) do `Profiles/client-*.meprof`; serwer dedykowany z opcją `--profile [sekundy]` do `Profiles/server-*.meprof`. Otwierasz je w Profilerze edytora.

**Własne strefy w C#** - `OnTick` każdego systemu, handlery i zdarzenia są mierzone same; części wewnątrz nich zmierzysz przez [Profiler.Zone](api:Profiler.Zone):

```csharp
public sealed class AiSystem : ServerSystem
{
    public override void OnTick(float dt)
    {
        using (Profiler.Zone("AI: paths"))
            UpdatePaths();
        using (Profiler.Zone("AI: decisions"))
            Decide();
    }
}
```

**W C++** (pakiety, kod silnika) makra z `me/core/Profiler.h` (część rdzenia, więc każdy pakiet może ich używać bez zależności od tego):

```cpp
#include "me/core/Profiler.h"

void Pathfinder::update() {
    ME_PROFILE_SCOPE("Pathfinding");                 // strefa do końca bloku
    ...
    ME_PROFILE_COUNTER("Paths searched", searched);  // wartość widoczna w Counters
}
```

`ME_PROFILE_FRAME("Editor" / "Server" / "Client")` oznacza klatki w każdej pętli głównej; zdefiniowanie `ME_PROFILING=0` całkowicie usuwa strefy z kompilacji.
