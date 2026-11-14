# Fizyka (Jolt)

Ciała sztywne, kolizje i chodzące postacie, symulowane przez [Jolt Physics](https://github.com/jrouwe/JoltPhysics) na serwerze. Komponenty są źródłem prawdy: opisujesz, czym encja *jest*, przez [Collider](api:Collider), [RigidBody](api:RigidBody) i [CharacterController](api:CharacterController); co tick pakiet tworzy, zmienia i usuwa ciała Jolt tak, żeby się z nimi zgadzały, a wyniki zapisuje z powrotem do `Transform`, który replikuje się do klientów jak każdy komponent. Kod gry nigdy nie widzi typów Jolt.

| Komponent | Encja |
|---|---|
| sam [Collider](api:Collider) | jest nieruchomą przeszkodą (ściany, teren, drzewa) |
| Collider + [RigidBody](api:RigidBody) `Dynamic` | spada, zderza się, da się ją pchnąć (skrzynie, beczki) |
| Collider + RigidBody `Kinematic` | rusza się tylko, gdy kod gry zmienia jej Transform, i pcha ciała dynamiczne (drzwi, platformy) |
| [CharacterController](api:CharacterController) | chodzi: zbocza, schody, grawitacja, skoki; postać gracza jest przewidywana na jego kliencie |

Klienci też mają świat fizyki, zbudowany z colliderów, które widzą: własna postać gracza jest w nim przewidywana, a kod klienta może rzucać promienie (celowanie, sprawdzanie podłoża).

## Przykład użycia

Skrzynia, która spada po starcie serwera i podskakuje za każdym razem, gdy wyląduje (przykład **Falling Boxes** ma gotową scenę):

```csharp
// Scripts/Server/CrateSystem.cs
using System.Numerics;

public sealed class CrateSystem : ServerSystem
{
    public override void OnStart()
    {
        var crate = World.Create();
        World.Add(crate, new Transform { Position = new Vector3(0, 5, 0) });
        World.Add(crate, new Model());                                // zastępczy sześcian, 1 m
        World.Add(crate, Collider.Box(new Vector3(1, 1, 1)));
        World.Add(crate, new RigidBody { Mass = 20f, Restitution = 0.2f });
    }

    public override void OnTick(float dt)
    {
        foreach (var crate in World.Query<RigidBody>())
        {
            var p = World.Get<Transform>(crate).Position;
            // czy tuż pod skrzynią jest coś twardego?
            if (Physics.Raycast(p + new Vector3(0, 0.5f, 0), -Vector3.UnitY, 0.6f, out var hit, ignore: crate))
                Physics.AddImpulse(crate, new Vector3(0, 20f * 4f, 0));   // masa x prędkość: 4 m/s w górę
        }
    }
}
```

Collidery można też dodać w edytorze: zaznacz encję, Add Component → Collider, a **Dopasuj do modelu** dobierze kształt do siatki. Widok sceny → Gizmos → *Show all colliders* je rysuje.

## Kolizja w kształcie modelu (Mesh)

Kształt `Mesh` koliduje trójkątami samego modelu, a nie pudełkiem dookoła. Postać wchodzi wtedy po schodach, rampach i łukach dokładnie tak, jak wyglądają. Trójkąty są w pliku kolizji `Library/Imported/<id>.col`, który zapisują importery: [Modeler](package:me.modeler) dla każdej bryły graybox (nowe bryły dostają taki collider same) oraz import modeli dla modeli bez szkieletu. Dostaje go także serwer dedykowany, który nie ma plików `.mesh`.

```csharp
World.Add(stairs, Collider.FromMesh());          // trójkąty Modelu tej encji
World.Add(rock, Collider.FromMesh(rockModel));   // trójkąty innego modelu
```

- Statyczne collidery (bez `RigidBody` albo `Static`) i kinematyczne kolidują dokładnie. Ciała dynamiczne zderzają się z otoczką wypukłą siatki, bo Jolt nie symuluje wklęsłych siatek.
- `Transform.Scale` skaluje siatkę, a `Center` nie jest używane.
- Model bez pliku kolizji (zaimportowany przed tą wersją) koliduje jak sześcian 1 m, dopóki nie zaimportujesz go ponownie. Inspektor mówi wtedy, co zrobić.

## Ustawienia

Ustawienia projektu → **Physics**: grawitacja, częstotliwość symulacji (kroki kolizji na sekundę, niezależne od ticków), maksymalna liczba ciał i siła, z jaką postacie pchają ciała dynamiczne.

## Uwagi

- `Velocity` ciała jest zapisywane co tick: czytaj je do efektów, ustaw, żeby coś rzucić.
- `Transform.Scale` skaluje też collider (także siatkę `Mesh`).
- `LockRotation` trzyma ciało dynamiczne w pionie (np. pchana beczka, która nie może się przewrócić).
- [Physics.Raycast](api:Physics.Raycast) na serwerze pyta prawdziwą symulację; na kliencie - collidery, które ten klient widzi.

## W C++

Inne pakiety natywne sięgają do symulacji przez `me::PhysicsWorld` (`me/physics/PhysicsWorld.h`): `MapInstance::physics()` zwraca fizykę świata (albo null, gdy pakiet jest wyłączony), z promieniami, impulsami i krokiem ruchu postaci używanym przez predykcję.
