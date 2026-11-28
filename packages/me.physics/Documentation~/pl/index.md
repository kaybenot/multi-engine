# Fizyka (Jolt)

Ciała sztywne, kolizje i chodzące postacie, symulowane przez [Jolt Physics](https://github.com/jrouwe/JoltPhysics) na serwerze. Komponenty są źródłem prawdy: opisujesz, czym encja *jest*, przez [Collider](api:Collider), [RigidBody](api:RigidBody) i [CharacterController](api:CharacterController); co tick pakiet tworzy, zmienia i usuwa ciała Jolt tak, żeby się z nimi zgadzały, a wyniki zapisuje z powrotem do `Transform`, który replikuje się do klientów jak każdy komponent. Kod gry nigdy nie widzi typów Jolt.

| Komponent | Encja |
|---|---|
| sam [Collider](api:Collider) | jest nieruchomą przeszkodą (ściany, teren, drzewa) |
| Collider + [RigidBody](api:RigidBody) `Dynamic` | spada, zderza się, da się ją pchnąć (skrzynie, beczki) |
| Collider + RigidBody `Kinematic` | rusza się tylko, gdy kod gry zmienia jej Transform, i pcha ciała dynamiczne (drzwi, platformy) |
| [CharacterController](api:CharacterController) | chodzi: zbocza, schody, grawitacja, skoki; postać gracza jest przewidywana na jego kliencie |
| Collider z `Trigger` = 1 | jest strefą: nic się z nią nie zderza, a wejścia i wyjścia ciał i postaci są zdarzeniami (portale, pułapki, punkty kontrolne) |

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

## Strefy (triggery)

Strefa to zwykły [Collider](api:Collider) z polem `Trigger` = 1 (w inspektorze: *Trigger*, w widoku sceny różowy kontur). Nic się z nią nie zderza i promienie przez nią przechodzą, ale silnik pilnuje, co jest w środku, i emituje na EventBus świata zdarzenia [TriggerEntered](api:TriggerEntered) i [TriggerExited](api:TriggerExited) (encja strefy i encja, która weszła albo wyszła).

```csharp
// Scripts/Server/TrapSystem.cs: kolce zadają obrażenia temu, kto na nie wejdzie
public sealed class TrapSystem : ServerSystem
{
    [Handler]
    void OnEntered(in TriggerEntered e)
    {
        if (World.Has<Spikes>(e.Trigger) && World.Has<Health>(e.Entity))
            World.Get<Health>(e.Entity).Current -= World.Get<Spikes>(e.Trigger).Damage;
    }

    [Handler]
    void OnExited(in TriggerExited e)
    {
        if (e.Gone) return;   // encji już nie ma (zniszczona, przeniesiona na inną mapę): nie czytaj jej komponentów
        Log.Info($"{e.Entity} zszedł z kolców");
    }
}
// strefa z kodu: World.Add(spikes, Collider.TriggerBox(new Vector3(2, 0.5f, 2)));
```

- **Co wykrywa:** ciała dynamiczne i kinematyczne oraz postacie (`CharacterController`). Statyczna geometria, która stoi w strefie, w niej „nie jest”.
- **Gdzie:** na serwerze po każdym kroku fizyki, osobno w każdej instancji mapy (`MapInstance`): to zdarzenia rozgrywki. Każdy klient dostaje te same zdarzenia dla tego, co sam widzi (jego postać jest przewidywana, więc wejście jest widać od razu): do efektów, dźwięków i podpowiedzi, nie do decyzji.
- **Kolejność:** deterministyczna. Strefy po kolei według encji, w każdej najpierw wyjścia, potem wejścia, encje rosnąco. Każde wejście ma dokładnie jedno wyjście.
- **Zniknięcia:** encja zniszczona w strefie, przeniesiona na inną mapę (`Maps.Transfer`) albo (na kliencie) poza zasięgiem widzenia daje `TriggerExited` z `Gone = true`. Usunięcie samej strefy (albo jej `Collider`) daje wyjście wszystkiego, co w niej było. Na nowej mapie gracz, który pojawił się w strefie, dostaje zwykłe wejście.
- **Ruchome strefy:** strefa idzie za `Transform` encji (np. przyczepiona przez `Attachment` do bossa jako obszar ataku).
- **Koszt:** jedno zapytanie o kształt na strefę na tick, więc setki stref nic nie kosztują.

## Zapytania: promień, nakładanie się, rzut kuli

Wszystkie działają na świecie, którego kod się wykonuje (serwer: prawdziwa symulacja; klient: to, co widzi), biorą `ignore` (np. własna postać) i maskę warstw (`null` = wszystkie), a strefy pomijają.

| Zapytanie | Do czego |
|---|---|
| [Physics.Raycast](api:Physics.Raycast) | celowanie, sprawdzenie podłoża, linia wzroku |
| [Physics.SphereCast](api:Physics.SphereCast) | kula przesuwana po promieniu: kamera, która nie wchodzi w ściany, grube pociski, trafienie mieczem |
| [Physics.OverlapSphere](api:Physics.OverlapSphere) / [OverlapBox](api:Physics.OverlapBox) | „kto jest w tym miejscu”: atak obszarowy, wybuch, strefa przed postacią |

```csharp
// atak obszarowy bossa: bez alokacji, wynik do bufora na stosie, encje rosnąco (deterministycznie)
Span<EntityId> near = stackalloc EntityId[32];
int n = Physics.OverlapSphere(bossPosition, 4f, near, ignore: boss, layers: LayerMask.Of(PhysicsLayers.Player));
foreach (var e in near[..n])
    World.Get<Health>(e).Current -= 20;

// kamera trzecioosobowa z kolizją (system klienta)
if (Physics.SphereCast(head, 0.3f, back, distance, out var hit, ignore: player))
    distance = hit.Distance;   // jak daleko doszedł środek kuli
```

- Wynik `OverlapSphere` / `OverlapBox` to liczba encji zapisanych do bufora. Jeśli równa się jego długości, mogło ich być więcej.
- Postacie są znajdowane na serwerze (mają tam ciało). Na kliencie zapytania nie widzą jego własnej, przewidywanej postaci.
- `SphereCast`, który zaczyna w czymś, zwraca trafienie z `Distance = 0`.

## Warstwy kolizji

Każdy [Collider](api:Collider) i [CharacterController](api:CharacterController) ma pole `Layer` (0..31, domyślnie 0 = *Default*). Nazwy warstw i macierz „kto z kim koliduje” ustawiasz w Ustawieniach projektu → **Physics → Collision layers** (zapis w `ProjectSettings/Physics.json`: `layers` i pary, które się *nie* zderzają, `ignoredLayerPairs`). Domyślnie wszystko koliduje ze wszystkim. Inspektor pokazuje pole `Layer` jako listę nazw.

C# dostaje nazwy jako stałe: generator robi z `Physics.json` klasę `PhysicsLayers` (`PhysicsLayers.Player` = numer warstwy *Player*), tak jak `InputActions` i `MapNames`. Zmiana nazwy w ustawieniach daje błąd kompilacji tam, gdzie stara nazwa była użyta.

```csharp
World.Add(ghost, new CharacterController { Layer = PhysicsLayers.Ghost });   // przechodzi przez to, czego macierz nie zaznacza

// zapytania biorą maskę warstw (null = wszystkie): LayerMask.Of(...), |, With, Without
var solid = LayerMask.All.Without(PhysicsLayers.Ghost);
if (Physics.Raycast(eye, forward, 30f, out var hit, ignore: self, layers: solid)) ...
```

- Ciała i postacie z warstw, które się nie zderzają, przenikają się nawzajem (także postać gracza w predykcji, bo klient ma te same ustawienia).
- Strefa na warstwie X zgłasza tylko to, co koliduje z X (np. strefa na warstwie *PlayerOnly*, która koliduje tylko z *Player*, nie reaguje na skrzynie).
- Maska zapytania wybiera warstwy niezależnie od macierzy (zapytanie nie ma własnej warstwy).
- Teren jest na warstwie 0.

## Ustawienia

Ustawienia projektu → **Physics**: grawitacja, częstotliwość symulacji (kroki kolizji na sekundę, niezależne od ticków), maksymalna liczba ciał, siła, z jaką postacie pchają ciała dynamiczne, oraz warstwy kolizji (wyżej).

## Uwagi

- `Velocity` ciała jest zapisywane co tick: czytaj je do efektów, ustaw, żeby coś rzucić.
- `Transform.Scale` skaluje też collider (także siatkę `Mesh`).
- `LockRotation` trzyma ciało dynamiczne w pionie (np. pchana beczka, która nie może się przewrócić).
- [Physics.Raycast](api:Physics.Raycast) na serwerze pyta prawdziwą symulację; na kliencie - collidery, które ten klient widzi.

## W C++

Inne pakiety natywne sięgają do symulacji przez `me::PhysicsWorld` (`me/physics/PhysicsWorld.h`): `MapInstance::physics()` zwraca fizykę świata (albo null, gdy pakiet jest wyłączony), z promieniami, impulsami i krokiem ruchu postaci używanym przez predykcję.

`MoveIntent` kroku może nieść `MoveDrive`: ruch, który zastępuje chodzenie (`Horizontal`, prędkość w x/z plus `control` × zamiar chodzenia) albo spadanie (`Vertical`: bez grawitacji), impuls (`Impulse`: prędkość jest ustawiana albo dostaje go dodany; po nim działa pół kroku grawitacji, więc wybicie z prędkością v osiąga dokładnie v²/2g), skalę grawitacji i `NoJump`. [Actions](package:me.actions) wypełnia go z root motion akcji (`rootMotion.drive`), tak samo na serwerze i w przewidywaniu właściciela.
