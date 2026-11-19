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

[Sync](api:SyncAttribute) decyduje, co trafia do klientów ([SyncMode](api:SyncMode)): `Unreliable` dla rzeczy, które zmieniają się ciągle (pozycja), `Reliable` dla rzadkich zmian, których nie można zgubić (HP), `OwnerOnly` dla danych tylko właściciela (złoto). Pola bez `[Sync]` istnieją tylko na serwerze. [Quantize](api:QuantizeAttribute) zmniejsza liczbę bitów dla `float` i `Vector3` (wartości spoza zakresu są obcinane); [Angle](api:AngleAttribute) oznacza kąt w radianach, który zamiast tego jest zawijany do zakresu, więc serwer może go zwiększać bez końca, a klienci i tak widzą właściwy kąt.

Dane komponentu żyją w pamięci świata (C++). [World.Get](api:World.Get) zwraca `ref`, więc zapis przez niego zmienia prawdziwy stan, a na serwerze to wystarcza do replikacji:

```csharp
ref var health = ref World.Get<Health>(target);
health.Current -= 10;
```

`ref` jest ważny do czasu dodania lub usunięcia komponentu tego typu albo zniszczenia encji. Nie trzymaj go między klatkami.

### Grupy w edytorze

**Dodaj komponent** w inspektorze (i menu **Komponent**) pokazuje komponenty jako drzewo: najpierw **Game (C#)** z grupami gry, potem grupy silnika (Rendering, Rendering / Lights, Physics, Navigation, Audio, …). Grupę komponentu gry podaje `Category` w atrybucie, części ścieżki oddziela `/`:

```csharp
[Component(Category = "Combat/Weapons")]   // Game (C#) > Combat > Weapons
public partial struct Ammo : IComponent
{
    [Sync(SyncMode.Reliable)] public int Count;
}
```

Bez `Category` komponent trafia do grupy **Other**. Działa tak samo dla komponentów z pakietów projektu (`Packages/<id>/Scripts`). Kategoria to wyłącznie informacja dla edytora: jej zmiana nie zmienia zapisanych scen, sieci ani zgodności schematu klienta i serwera. Wyszukiwanie w okienku spłaszcza drzewo (pasuje nazwa komponentu, nazwa typu i nazwa grupy), Enter dodaje pierwszy wynik; strzałki rozwijają i zwijają grupy, a stan rozwinięcia jest zapamiętywany.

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

[World.Query](api:World.Query) (z jednym, dwoma albo trzema komponentami) niczego nie alokuje, a pętla może tworzyć i niszczyć encje: przechodzi po encjach, które pasowały na jej początku, i pomija te, które po drodze straciły komponent.

Stan gry trzymaj w komponentach, nie w polach systemu: przy hot reloadzie systemy są tworzone od nowa i zostają tylko dane komponentów (analizator przypomina o tym regułą [ME107](rules.md#ME107)). Stan całej gry (licznik rundy, ustawienia spawnera) to komponent jednej encji: zwraca go [World.GetSingleton](api:World.GetSingleton). `World`, `Net` i reszta są ustawiane po utworzeniu systemu, więc używaj ich od `OnStart`, nie w konstruktorze ([ME106](rules.md#ME106)).

Systemy mogą używać `async` / `await` (np. przy wczytywaniu z [bazy danych](data.md)), w każdej metodzie, także w metodach `[Handler]` wiadomości i zdarzeń. Kod po `await` wraca na wątek świata na początku następnego ticka (serwer) albo klatki (klient), więc może normalnie używać `World` i `Net`. Jeśli świat się w międzyczasie zatrzyma albo kod zostanie przeładowany, ten kod się już nie wykona. Jedyny wyjątek to `ConfigureAwait(false)`: po nim kod biegnie na innym wątku ([ME109](rules.md#ME109)).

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

## Mapy i instancje

Serwer uruchamia **mapy** (Ustawienia projektu → Mapy): każda to jedna lub kilka scen i to, ile jej kopii działa (jeden wspólny świat, kanały, kopia na drużynę albo na gracza). Działająca kopia to **instancja mapy** z własnym światem, a każdy [ServerSystem](api:ServerSystem) istnieje raz na instancję. Gracze zaczynają na mapie domyślnej; kod gry przenosi ich przez [Maps.Transfer](api:Maps.Transfer). Klient wczytuje nową mapę (ekran ładowania), a encja gracza — ta, której jest właścicielem i z której patrzy ([SetViewer](api:ServerNet.SetViewer)) — jedzie razem z nim, z tym, co jest do niej przypięte (broń w ręce, zob. [Attachment](api:Attachment)):

```csharp
public sealed class PortalSystem : ServerSystem
{
    [Handler]
    void OnEnterPortal(Player from, EnterPortal msg) =>
        Maps.Transfer(from, "Dungeon_Crypt", InstanceSelector.Party(msg.Party), spawnPoint: "Entrance");

    public override void OnPlayerLeaving(Player player) { /* encja jeszcze tu jest */ }
    public override void OnPlayerArrived(Player player, EntityId entity) { /* przyszedł z innej mapy */ }
}

[OnMaps("Dungeon_*")]                 // tworzony tylko w instancjach lochów
public sealed class TrapSystem : ServerSystem { /* ... */ }
```

| Chcesz | Użyj |
|---|---|
| gdzie działa ten kod | [CurrentWorld.Instance](api:CurrentWorld.Instance) / [Maps.Current](api:Maps.Current) ("Dungeon_Crypt#3") |
| kto przyszedł i odszedł | zdarzenia [PlayerEntered](api:PlayerEntered) i [PlayerLeft](api:PlayerLeft) (`[Handler] void OnEntered(in PlayerEntered e)`) |
| system tylko na niektórych mapach | [OnMaps](api:OnMapsAttribute) z wzorcami `*` / `?` (systemy klienta działają tylko, gdy ich klient jest na takiej mapie) |
| klient zmienił mapę | zdarzenie [MapChanged](api:MapChanged) |
| wszystkie instancje, otwarcie / zamknięcie / zablokowanie | [Maps.Instances](api:Maps.Instances), [Maps.Open](api:Maps.Open), [Maps.Close](api:Maps.Close), [Maps.SetLocked](api:Maps.SetLocked) |
| punkt startowy mapy | [Maps.GetSpawnPoint](api:Maps.GetSpawnPoint) |

**Systemy globalne** ([GlobalSystem](api:GlobalSystem)) należą do całego procesu serwera, a nie do mapy: czat między mapami, drużyny, matchmaking. Każdy istnieje raz, niezależnie od liczby instancji; słyszy o każdym graczu i każdej wiadomości i wysyła do graczy, gdziekolwiek są ([GlobalNet](api:GlobalNet)). Jego `World` należy do procesu i nigdy nie jest replikowany.

**Instancje tickują równolegle** na kilku wątkach (Ustawienia projektu → Sieć → Instancje map), każda naraz tylko na jednym, a systemy globalne działają przed nimi na wątku serwera. Dlatego system serwerowy powinien trzymać się swojego świata: pola `static` wspólne dla instancji wymagają blokady albo należą do systemu globalnego. To, o co system serwerowy prosi proces — [Maps.Transfer](api:Maps.Transfer), [Maps.Open](api:Maps.Open), [Maps.Close](api:Maps.Close), [Maps.SetLocked](api:Maps.SetLocked), wyrzucenie gracza, wiadomości do graczy gdzie indziej — dzieje się po ticku jego instancji, w tej samej kolejności niezależnie od liczby wątków; do tego czasu gracz jest jeszcze tutaj. Instancja bez graczy tickuje rzadziej (co N-ty tick, to samo ustawienie): jej czas płynie wolniej, aż ktoś przyjdzie.

## Hot reload

Zapisanie pliku w `Scripts/` kompiluje skrypty i przeładowuje je bez zamykania edytora. W trybie gry zmiany w systemach działają od razu, zmiany w układzie komponentów po zatrzymaniu gry. Subskrypcje z `[Handler]` są podpinane od nowa automatycznie; to, co robisz w `OnStart`, powtórz w [OnReload](api:GameSystem.OnReload).
