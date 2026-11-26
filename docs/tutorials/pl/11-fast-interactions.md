# 10. Szybkie interakcje w sieci: blok, który liczy się tak, jak go widziałeś

Na planszy stanie manekin treningowy, który co półtorej sekundy wyprowadza cios. Gracz broni się klawiszem: jeśli zasłonił się w porę **na swoim ekranie**, cios jest zablokowany, niezależnie od pingu. Klient gracza zna wynik od razu (przewiduje go tym samym kodem co serwer), a w chwili kontaktu obie postacie zatrzymują się na moment, dopóki wynik nie przyjdzie. Reguła walki (co blokuje, co trafia) to Twój kod: silnik mówi tylko, kto co widział i kiedy.

| Pojęcie | Co to jest |
|---|---|
| **akcja** (`.action`) | ruch z osią czasu i nazwanymi oknami (np. okno `Guard` przez pierwsze 180 ms) |
| **interakcja** | zdarzenie między dwiema encjami w chwili kontaktu (cios, strzała), rozstrzygane przez kod gry |
| **sędzia** | gracz, którego widok się liczy; `TargetView`: cel — to, co widział cel |
| **grupa wysokiej wierności** | encje blisko siebie (`NetFidelity`): każdy klient pokazuje je z jednym, małym opóźnieniem, a serwer pamięta ich historię |

Co dokładnie widzi każda strona: [Co widzi źródło, cel i widz](source-target-watcher.md).

## Ustawienia projektu

1. **Okno → Pakiety**: włącz `me.actions` i `me.interactions`.
2. **Ustawienia projektu → Input**, mapa `Player`: dodaj akcję `Guard` (przycisk, np. klawisz `F`) i zaznacz **Sieć (strumień wejść)**: serwer dostanie każde wciśnięcie z chwilą, w której je odczytano.
3. **Ustawienia projektu → Actions**: dodaj tagi `Attack` i `Guard`.
4. **Ustawienia projektu → Interactions**: dodaj typ `Slash`, oceniany **TargetView**, limit kompensacji `200 ms`.

## Dwie akcje

1. W oknie Projekt: **Utwórz → Akcja**, nazwa `Slash.action`. W oknie Akcja ustaw długość `0.7 s` i dodaj ścieżkę `Attack` z zakresem `0.30–0.38 s`: wtedy ostrze trafia.
2. **Utwórz → Akcja**, `Guard.action`: długość `0.5 s`, ścieżka `Guard` z zakresem `0–0.18 s`: tyle trwa skuteczna zasłona.

## Manekin i gracz w grupie

1. **Encja → Obiekt 3D → Sześcian**, nazwa `Dummy`, Pozycja `0, 0, 2`, Skala `0.8, 1.8, 0.8`.
2. Dodaj mu komponent **NetFidelity** (Reach `3`): z każdym, kto podejdzie na 3 m, tworzy grupę wysokiej wierności.
3. Otwórz `Player.prefab` i też dodaj **NetFidelity** (Reach `3`) i **HistoryShape** (promień `0.4`, wysokość `1.8`).

W `Scripts/Shared` utwórz plik `Sparring.cs`: komponent manekina i reguła ciosu. Reguła jest wspólna, bo liczą ją obie strony.

```csharp
using MultiEngine;

namespace PierwszaGra;

/// <summary>Manekin treningowy: co wyprowadza, czym gracz się zasłania.</summary>
[Component]
public partial struct Sparring : IComponent
{
    [AssetType(AssetKind.Action)] public AssetRef Slash;
    [AssetType(AssetKind.Action)] public AssetRef Guard;
    public float Timer;
}

public static class SparringRules
{
    public const uint Hit = 1, Blocked = 2;

    // Cel sędziuje: JudgeTime to chwila, w której zobaczył kontakt na swoim ekranie.
    [InteractionResolver(InteractionTypes.Slash)]
    static InteractionResult Slash(in InteractionContext ctx) =>
        Actions.IsInWindow(ctx.Target, ActionTags.Guard, ctx.JudgeTime) ? InteractionResult.Of(Blocked) : InteractionResult.Of(Hit);
}
```

Dodaj `Dummy` komponent **PierwszaGra → Sparring** i przeciągnij `Slash.action` i `Guard.action` na jego pola.

## Serwer: zasłona z chwili wciśnięcia, cios w chwili kontaktu

W `Scripts/Server` utwórz system `SparringSystem`:

```csharp
using System.Collections.Generic;
using System.Numerics;
using MultiEngine;

namespace PierwszaGra;

public sealed class SparringSystem : ServerSystem
{
    readonly List<(EntityId Source, EntityId Target, long Contact)> _blows = new();
    int _guard;

    public override void OnStart() => _guard = Inputs.Channel("Player/Guard");

    public override void OnTick(float dt)
    {
        foreach (var dummy in World.Query<Sparring>())
        {
            var s = World.Get<Sparring>(dummy);  // kopia: Actions.Start dodaje encjom komponenty
            // gracze: zasłona od chwili, w której gracz ją wcisnął (nie od chwili, w której dotarła)
            foreach (var hero in World.Query<CharacterController>())
                foreach (var e in Inputs.ThisTick(World.OwnerOf(hero)))
                    if (e.Channel == _guard && e.Pressed) Actions.Start(hero, s.Guard, at: e.Time);

            // manekin: cios co 1,5 s w najbliższego gracza; kontakt w oknie Attack
            ref float timer = ref World.Get<Sparring>(dummy).Timer;
            if ((timer -= dt) > 0) continue;
            timer = 1.5f;
            var target = Nearest(dummy);
            if (!target.IsValid) continue;
            long start = Actions.Start(dummy, s.Slash);
            if (start != NetTime.None && Actions.NextWindow(s.Slash, ActionTags.Attack, 0, out long begin, out _))
                _blows.Add((dummy, target, start + begin));
        }
        // ostrze dochodzi do celu: interakcja w tej chwili
        for (int i = _blows.Count - 1; i >= 0; i--)
            if (NetTime.Now >= _blows[i].Contact)
            {
                Interactions.Request(_blows[i].Source, _blows[i].Target, InteractionTypes.Slash, _blows[i].Contact);
                _blows.RemoveAt(i);
            }
    }

    [Handler]
    void OnResolved(in InteractionResolved r) =>
        Log.Info(r.Outcome == SparringRules.Blocked ? "Zablokowane!" : "Trafienie");

    EntityId Nearest(EntityId from)
    {
        var at = World.Get<Transform>(from).Position;
        EntityId best = EntityId.None;
        float distance = 3f;
        foreach (var hero in World.Query<CharacterController>())
        {
            float d = Vector3.Distance(at, World.Get<Transform>(hero).Position);
            if (d < distance) (best, distance) = (hero, d);
        }
        return best;
    }
}
```

Najważniejsze są dwie chwile: `Actions.Start(..., at: e.Time)` uruchamia zasłonę od momentu wciśnięcia na ekranie gracza, a `Interactions.Request(..., contact)` pyta o interakcję w chwili, w której ostrze dochodzi do celu. Serwer czeka, aż ma wejścia gracza do chwili, w której ten zobaczył kontakt (najwyżej 200 ms), i wtedy woła `SparringRules.Slash`.

## Klient: moment zatrzymania

W `Scripts/Client` utwórz system `SparringEffects`:

```csharp
using System;
using MultiEngine;

namespace PierwszaGra;

public sealed class SparringEffects : ClientSystem
{
    // kontakt widać na tym ekranie: obie postacie stoją, aż przyjdzie wynik (50–220 ms)
    [Handler]
    void OnContact(in InteractionContact c)
    {
        Span<EntityId> both = stackalloc EntityId[] { c.Source, c.Target };
        Presentation.HitStop(both, 50, 220, c.Id);
    }

    // klient sędziującego zna wynik od razu
    [Handler]
    void OnPredicted(in InteractionPredicted p) =>
        Log.Info(p.Outcome == SparringRules.Blocked ? "Blok (od razu)" : "Trafiony (od razu)");
}
```

## Sprawdź przy złej sieci

1. W **Ustawieniach gry** ustaw 2 klientów, a w **Symulowanej sieci** zaznacz *per klient*: klient 0 — preset *Dobra (20 ms)*, klient 1 — *Słaba (150 ms)*.
2. Naciśnij **Play** i podejdź do manekina obiema postaciami. Zasłoń się (`F`), gdy ostrze opada na Twoim ekranie: blok liczy się tak samo przy 20 i przy 150 ms.
3. **Okno → Network → Interaction Debugger** pokazuje każde rozstrzygnięcie: kto sędziował, ile później zobaczył kontakt, czy miał komplet wejść i co przewidział jego klient.

## Co dalej

Strzały, które można odbić: pakiet [me.projectiles](package:me.projectiles). Pełny przykład z AI i strzałami: **Okno → Pakiety → Interactions → Interaction Sandbox → Import**.

[Actions.Start](api:Actions.Start), [Actions.IsInWindow](api:Actions.IsInWindow), [Interactions.Request](api:Interactions.Request), [InteractionResolver](api:InteractionResolverAttribute), [Presentation.HitStop](api:Presentation.HitStop), [Inputs.ThisTick](api:Inputs.ThisTick), [NetFidelity](api:NetFidelity), strony pakietów [Actions](package:me.actions) i [Interactions](package:me.interactions).
