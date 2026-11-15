# 2. Pierwszy skrypt

Napiszesz komponent `Spinner` (dane: jak szybko obracać) i system serwera, który obraca każdą encję z tym komponentem. Przy okazji zobaczysz, jak zmiana na serwerze dociera do klientów i jak działa przeładowanie kodu bez zatrzymywania gry.

## Komponent: dane

1. W oknie **Projekt** otwórz folder `Scripts/Shared`.
2. PPM → **Utwórz → Komponent C#**, nazwa `Spinner`. Plik otworzy się we wbudowanym edytorze kodu.
3. Zastąp jego treść:

```csharp
using MultiEngine;

namespace PierwszaGra;

/// <summary>Obraca encję wokół osi pionowej.</summary>
[Component]
public partial struct Spinner : IComponent
{
    /// <summary>Prędkość obrotu (w Inspektorze w stopniach na sekundę).</summary>
    [Degrees] public float Speed;

    public Spinner() { Speed = 1.5f; }   // wartość domyślna przy dodaniu komponentu
}
```

4. **Ctrl+S**. Edytor sam kompiluje skrypty (postęp jest na pasku stanu, błędy w Konsoli).

Komponent to `partial struct` z atrybutem `[Component]`: same dane, bez metod z logiką. `partial` jest potrzebne, bo resztę kodu (zapis, sieć, opis dla Inspektora) dopisuje generator silnika. Pola mogą być liczbami, `bool`, `Vector3`, `EntityId`, `AssetRef`, enumami i krótkim tekstem (`FixedString64`), ale nie klasami ani listami: dane komponentów żyją w pamięci silnika, a nie w C#.

## Dodaj komponent do sześcianu

1. **Encja → Obiekt 3D → Sześcian**, nazwij go `Spinny` i ustaw nad podłogą (Pozycja `0, 1, 0`).
2. W Inspektorze **Dodaj komponent → PierwszaGra → Spinner**. Gry grupują się według przestrzeni nazw, komponenty silnika są w grupie **Silnik**.

Teraz sześcian *ma* prędkość obrotu, ale nic jej nie czyta. Od tego jest system.

## System: logika

1. W `Scripts/Server` PPM → **Utwórz → System serwera C#**, nazwa `SpinnerSystem`.
2. Treść:

```csharp
using MultiEngine;

namespace PierwszaGra;

public sealed class SpinnerSystem : ServerSystem
{
    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Spinner>())
        {
            float speed = World.Get<Spinner>(e).Speed;
            ref var t = ref World.Get<Transform>(e);
            t.Yaw += speed * dt;   // obrót wokół osi pionowej
        }
    }
}
```

3. **Ctrl+S**, poczekaj na kompilację i naciśnij **F5**. Sześcian się kręci.

Co tu się dzieje:

- Silnik sam tworzy po jednej instancji każdej klasy dziedziczącej po `ServerSystem` i co tick serwera (domyślnie 20 razy na sekundę) woła `OnTick`. Nie trzeba niczego rejestrować.
- `World.Query<Spinner>()` daje wszystkie encje z tym komponentem (bez alokacji, a pętla może tworzyć i niszczyć encje).
- `Yaw` to obrót wokół osi pionowej w radianach. Sam obrót jest zapisany jako kwaternion (`Transform.Rotation`), więc kąt może rosnąć bez końca: klienci widzą właściwy obrót.
- `World.Get<T>` zwraca **referencję** (`ref`) do danych w pamięci silnika. Zapis przez nią zmienia prawdziwy stan, a na serwerze to wystarczy, żeby zmiana poszła do klientów.

## Co widzą klienci

W trakcie gry przełącz Hierarchię na klienta i zaznacz `Spinny`:

- `Transform` jest, a jego obrót się zmienia: pola `Transform` mają atrybut `[Sync]`, więc serwer wysyła je klientom.
- `Spinner` **nie ma**: żadne jego pole nie ma `[Sync]`, więc ten komponent istnieje tylko na serwerze.

Tak działa replikacja: oznaczasz pola, które klient ma znać, a silnik sam wysyła tylko to, co się zmieniło, tylko klientom, którzy tę encję widzą.

| Atrybut | Kiedy |
|---|---|
| `[Sync(SyncMode.Unreliable)]` | wartości zmieniane ciągle (pozycja): zgubiony pakiet nic nie psuje, przyjdzie nowsza wartość |
| `[Sync(SyncMode.Reliable)]` | rzadkie zmiany, których nie wolno zgubić (HP, poziom) |
| `[Sync(SyncMode.OwnerOnly)]` | tylko dla gracza, do którego encja należy (złoto, ekwipunek) |
| bez `[Sync]` | tylko serwer (stan AI, liczniki, sekrety) |

## Przeładowanie kodu na żywo

Nie zatrzymując gry, zmień w `SpinnerSystem` mnożnik na `speed * 3 * dt` i zapisz. Po kompilacji sześcian kręci się szybciej, a gra trwa dalej.

- Zmiany w **systemach** działają od razu, w trakcie gry.
- Zmiany w **komponentach** (nowe pola) działają po zatrzymaniu gry.
- System jest tworzony od nowa przy każdym przeładowaniu, więc **stan gry trzymaj w komponentach, nie w polach systemu**. Edytor kodu podkreśli pole systemu, które by to łamało (reguła [ME107](rules.md#ME107)).

## Ćwiczenie

Kręcący się sześcian to czysta dekoracja: nie wpływa na rozgrywkę, a mimo to serwer co tick wysyła jego obrót przez sieć. Dekoracje lepiej robić po stronie klienta:

1. Dodaj do `Spinny` komponent **Silnik → ClientOnly**. Serwer przestanie tworzyć tę encję, a każdy klient zrobi własną kopię (tak jak z kamerą).
2. Utwórz w `Scripts/Client` **System klienta C#** `SpinnerClientSystem : ClientSystem` z tym samym `OnTick`.

Obrót będzie płynny w każdej klatce (a nie 20 razy na sekundę) i nie zajmie łącza. Encja `ClientOnly` dostaje dane prosto ze sceny, więc `Speed` nie potrzebuje `[Sync]`.

## Więcej

[ComponentAttribute](api:ComponentAttribute), [SyncAttribute](api:SyncAttribute), [ServerSystem](api:ServerSystem), [World.Query](api:World.Query), [World.Get](api:World.Get), [Transform](api:Transform), podręcznik: [Skrypty C#](scripting.md).

## Co dalej

W [następnej części](player.md) dodasz postać, którą steruje gracz.
