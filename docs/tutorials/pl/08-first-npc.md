# 7. Pierwszy NPC chodzący po navmeshu

Na planszy z poprzednich części pojawi się NPC, który chodzi za najbliższym graczem i omija przeszkody. Nie piszesz szukania drogi ani omijania: robi to pakiet [Nawigacja](package:me.navigation). Ty przygotujesz **navmesh** (siatkę, po której chodzą NPC) i powiesz NPC, dokąd ma iść.

| Pojęcie | Co to jest |
|---|---|
| **navmesh** | powierzchnia, po której da się chodzić, wyliczona z geometrii poziomu (bake w edytorze) |
| **agent** | encja z komponentem `NavAgent`: system nawigacji na serwerze szuka jej ścieżki i ją przesuwa |
| **cel** | `Navigation.SetDestination(agent, punkt)`: jedyne, co robi kod gry |

## Przeszkody

NPC ma co omijać tylko wtedy, gdy coś stoi mu na drodze.

1. **Encja → Obiekt 3D → Sześcian**, nazwa `Wall`, Skala `6, 2, 0.5`, gdzieś między punktem startu graczy a środkiem planszy.
2. **Dodaj komponent → Silnik → Collider**, **Dopasuj do modelu**.
3. Zrób jeszcze dwie, trzy przeszkody (**Ctrl+D** i przesuń).

Navmesh powstaje z encji **Static** z `Collider`: to część poziomu, która się nie rusza. Zaznacz podłogę i przeszkody w Hierarchii i wybierz z menu kontekstowego **Oznacz jako Static (część poziomu, nie wysyłana)**.

## Bake

**Okno → Narzędzia → Nawigacja** i **Bake**. Po chwili widok sceny pokazuje navmesh: niebieskie wielokąty na podłodze, z dziurami wokół przeszkód (odsuniętymi o promień agenta). Okno pokazuje kafle, wielokąty i pamięć, a pod przyciskiem uwagi, np. o kolizjach, które nie są Static i nie weszły do navmesha.

Zaznacz **Auto-bake**: od teraz kafle, wokół których coś przesuniesz, przeliczą się same chwilę po zmianie. Pliki navmesha leżą obok mapy (`Assets/Maps/<Mapa>.navmesh/`) i trafiają do buildu gry.

## Komponent NPC

W `Scripts/Shared` utwórz **Komponent C#** `Npc`:

```csharp
using MultiEngine;

namespace PierwszaGra;

/// <summary>NPC, który chodzi za najbliższym graczem.</summary>
[Component]
public partial struct Npc : IComponent
{
    public float RepathTimer;   // sekundy do następnego wyboru celu
}
```

Nie ma `[Sync]`: ten stan zna tylko serwer. Klienci widzą NPC przez `Transform` i `Model`, jak każdą inną encję.

## System NPC

W `Scripts/Server` utwórz **System serwera** `NpcSystem`:

```csharp
using System.Numerics;
using MultiEngine;

namespace PierwszaGra;

public sealed class NpcSystem : ServerSystem
{
    public override void OnStart()
    {
        if (!World.Query<Npc>().IsEmpty) return;   // już jest (świat przeżywa hot reload)

        var npc = World.Create();
        World.Add(npc, new Transform { Position = new Vector3(4, 0, 4), Rotation = Quaternion.Identity, Scale = new Vector3(0.6f, 1.2f, 0.6f) });
        World.Add(npc, new Model { Tint = new Color32(230, 120, 40) });
        World.Add(npc, new NavAgent { AgentType = NavAgentTypes.Humanoid, Speed = 3f, StoppingDistance = 1.5f });
        World.Add(npc, new Npc());
    }

    public override void OnTick(float dt)
    {
        foreach (var npc in World.Query<Npc>())
        {
            ref var state = ref World.Get<Npc>(npc);
            state.RepathTimer -= dt;
            if (state.RepathTimer > 0) continue;
            state.RepathTimer = 0.5f;   // nowy cel dwa razy na sekundę, nie co tick

            var position = World.Get<Transform>(npc).Position;
            if (NearestPlayer(position, out var target))
                Navigation.SetDestination(npc, target);
        }
    }

    // Postacie graczy to encje z CharacterController (część 3).
    bool NearestPlayer(Vector3 from, out Vector3 target)
    {
        target = default;
        float best = float.MaxValue;
        foreach (var hero in World.Query<CharacterController, Transform>())
        {
            var p = World.Get<Transform>(hero).Position;
            float d = Vector3.DistanceSquared(from, p);
            if (d < best)
            {
                best = d;
                target = p;
            }
        }
        return best < float.MaxValue;
    }

    [Handler]
    void OnFailed(in NavFailed e) => Log.Warn($"NPC {e.Entity} nie dojdzie: {e.Reason}");
}
```

Co tu się dzieje:

- `NavAgent` robi z encji agenta. `AgentType` to typ z **Ustawień projektu → Navigation** (domyślny `Humanoid` ma wymiary domyślnego `CharacterController`), `StoppingDistance` mówi, jak blisko celu agent uznaje, że doszedł — NPC zatrzyma się półtora metra przed graczem.
- `Navigation.SetDestination` zapisuje cel w komponencie `NavDestination`. System nawigacji serwera (działa po systemach C#, w tym samym ticku) szuka ścieżki, prowadzi agenta wokół przeszkód i omija innych agentów.
- Cel jest odświeżany dwa razy na sekundę: szukanie ścieżek ma stały budżet na tick (Ustawienia projektu → Navigation), więc tysiąc NPC proszących o nową ścieżkę co tick czekałoby w kolejce.
- `NavFailed` przychodzi, gdy agent nie może ruszyć: nie ma navmesha (zapomniany bake) albo agent lub cel jest daleko od navmesha. `Reason` mówi dlaczego. Cel, do którego nie ma przejścia do końca (gracz stoi na przeszkodzie, na którą nie da się wejść), to nie błąd: agent idzie tak blisko, jak się da, i kończy ze statusem `Arrived` i powodem `Partial`.

Stan agenta czytasz z `NavAgentState`: `Status` (`Moving`, `Arrived`, ...), `Velocity`, `RemainingDistance`. Na przykład animację chodu wybierzesz po `World.Get<NavAgentState>(npc).Velocity.Length()`.

## Uruchom

**F5**. Pomarańczowy NPC idzie do Twojej postaci, obchodzi ściany i zatrzymuje się obok. Uciekaj za przeszkodę: znajdzie drogę dookoła.

W **widoku Sceny** w trybie gry (świat serwera w Hierarchii) agenci mają kółka w kolorach statusu. Zaznacz NPC: widać jego ścieżkę (białe rogi), prędkość, którą chce iść (żółta), prędkość po omijaniu innych (zielona) i status. Okno **Instancje** pokazuje dla każdej instancji mapy: agentów, ilu idzie, ilu czeka na ścieżkę i ile milisekund na tick zajmuje nawigacja.

Dodaj kilku NPC (w `OnStart` pętla zamiast jednego `World.Create`) i zobacz, jak się omijają.

## Co dalej

- [Od kliknięcia do punktu w świecie](click-to-world.md): kliknięcie myszą → punkt na navmeshu → cel postaci albo NPC.
- Pakiet [Nawigacja](package:me.navigation): obszary z kosztami (błoto, droga), połączenia `NavLink` (skoki, drabiny), przeszkody wycinające (wóz, barykada), zapytania (`Navigation.FindPath`, `Raycast`, `SamplePosition`) i przykłady **Patrol and Chase** oraz **Crowd** do zaimportowania.
