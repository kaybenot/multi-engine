# Pociski (me.projectiles)

Pociski na znanym torze. Pocisk balistyczny idzie siecią **raz**, przy starcie (pozycja, prędkość, grawitacja, opór, seed, czas, właściciel, typ); każda maszyna liczy jego położenie jako funkcję czasu, więc w trakcie lotu nic nie jest wysyłane. Tysiące pocisków żyją w gęstych tablicach, bez alokacji.

- **Tor odcinkowy**: zmiana kursu (odbicie, przejęcie, nowy właściciel) dodaje odcinek od pewnej chwili ([Projectiles.Redirect](api:Projectiles.Redirect)); klient, który dowie się o niej po czasie, płynnie dogania nowy tor.
- **Świat statyczny** trafiają wszystkie maszyny (te same kolidery); **encje** tylko serwer — jako żądanie interakcji ([me.interactions](package:me.interactions)) z numerem pocisku w danych. Przy `TargetView` położenie pocisku w osi czasu celu (to, co cel widział) jest liczone wprost z toru, a położenie celu z historii.
- **Wystrzał przewidywany**: klient strzelającego pokazuje pocisk od razu ([Projectiles.SpawnBallistic](api:Projectiles.SpawnBallistic) po stronie klienta); kod gry na serwerze tworzy go z wejścia, z czasem tego wejścia (cofniętym najwyżej o limit kompensacji), i start serwera zastępuje przewidywanie bez widocznej zmiany.
- **Pociski symulowane na serwerze** (samonaprowadzające, kanałowe, obszarowe) to zwykłe encje z [NetFidelity](api:NetFidelity): replikowane i nagrywane do historii jak członkowie grup; ich trafienia to te same żądania interakcji.

## Przykład

```csharp
// serwer: strzała z wejścia gracza, od chwili, w której nacisnął
foreach (var e in Inputs.ThisTick(player))
    if (e.Channel == _shoot && e.Pressed)
        Projectiles.SpawnBallistic(new BallisticSpec {
            Origin = bow, Velocity = aim * 40f, Gravity = new(0, -9.81f, 0), Radius = 0.05f, MaxLifetime = 4f,
            Owner = archer, Type = ProjectileTypes.Arrow, Interaction = InteractionTypes.Shot, Start = e.Time });

// reguła gry (wspólna): blok w oknie odbija strzałę
[InteractionResolver(InteractionTypes.Shot)]
static InteractionResult Shot(in InteractionContext ctx) =>
    Actions.IsInWindow(ctx.Target, ActionTags.Block, ctx.JudgeTime) ? InteractionResult.Of(Outcomes.Deflected) : InteractionResult.Of(Outcomes.Hit);

// serwer: wynik
[Handler] void OnResolved(in InteractionResolved r)
{
    uint arrow = Projectiles.FromPayload(r);  // numer pocisku z danych żądania
    if (r.Outcome == Outcomes.Deflected) Projectiles.Redirect(arrow, -velocity, newOwner: r.Target, at: r.Contact);
    else Projectiles.Remove(arrow);
}
```

Rodzaje pocisków nazywa projekt w **Ustawienia projektu → Interactions → Typy pocisków** (`ProjectileTypes.*`). Klient rysuje pociski sam: [Projectiles.All](api:Projectiles.All) daje położenie i prędkość każdego tak, jak jest pokazywany. Koniec lotu: zdarzenie [ProjectileEnded](api:ProjectileEnded).
