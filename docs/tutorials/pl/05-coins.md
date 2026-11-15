# 4. Monety

Po planszy leżą monety. Gracz podchodzi i naciska **E**, a serwer sprawdza, czy naprawdę jest blisko, zabiera monetę i dolicza ją do wyniku. Wynik widzi tylko jego właściciel, a inni gracze w pobliżu dostają informację, że ktoś coś zebrał.

Użyjesz wszystkich trzech sposobów przekazywania informacji w silniku:

| Potrzebujesz | Użyj | Tutaj |
|---|---|---|
| stan, który trwa i ma być widoczny | **komponent** (`[Sync]`) | `Coin`, `Score` |
| powiedzieć coś drugiej stronie (klient ↔ serwer) | **wiadomość RPC** | `PickUp`, `CoinPicked` |
| powiedzieć coś reszcie kodu tej samej strony | **zdarzenie** | `CoinCollected` |

## Dane i wiadomości

W `Scripts/Shared` utwórz **Komponent C#** `Coins` i zamień jego treść. Jeden plik może mieć kilka typów:

```csharp
using MultiEngine;

namespace PierwszaGra;

/// <summary>Moneta do zebrania.</summary>
[Component]
public partial struct Coin : IComponent
{
    [Sync(SyncMode.Reliable)] public int Value;   // klient też musi wiedzieć, że to moneta
    public Coin() { Value = 1; }
}

/// <summary>Wynik gracza, na jego postaci.</summary>
[Component]
public partial struct Score : IComponent
{
    [Sync(SyncMode.OwnerOnly)] public int Coins;   // tylko właściciel zna swój wynik
}

/// <summary>Klient → serwer: „chcę zebrać tę monetę”.</summary>
[ServerRpc] public partial record PickUp(EntityId Coin);

/// <summary>Serwer → klienci w pobliżu: „ktoś zebrał monetę”.</summary>
[ClientRpc] public partial record CoinPicked(EntityId Coin, int Value);
```

Nie piszesz serializacji, identyfikatorów pakietów ani rejestracji: generator robi to z deklaracji. Kierunek wiadomości wynika z atrybutu, a edytor kodu podkreśli wysyłanie albo odbieranie po złej stronie.

## Prefab monety

1. **Encja → Obiekt 3D → Sześcian**, nazwa `Coin`, Skala `0.5, 0.5, 0.5`, Pozycja Y `0.5`, żółty **Kolor**.
2. **Dodaj komponent → PierwszaGra → Coin**.
3. PPM → **Utwórz prefab**.
4. Rozstaw kilka monet: zaznacz `Coin` i **Ctrl+D** (duplikuj), potem przesuń kopię narzędziem W. Możesz też przeciągać `Coin.prefab` z okna Projekt prosto na podłogę w Scenie.

## Wynik na postaci

Dopisz w `PlayerSpawnSystem` (z poprzedniej części), zaraz po `Net.SetViewer(player, hero);`:

```csharp
World.Add(hero, new Score());
```

## Klawisz zbierania

1. **Okno → Ogólne → Akcje wejścia**. Wybierz mapę `Player`.
2. **+** przy akcjach dodaje akcję: nazwa `Interact`, typ **Przycisk** (Button).
3. PPM na akcji → **Dodaj binding**, potem **Nasłuchuj** i naciśnij **E**. Możesz dodać drugi binding, np. przycisk pada.

Zmiany zapisują się same w `ProjectSettings/Input.json` i od razu działają, także w trwającej grze. Po kolejnej kompilacji skryptów kod zna też jej nazwę: `InputActions.Player.Interact`.

## Serwer: sprawdź i zbierz

W `Scripts/Server` utwórz **Zdarzenie C#** `CoinCollected`:

```csharp
using MultiEngine;

namespace PierwszaGra;

/// <summary>Moneta została zebrana (tylko na serwerze, nie idzie przez sieć).</summary>
[Event]
public partial struct CoinCollected : IEvent
{
    public EntityId Character;
    public int Value;
}
```

I **System serwera C#** `CoinSystem`:

```csharp
using System.Numerics;
using MultiEngine;

namespace PierwszaGra;

public sealed class CoinSystem : ServerSystem
{
    const float PickUpRange = 2.5f;

    [Handler]
    void OnPickUp(Player from, PickUp msg)
    {
        // Wiadomość od klienta to tylko prośba. Sprawdź wszystko, czego nie wolno mu zmyślić.
        var hero = Net.ViewerOf(from);
        if (!World.IsAlive(msg.Coin) || !World.Has<Coin>(msg.Coin) || !World.Has<Score>(hero)) return;
        var heroPosition = World.Get<Transform>(hero).Position;
        var coinPosition = World.Get<Transform>(msg.Coin).Position;
        if (Vector3.Distance(heroPosition, coinPosition) > PickUpRange) return;   // za daleko

        int value = World.Get<Coin>(msg.Coin).Value;
        World.Destroy(msg.Coin);                      // znika u wszystkich klientów
        World.Get<Score>(hero).Coins += value;        // dociera tylko do właściciela (OwnerOnly)
        Events.Emit(new CoinCollected { Character = hero, Value = value });
        Net.SendNearby(hero, new CoinPicked(msg.Coin, value));
    }
}
```

`[Handler]` z parametrami `(Player from, PickUp msg)` to odbiór wiadomości od klienta. Nie ma tu zaufania do klienta: dostaje on tylko możliwość *poproszenia* o monetę, a decyzja, czy ją dostanie, zapada na serwerze. Tak samo projektuje się wszystko inne: atak, handel, użycie przedmiotu.

## Zdarzenie: reszta serwera reaguje

`CoinSystem` nie wie, kto jeszcze interesuje się monetami: questy, osiągnięcia, statystyki. Wysyła tylko zdarzenie. Dowolny system tej samej strony może na nie zareagować. **System serwera C#** `CoinStatsSystem`:

```csharp
using MultiEngine;

namespace PierwszaGra;

public sealed class CoinStatsSystem : ServerSystem
{
    [Handler]
    void OnCoinCollected(in CoinCollected e)
    {
        var owner = World.OwnerOf(e.Character);
        Log.Info($"{owner} zebrał monetę, razem: {World.Get<Score>(e.Character).Coins}");
    }
}
```

`[Handler]` z parametrem `in CoinCollected` to odbiór zdarzenia. Handler działa zaraz po tym, jak system, który wysłał zdarzenie, skończy swoją metodę, więc może bezpiecznie tworzyć i usuwać encje.

## Klient: prośba i informacja zwrotna

**System klienta C#** `CoinClient`:

```csharp
using System.Numerics;
using MultiEngine;

namespace PierwszaGra;

public sealed class CoinClient : ClientSystem
{
    public override void OnTick(float dt)
    {
        if (!Input.Action(InputActions.Player.Interact).Triggered) return;
        var hero = Net.OwnCharacter;
        if (!hero.IsValid || !Net.TryGetInterpolated(hero, out var heroPosition, out _)) return;

        // najbliższa moneta w zasięgu
        EntityId best = EntityId.None;
        float bestDistance = 2.5f;
        foreach (var coin in World.Query<Coin>())
        {
            float d = Vector3.Distance(heroPosition, World.Get<Transform>(coin).Position);
            if (d < bestDistance) { best = coin; bestDistance = d; }
        }
        if (best.IsValid) Net.Send(new PickUp(best));
    }

    [Handler]
    void OnCoinPicked(CoinPicked msg) => Log.Info($"Ktoś w pobliżu zebrał monetę (+{msg.Value})");

    public override void OnComponentChanged(EntityId entity, ComponentType type, ulong fieldMask)
    {
        if (type.Is<Score>() && Net.IsMine(entity))
            Log.Info($"Moje monety: {World.Get<Score>(entity).Coins}");
    }
}
```

Uruchom z dwoma klientami, podejdź do monety i naciśnij **E**. W Konsoli zobaczysz:

- u zbierającego: `Moje monety: 1` (tylko on dostał nowy `Score`),
- u obu: `Ktoś w pobliżu zebrał monetę` (wiadomość `SendNearby`),
- na serwerze: `Player1 zebrał monetę, razem: 1` (zdarzenie).

Zaznacz postać drugiego gracza po stronie pierwszego klienta: ma komponent `Score`, ale jego pola nie dochodzą (`OwnerOnly`).

> **Okno → Analiza → Zdarzenia** (Events, Ctrl+8) pokazuje w trakcie gry każde zdarzenie: kto je wysłał, kto je odebrał i z jakimi wartościami. Można też zatrzymać grę, gdy padnie wybrane zdarzenie.

## Ćwiczenie

Monety się kończą. Zrób komponent `CoinSpawner` (prefab monety i odliczanie do następnej) na znaczniku tylko-serwer i system, który co kilka sekund tworzy monetę przez `World.Instantiate`, jeśli jest ich mniej niż pięć. Odliczanie trzymaj w komponencie, nie w polu systemu.

## Więcej

[ServerRpcAttribute](api:ServerRpcAttribute), [ClientRpcAttribute](api:ClientRpcAttribute), [HandlerAttribute](api:HandlerAttribute), [ServerNet.SendNearby](api:ServerNet.SendNearby), [EventBus](api:EventBus), [ClientSystem.OnComponentChanged](api:ClientSystem.OnComponentChanged), przewodnik: [Zdarzenia (Event Bus)](engine.md#zdarzenia-event-bus).

## Co dalej

W [ostatniej części](saving-and-build.md) wynik przetrwa restart serwera, a gra uruchomi się bez edytora.
