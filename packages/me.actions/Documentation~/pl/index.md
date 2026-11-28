# Akcje (me.actions)

Akcje czasowe do szybkiej rozgrywki w sieci: plik `.action` ma długość, ścieżki **przedziałów z tagami**, **zdarzenia**, **root motion** i **wolumeny** (trajektorię kości albo broni jako ciąg kapsuł), wypiekane z klipu animacji. Każda maszyna liczy akcję z jej czasu startu, na liczbach całkowitych (czas sieciowy w µs), więc serwer i każdy klient odpowiadają tak samo na pytanie „czy akcja była w przedziale X w chwili T”. Akcja idzie siecią jako **jedna niezawodna zmiana** komponentu [ActionState](api:ActionState) przy starcie (i przy przerwaniu), nigdy co tick.

Silnik nie wie, czym jest parowanie, blok czy unik: projekt nazywa swoje tagi (**Ustawienia projektu → Actions**, w C# `ActionTags.*`), a kod gry pyta [Actions.IsInWindow](api:Actions.IsInWindow).

## Przykład

```csharp
// Scripts/Shared: reguła wspólna dla serwera i klienta
public static class Combat
{
    public static bool Blocked(EntityId defender, long contactTime) =>
        Actions.IsInWindow(defender, ActionTags.Block, contactTime);
}

// Scripts/Server: start ataku z wejścia gracza, w chwili, w której nacisnął
public sealed class AttackSystem : ServerSystem
{
    int _attack;
    public override void OnStart() => _attack = Inputs.Channel(InputActions.Player.Attack);
    public override void OnTick(float dt)
    {
        foreach (var (player, hero) in Heroes())
            foreach (var e in Inputs.ThisTick(player))
                if (e.Channel == _attack && e.Pressed) Actions.Start(hero, World.Get<Hero>(hero).Slash, at: e.Time);
    }
}

// Scripts/Client: właściciel startuje akcję od razu (przewidywanie), z czasem wejścia
public sealed class AttackInput : ClientSystem
{
    public override void OnTick(float dt)
    {
        if (Input.Action(InputActions.Player.Attack).WasPressed && OwnHero() is { } hero)
            Actions.Start(hero, World.Get<Hero>(hero).Slash, at: NetTime.Now);
    }
}
```

Akcja wejścia `Attack` ma zaznaczone **Sieć (strumień wejść)**, więc serwer dostaje wciśnięcie z dokładnym czasem ([Inputs](api:Inputs)). Start na serwerze jest cofany do tego czasu (najwyżej o **Maksymalne cofnięcie**, domyślnie 250 ms); start przewidziany przez właściciela ma ten sam czas, więc serwer go potwierdza. Start, którego serwer nie wykonał, cofa się po czasie ok. jednego RTT.

## Plik .action

Tworzenie: **Utwórz → Action** w oknie Projekt. Dwuklik otwiera okno **Action** (Okno → Gameplay → Action):

- **oś czasu**: ścieżka na tag (wybór z tagów projektu), przedziały: dwuklik dodaje, przeciąganie przesuwa, krawędzie zmieniają długość, prawy klik usuwa; wiersz zdarzeń (czerwone: serwerowe, rozgrywka; niebieskie: kosmetyczne, tylko klienci),
- **klip**: plik modelu albo `.clip` (przeciągnij z okna Projekt) i nazwa klipu (pusta: pierwszy klip pliku); klip akcji gra się na encji z `AnimationPlayer` od chwili startu akcji (spóźniony start wchodzi we właściwej fazie). Na encji, której `Animator` gra, klip nakłada się na pozę maszyny stanów do końca akcji (`AnimationPlayer.EndTick`, przesuwany wcześniej, gdy akcję przerwano), a potem wygasa w czasie `fade` odtwarzacza; akcja zaraz po akcji (combo) przenika się między klipami; **Maska ciała** (`clip.mask`: `upperBody`, `lowerBody`, `head`, `arms`, `leftArm`, `rightArm`, `legs`) ogranicza klip nad `Animatorem` do tych kości, więc blok albo cios górną połową ciała zostawia nogi lokomocji,
- **root motion**: brak, ręczne klucze albo **wypiekane z klipu**,
- **wolumeny**: kość, promień i odcinek w przestrzeni kości; **Wypiecz z klipu** zapisuje ich położenie 60 razy na sekundę (kapsuły w przestrzeni encji na starcie akcji; odcinek jest w metrach w przestrzeni kości bez jej skali, tak jak `Attachment` stawia broń), więc serwer liczy trafienia bez póz,
- **podgląd**: zaznaczona w scenie encja z modelem pokazuje klip w chwili głowicy, z wolumenami i ścieżką root motion; Ctrl+Z cofa zmiany.

Plik jest czytelnym JSON-em (`length`, `clip`, `tracks`, `events`, `rootMotion`, `volumes`); edytor kompiluje go do `Library/Imported/<id>.action` (build gry kopiuje skompilowane akcje serwerowi i klientom). Asystent AI zmienia go narzędziem MCP `action_asset`.

## API

| Chcesz | Użyj |
|---|---|
| wystartować / przerwać akcję | [Actions.Start](api:Actions.Start), [Actions.Interrupt](api:Actions.Interrupt) |
| czy akcja encji była w przedziale tagu w chwili T | [Actions.IsInWindow](api:Actions.IsInWindow) |
| chwilę, w której klient pokazuje encję (swoje: teraz, cudze: z opóźnieniem) | [Actions.ViewTime](api:Actions.ViewTime) |
| przebieg akcji w chwili T (start, koniec, seed, parametr) | [Actions.RunAt](api:Actions.RunAt) |
| root motion między fazami | [Actions.RootMotion](api:Actions.RootMotion) |
| kapsuły wolumenu między fazami (do sweepów) | [Actions.Sweep](api:Actions.Sweep) |
| zdarzenia akcji | `[Handler] void OnAction(in ActionEvent e)` ([ActionEvent](api:ActionEvent)) |

Serwer emituje zdarzenia oznaczone jako serwerowe, gdy czas akcji je mija; klienci emitują wszystkie zdarzenia na osi czasu, na której pokazują encję. Okno Instances pokazuje liczbę encji z akcjami, starty, przerwania, zdarzenia i koszt na tick.
