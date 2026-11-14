# 3. Postać gracza

Każdy gracz, który się połączy, dostanie własną postać i będzie nią biegał (WASD albo pad), a kamera pójdzie za nim. Silnik nie ma wbudowanej postaci ani kamery gracza: składa się je z komponentów i dwóch-trzech systemów. Dzięki temu ta sama gra może być strzelanką z widokiem zza pleców, RTS-em albo MMO.

## Prefab postaci

**Prefab** to plik z gotową encją, z którego gra tworzy kopie w trakcie działania.

1. **Encja → Obiekt 3D → Sześcian**, nazwa `Player`.
2. `Transform` → **Skala** `0.8, 1.8, 0.8` (z grubsza człowiek), a w `Model` wybierz wyraźny **Kolor**.
3. **Dodaj komponent → Silnik → CharacterController**. To postać, która chodzi po zboczach i schodach, skacze i nie przenika przez ściany. Domyślnie ma 1,8 m wysokości i biega 6 m/s.
4. PPM na `Player` w Hierarchii → **Utwórz prefab**. W oknie Projekt pojawi się `Player.prefab`.
5. Usuń `Player` ze sceny (Del). Postacie będzie tworzył serwer, gdy ktoś się połączy.

## Punkt startu

Serwer musi wiedzieć, *gdzie* i *z czego* utworzyć postać. Zapiszemy to w komponencie na encji, której gracze nigdy nie zobaczą.

1. W `Scripts/Server` utwórz **Komponent C#** `PlayerSpawn`:

```csharp
using MultiEngine;

namespace PierwszaGra;

/// <summary>Miejsce, w którym pojawiają się gracze, i prefab ich postaci.</summary>
[Component]
public partial struct PlayerSpawn : IComponent
{
    [AssetType(AssetKind.Prefab)] public AssetRef Prefab;
}
```

2. **Encja → Znacznik tylko-serwer (spawner, punkt startu, ...)**, nazwa `PlayerSpawn`, Pozycja `0, 0, 0`. Znacznik ma komponent `ServerOnly`: istnieje tylko na serwerze.
3. **Dodaj komponent → PierwszaGra → PlayerSpawn** i przeciągnij `Player.prefab` z okna Projekt na pole **Prefab** (albo kliknij pole i wybierz z listy). Pole przyjmuje tylko prefaby, bo tak mówi `[AssetType]`.

Komponent leży w `Scripts/Server`, więc klienci nawet nie wiedzą, że istnieje.

## Pojawianie się gracza (serwer)

W `Scripts/Server` utwórz **System serwera C#** `PlayerSpawnSystem`:

```csharp
using System.Numerics;
using MultiEngine;

namespace PierwszaGra;

public sealed class PlayerSpawnSystem : ServerSystem
{
    public override void OnPlayerConnected(Player player)
    {
        foreach (var spawn in World.Query<PlayerSpawn>())
        {
            var prefab = World.Get<PlayerSpawn>(spawn).Prefab;
            if (!prefab.IsValid)
            {
                Log.Warn("PlayerSpawn: wybierz prefab postaci w Inspektorze");
                return;
            }
            var point = World.Get<Transform>(spawn);
            var offset = new Vector3(player.Id % 4 * 1.5f, 0, 0);   // nie wszyscy w jednym miejscu

            var hero = World.Instantiate(prefab, point.Position + offset, point.Yaw);
            World.SetOwner(hero, player);   // ten gracz nią steruje
            Net.SetViewer(player, hero);    // i widzi świat z jej miejsca
            return;
        }
        Log.Warn("Na scenie nie ma encji z komponentem PlayerSpawn");
    }

    public override void OnPlayerDisconnected(Player player)
    {
        foreach (var e in World.Query<CharacterController>())
            if (World.OwnerOf(e) == player) World.Destroy(e);
    }
}
```

Trzy wywołania robią całą „sieciową” robotę:

- `World.Instantiate` tworzy encję z prefabu. Na serwerze każda nowa encja sama trafia do klientów, którzy są w pobliżu.
- `World.SetOwner` mówi, czyja to postać. Właściciel dostaje pola `OwnerOnly` i steruje `CharacterController` z predykcją.
- `Net.SetViewer` ustawia, skąd gracz „patrzy”: serwer wysyła mu tylko encje w promieniu widzenia od tej postaci (Ustawienia projektu → Network). Tak MMO z tysiącami encji nie zalewa graczy danymi.

Naciśnij **F5**: na punkcie startu stoi postać. Jeszcze się nie rusza.

## Sterowanie (klient)

Wejście istnieje tylko u klienta, więc sterowanie to system klienta. Szablon projektu ma już akcje `Move` (WASD, strzałki, lewa gałka), `Look`, `Jump` (spacja, przycisk A / X) i `Fire` (Okno → Ogólne → Akcje wejścia).

Najpierw mała pomoc, która znajduje postać tego klienta. W `Scripts/Client` utwórz plik `LocalPlayer.cs` (PPM → **Utwórz → System klienta C#**, a potem zamień treść):

```csharp
using MultiEngine;

namespace PierwszaGra;

static class LocalPlayer
{
    /// <summary>Postać, którą steruje ten klient, albo EntityId.None, dopóki serwer jej nie przysłał.</summary>
    public static EntityId Find(World world, ClientNet net)
    {
        foreach (var e in world.Query<CharacterController>())
            if (net.IsMine(e)) return e;
        return EntityId.None;
    }
}
```

Teraz **System klienta C#** `PlayerInput`:

```csharp
using System.Numerics;
using MultiEngine;

namespace PierwszaGra;

public sealed class PlayerInput : ClientSystem
{
    public override void OnTick(float dt)
    {
        Vector2 move = Input.Action("Move").Vector;   // X w prawo, Y do przodu, długość 0..1
        bool jump = Input.Action("Jump").Triggered;

        // „do przodu” to tam, gdzie patrzy kamera, spłaszczone do ziemi
        Vector3 forward = -Vector3.UnitZ, right = Vector3.UnitX;
        var camera = Camera.FindActive(World);
        if (camera.IsValid)
        {
            var view = World.Get<Transform>(camera);
            forward = Flat(view.Forward);
            right = Flat(view.Right);
        }
        Net.SetMoveIntent(right * move.X + forward * move.Y, jump);
    }

    static Vector3 Flat(Vector3 v)
    {
        v.Y = 0;
        return v.LengthSquared() > 1e-6f ? Vector3.Normalize(v) : Vector3.Zero;
    }
}
```

`Net.SetMoveIntent` to cała obsługa ruchu sieciowego. Silnik od razu przesuwa postać u klienta (bez czekania na serwer), wysyła to samo wejście na serwer, a serwer liczy ruch tym samym kodem fizyki. Gdy wyniki się rozjadą (gracza ktoś zablokował, serwer go teleportował), klient poprawia się sam i wygładza skok. Serwer niczego nie przyjmuje „na słowo”: dostaje tylko kierunek, a pozycję liczy sam.

Naciśnij **F5**, kliknij w okno **Gra** (wtedy klawiatura idzie do gry) i biegaj. **Esc** oddaje mysz edytorowi.

## Kamera za postacią

Kamera stoi w miejscu, więc postać szybko z niej ucieka. **System klienta C#** `FollowCamera`:

```csharp
using System.Numerics;
using MultiEngine;

namespace PierwszaGra;

public sealed class FollowCamera : ClientSystem
{
    static readonly Vector3 Offset = new(0, 6, 9);   // za postacią i nad nią

    public override void OnTick(float dt)
    {
        var player = LocalPlayer.Find(World, Net);
        var camera = Camera.FindActive(World);
        if (!player.IsValid || !camera.IsValid) return;

        Net.TryGetInterpolated(player, out var target, out _);   // tam, gdzie postać jest teraz rysowana
        ref var view = ref World.Get<Transform>(camera);
        view.Position = target + Offset;
        view.LookAt(target + new Vector3(0, 1, 0));
    }
}
```

Kamera jest encją `ClientOnly`, więc każdy klient przesuwa własną kopię i nic nie idzie przez sieć. `TryGetInterpolated` daje pozycję, w której postać jest rysowana w tej klatce (dla własnej postaci: przewidzianą), więc kamera nie drga.

## Dwóch graczy

1. **Okno → Multiplayer → Ustawienia gry** (Play settings): **Klienci** = 2. Tu też jest symulowane opóźnienie i utrata pakietów: ustaw np. 100 ms i 5%, żeby zobaczyć, jak gra zachowuje się w prawdziwej sieci.
2. **F5**. Na pasku okna **Gra** wybierasz, którego klienta oglądasz i sterujesz.
3. Biegaj jednym klientem i przełącz się na drugiego: widzi pierwszą postać, płynnie interpolowaną, mimo opóźnienia.

Przy okazji: okno **Sieć** (Okno → Multiplayer → Sieć) pokazuje dla każdego klienta kB/s, widoczne encje i liczbę korekt predykcji.

## Więcej

[World.Instantiate](api:World.Instantiate), [World.SetOwner](api:World.SetOwner), [ServerNet.SetViewer](api:ServerNet.SetViewer), [ClientNet.SetMoveIntent](api:ClientNet.SetMoveIntent), [ClientNet.IsMine](api:ClientNet.IsMine), [CharacterController](api:CharacterController), [Camera](api:Camera), [Input](api:Input), podręcznik: [Wejście i kamery](input-and-cameras.md), strona pakietu [Physics](package:me.physics).

## Co dalej

Gracze biegają, ale nie mają nic do roboty. W [następnej części](coins.md) rozrzucisz po planszy monety do zbierania.
