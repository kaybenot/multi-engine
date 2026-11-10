# Skrypty C#

Gra w Multi Engine to dane i systemy (ECS). **Encja** to identyfikator ([EntityId](api:EntityId)), **komponent** to dane encji, **system** to kod, który co tick przetwarza encje z danymi komponentami. Serwer jest autorytatywny: liczy całą logikę, a klienci dostają to, co widzą, i pokazują to graczowi.

Skrypty leżą w trzech projektach C# w folderze `Scripts/` gry:

| Folder | Projekt | Co tam jest | Kto to dostaje |
|---|---|---|---|
| `Scripts/Shared` | `Game.Shared` | komponenty, wiadomości, zdarzenia wspólne dla obu stron | serwer i klient |
| `Scripts/Server` | `Game.Server` | logika gry ([ServerSystem](api:ServerSystem)) | tylko serwer |
| `Scripts/Client` | `Game.Client` | prezentacja, sterowanie, UI ([ClientSystem](api:ClientSystem)) | tylko klient |

Nowy skrypt utworzysz w edytorze (Projekt → Utwórz) albo zwykłym plikiem. W edytorze kodu wystarczy też wpisać `component`, `serversystem`, `clientsystem`, `serverrpc`, `clientrpc` albo `event` i wybrać gotowy szablon z podpowiedzi.

## Komponenty

Komponent to struktura z atrybutem [Component](api:ComponentAttribute). Musi być `partial` (resztę dopisuje generator) i zawierać tylko dane bez referencji: liczby, `bool`, `Vector3`, [EntityId](api:EntityId), [AssetRef](api:AssetRef), [FixedString64](api:FixedString64), enumy, inne takie struktury.

```csharp
[Component]
public partial struct Health : IComponent
{
    [Sync(SyncMode.Reliable)] public int Current;   // klienci widzą
    [Sync(SyncMode.Reliable)] public int Max;
    public float RegenTimer;                        // tylko serwer

    public Health() { Current = Max = 100; }        // wartości domyślne w edytorze
}
```

[Sync](api:SyncAttribute) decyduje, co trafia do klientów ([SyncMode](api:SyncMode)): `Unreliable` dla rzeczy, które zmieniają się ciągle (pozycja), `Reliable` dla rzadkich zmian, których nie można zgubić (HP), `OwnerOnly` dla danych tylko właściciela (złoto). Pola bez `[Sync]` istnieją tylko na serwerze. [Quantize](api:QuantizeAttribute) zmniejsza liczbę bitów dla `float` i `Vector3`.

Dane komponentu żyją w pamięci świata (C++). [World.Get](api:World.Get) zwraca `ref`, więc zapis przez niego zmienia prawdziwy stan, a na serwerze to wystarcza do replikacji:

```csharp
ref var health = ref World.Get<Health>(target);
health.Current -= 10;
```

`ref` jest ważny do czasu dodania lub usunięcia komponentu tego typu albo zniszczenia encji. Nie trzymaj go między klatkami.

## Systemy

System to klasa dziedzicząca po [ServerSystem](api:ServerSystem) albo [ClientSystem](api:ClientSystem). Silnik tworzy jedną instancję na świat i wywołuje jej metody:

```csharp
public sealed class RegenSystem : ServerSystem
{
    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Health>())
        {
            ref var h = ref World.Get<Health>(e);
            if (h.Current < h.Max) h.Current++;
        }
    }
}
```

Najważniejsze punkty wejścia: [OnStart](api:GameSystem.OnStart), [OnTick](api:GameSystem.OnTick), [OnPlayerConnected](api:ServerSystem.OnPlayerConnected) (serwer), [OnEntitySpawned](api:ClientSystem.OnEntitySpawned) i [OnComponentChanged](api:ClientSystem.OnComponentChanged) (klient). Kolejność systemów ustawia [UpdateOrder](api:UpdateOrderAttribute).

Stan gry trzymaj w komponentach, nie w polach systemu: przy hot reloadzie systemy są tworzone od nowa i zostają tylko dane komponentów (analizator przypomina o tym regułą [ME107](rules.md#ME107)). `World`, `Net` i reszta są ustawiane po utworzeniu systemu, więc używaj ich od `OnStart`, nie w konstruktorze ([ME106](rules.md#ME106)).

Systemy mogą używać `async` / `await` (np. przy wczytywaniu z [bazy danych](data.md)). Kod po `await` wraca na wątek świata na początku następnego ticka (serwer) albo klatki (klient), więc może normalnie używać `World` i `Net`. Jeśli świat się w międzyczasie zatrzyma albo kod zostanie przeładowany, ten kod się już nie wykona. Jedyny wyjątek to `ConfigureAwait(false)`: po nim kod biegnie na innym wątku ([ME109](rules.md#ME109)).

## Wiadomości (RPC)

Wiadomość to `partial record` z atrybutem [ServerRpc](api:ServerRpcAttribute) (klient → serwer) albo [ClientRpc](api:ClientRpcAttribute) (serwer → klienci). Serializację pisze generator.

```csharp
[ServerRpc] public partial record CastHeal(EntityId Target);
[ClientRpc] public partial record Healed(EntityId Target, int Amount);
```

Wysyłanie: [ClientNet.Send](api:ClientNet.Send) na kliencie, [ServerNet.Send](api:ServerNet.Send), [SendNearby](api:ServerNet.SendNearby) albo [Broadcast](api:ServerNet.Broadcast) na serwerze. Odbieranie: metoda z [Handler](api:HandlerAttribute) w systemie strony, która odbiera:

```csharp
// serwer
[Handler] void OnCastHeal(Player from, CastHeal msg) { ... }

// klient
[Handler] void OnHealed(Healed msg) { ... }
```

Analizator sprawdza kształt handlerów i kierunek wiadomości już w trakcie pisania ([ME101–ME104](rules.md)). Treść wiadomości od klienta traktuj jako niezaufaną: zawsze ją sprawdzaj na serwerze.

## Zdarzenia

Zdarzenie ([Event](api:EventAttribute)) to informacja „to się stało” dla innych systemów **tego samego świata**. Nie idzie przez sieć.

```csharp
[Event]
public partial struct Died : IEvent { public EntityId Entity; }

Events.Emit(new Died { Entity = e });          // wysłanie
[Handler] void OnDied(in Died e) { ... }       // odbiór (push)
foreach (ref readonly var d in Events.Read<Died>()) { ... }   // odbiór (pull)
```

Szczegóły: [EventBus](api:EventBus) i rozdział o zdarzeniach w [Przewodniku po silniku](engine.md#zdarzenia-event-bus).

## Hot reload

Zapisanie pliku w `Scripts/` kompiluje skrypty i przeładowuje je bez zamykania edytora. W trybie gry zmiany w systemach działają od razu, zmiany w układzie komponentów po zatrzymaniu gry. Subskrypcje z `[Handler]` są podpinane od nowa automatycznie; to, co robisz w `OnStart`, powtórz w [OnReload](api:GameSystem.OnReload).
