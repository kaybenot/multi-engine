# Interakcje (me.interactions)

Rozstrzyganie szybkich interakcji między encjami (cios, strzał, chwyt) tak, jak widziała je jedna ze stron. Silnik nie wie, czym jest trafienie, blok czy parowanie: kod gry **zgłasza** interakcję (źródło, cel, typ, chwila kontaktu, dane) i **rozstrzyga** ją własną regułą — resolverem, czystą funkcją kontekstu, która zwraca wynik. Silnik decyduje, **kiedy** i **w czyim widoku**.

## Polityki sędziowania

Typy interakcji definiuje projekt (**Ustawienia projektu → Interactions**, w C# `InteractionTypes.*`), każdy z polityką:

| Polityka | Ocena | Przykład |
|---|---|---|
| `TargetView` | tak, jak widział cel: jego opóźnienie grupy i jego wejścia do chwili, w której zobaczył kontakt | blok, parowanie, unik |
| `SourceView` | tak, jak widziało źródło | celowanie strzałem |
| `ServerTime` | na czasie serwera, bez kompensacji | AI, otoczenie |

Strona bez klienta (AI) nie ma opóźnienia widoku: `TargetView` z celem AI to `ServerTime`.

## Przebieg

1. Kod gry na serwerze wykrywa kontakt (sweep wolumenu akcji, pocisk) i woła [Interactions.Request](api:Interactions.Request).
2. Interakcja czeka, aż serwer ma **wszystkie wejścia sędziującego** do chwili, w której zobaczył on kontakt (watermark strumienia wejść), albo aż minie **limit kompensacji** typu (domyślnie 200 ms po tej chwili; wtedy bez brakujących wejść: przetrzymane pakiety nie dają obrony).
3. Resolver ([InteractionResolver](api:InteractionResolverAttribute)) dostaje [InteractionContext](api:InteractionContext): strony tak, jak widział je sędziujący, chwilę, w której to widział (`JudgeTime`), jego wejścia (`ctx.Inputs`), informację o przerwaniu akcji źródła przed albo po kontakcie.
4. Wyniki są stosowane w stałej kolejności (chwila w widoku sędziującego, priorytet typu, źródło, cel, numer) i idą jako [InteractionResolved](api:InteractionResolved) do kodu gry na serwerze i do każdego klienta, który widzi stronę.

Klient sędziującego dostaje zgłoszenie od razu i liczy **ten sam resolver na tych samych danych** w chwili, w której widzi kontakt: pokazuje wynik natychmiast ([InteractionPredicted](api:InteractionPredicted)). Jeśli serwer zdecyduje inaczej, `InteractionResolved` przychodzi z `Corrected`.

## Przykład

```csharp
// Scripts/Shared: reguła gry (serwer i klient sędziującego)
public static class CombatRules
{
    [InteractionResolver(InteractionTypes.Hit)]
    static InteractionResult Hit(in InteractionContext ctx)
    {
        if (ctx.SourceInterrupted && !ctx.SourceInterruptedAfterView) return InteractionResult.Of(Outcomes.None);
        if (Actions.IsInWindow(ctx.Target, ActionTags.Parry, ctx.JudgeTime)) return InteractionResult.Of(Outcomes.Parried);
        return InteractionResult.Of(Outcomes.Hit);
    }
}

// Scripts/Server: zgłoszenie przy kontakcie, wynik przy rozstrzygnięciu
public sealed class CombatSystem : ServerSystem
{
    [Handler] void OnAction(in ActionEvent e)
    {
        if (e.Name == "hit" && FindTarget(e.Entity) is { } target)
            Interactions.Request(e.Entity, target, InteractionTypes.Hit, e.Time);
    }
    [Handler] void OnResolved(in InteractionResolved r)
    {
        if (r.Outcome == Outcomes.Hit) World.Get<Health>(r.Target).Value -= 10;
    }
}
```

## Reguła przyczynowości (1v1v1)

Liczy się to, co widział sędziujący. Jeśli trzecia encja przerwała akcję źródła **przed** chwilą kontaktu (w osi sędziującego — ta sama kolejność co na osi serwera), cios nie doszedł: kontekst ma `SourceInterrupted` bez `SourceInterruptedAfterView`. Przerwanie **po** kontakcie daje `SourceInterruptedAfterView`: gra sama decyduje, czy to wymiana ciosów.

## Narzędzia

Narzędzie MCP `interaction_log` zwraca ostatnie rozstrzygnięcia z powodami (typ, polityka, sędziujący, chwila zobaczenia kontaktu, opóźnienie widoku, czy wejścia były kompletne, wynik i kod powodu gry, ile serwer czekał). Okno Instances pokazuje oczekujące, rozstrzygnięte, rozstrzygnięte na limicie i koszt na tick.


## Widzowie i zatrzymanie elastyczne

Każdy klient, który widzi którąś ze stron, dostaje zdarzenie [InteractionContact](api:InteractionContact), gdy kontakt pokazuje się na jego ekranie (jego widok źródła doszedł do chwili kontaktu; sędzia: w chwili, w której go zobaczył). To moment na neutralny efekt i na [Presentation.HitStop](api:Presentation.HitStop) z numerem interakcji: strony stoją, aż przyjdzie wynik, i nikt nie widzi zmiany wyniku. Wynik przychodzi jako [InteractionResolved](api:InteractionResolved) (u sędziego wcześniej [InteractionPredicted](api:InteractionPredicted)).

```csharp
[Handler] void OnContact(in InteractionContact c)
{
    Span<EntityId> parties = stackalloc EntityId[] { c.Source, c.Target };
    Presentation.HitStop(parties, 50, 220, c.Id);  // co najmniej 50 ms, do wyniku, najwyżej 220 ms
}
```

## Narzędzia

- **Okno → Network → Interaction Debugger**: oś czasu rozstrzygnięć (kontakt na osi serwera, chwila, w której sędzia go zobaczył, opóźnienie jego widoku, jego wejścia i watermark), tabela z powodami i predykcje każdego sędziego; nagrywanie w trybie gry i zapis sesji do `Saved/InteractionSessions` do odtworzenia później.
- **Gizmos → Pokaż grupy wysokiej wierności / Pokaż ostatnie interakcje**: grupy i strony ostatnich interakcji w widoku sceny.
- Narzędzia MCP: `interaction_log`, `net_simulate` (warunki sieci per klient), `net_telemetry`.

## Przykład

**Interaction Sandbox** (Okno → Pakiety → Interactions → Import): Twoja postać, szermierz AI i łucznik AI, cios z oknem obrony i strzała, którą można odbić. Reguły walki są w kodzie przykładu (`SandboxRules.cs`). Opis tego, kto co widzi: podręcznik „Co widzi źródło, cel i widz”, krok po kroku: samouczek „Szybkie interakcje w sieci”.
