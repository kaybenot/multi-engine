# Od kliknięcia do punktu w świecie

Gra strategiczna wysyła jednostkę tam, gdzie gracz kliknął; gra akcji pokazuje, gdzie wyląduje skok; edytor poziomów stawia obiekt pod kursorem. Silnik nie ma wbudowanego „kliknij, żeby iść”, bo każda gra robi to inaczej. Ma za to wszystkie ogniwa łańcucha, który składasz w kilku linijkach:

| Krok | Gdzie | API |
|---|---|---|
| 1. kursor w pikselach | klient | `Input.MousePosition`, `Input.ViewSize` |
| 2. promień z kamery | klient | `camera.ScreenPointToRay(transform, punkt, rozmiar, out origin, out direction)` |
| 3. co jest pod kursorem | klient | `Physics.Raycast` (kolizje) albo `Navigation.Raycast` (navmesh, gdy włączony na klientach) |
| 4. prośba do serwera | klient → serwer | własna wiadomość `[ServerRpc]` |
| 5. sprawdzenie i punkt na navmeshu | serwer | `Navigation.SamplePosition` |
| 6. ruch | serwer | `Navigation.SetDestination` (agent) albo `Navigation.FindPath` (same rogi ścieżki) |

## 1–3. Klient: co jest pod kursorem

```csharp
using System.Numerics;
using MultiEngine;

namespace MojaGra;

/// <summary>Klient → serwer: „idź tam”. Tylko prośba: serwer sprawdza punkt.</summary>
[ServerRpc] public partial record MoveOrder(EntityId Unit, Vector3 Point);

public sealed class ClickToMoveSystem : ClientSystem
{
    public override void OnTick(float dt)
    {
        if (!Input.WasPressed(MouseButton.Left)) return;
        var camera = World.Query<Camera, Transform>().FirstOrDefault();
        if (!camera.IsValid) return;

        World.Get<Camera>(camera).ScreenPointToRay(World.Get<Transform>(camera), Input.MousePosition, Input.ViewSize,
                                                   out var origin, out var direction);
        if (!Physics.Raycast(origin, direction, 500f, out var hit)) return;   // niebo: nic

        var unit = /* zaznaczona jednostka gracza */ EntityId.None;
        if (unit.IsValid) Net.Send(new MoveOrder(unit, hit.Point));
    }
}
```

- **Piksele.** `Input.MousePosition` liczy od lewego górnego rogu widoku, `Input.ViewSize` to jego rozmiar w tych samych pikselach (w buildzie: okno razy gęstość pikseli; w edytorze: obraz okna Gra, bez pasów przy wymuszonych proporcjach). Bez fokusu okna oba są zerami.
- **Kamera to encja** (zwykle `ClientOnly`). `ScreenPointToRay` liczy tak samo jak renderer: pionowe pole widzenia, a dla rzutu prostokątnego połowa wysokości widoku (`OrthographicSize`); promień zaczyna się na bliskiej płaszczyźnie i ma długość 1.
- **Co trafia promień.** `Physics.Raycast` widzi kolizje, które klient ma: statyczny poziom (encje Static) i to, co jest w jego zasięgu. To zwykle najlepszy wybór: trafia też w ściany i dachy, więc gracz nie kliknie „przez” budynek. `Navigation.Raycast` trafia tylko w powierzchnię navmesha (tam, gdzie da się stanąć) i działa na kliencie dopiero po włączeniu **Ustawienia projektu → Navigation → Navmesh na klientach** (na mapach streamingowych klient ma tylko kafle komórek wokół kamery).

## 4–6. Serwer: sprawdzić i wysłać

Wiadomość od klienta to tylko prośba: klient może wysłać dowolny punkt i dowolną jednostkę. Serwer sprawdza, czy jednostka jest gracza, i rzuca punkt na navmesh:

```csharp
using MultiEngine;

namespace MojaGra;

public sealed class MoveOrderSystem : ServerSystem
{
    [Handler]
    void OnMoveOrder(Player from, MoveOrder order)
    {
        if (!World.IsAlive(order.Unit) || World.OwnerOf(order.Unit) != from) return;   // nie jego jednostka
        if (!World.Has<NavAgent>(order.Unit)) return;
        // najbliższy punkt navmesha w promieniu 2 m (klik w ścianę, w krawędź dachu, w wodę)
        if (!Navigation.SamplePosition(order.Point, 2f, out var onMesh)) return;
        Navigation.SetDestination(order.Unit, onMesh.Position);
    }
}
```

- `SamplePosition` szuka w promieniu 2 m w poziomie i dwa razy dalej w pionie, więc klik w ścianę budynku daje punkt u jej stóp, a nie na dachu kilka metrów wyżej.
- `SetDestination` wystarcza dla agentów (`NavAgent`). Jeśli jednostka ma iść tylko tam, dokąd dojdzie, sprawdź wcześniej `Navigation.IsReachable(start, punkt)`; agent, którego celu nie da się osiągnąć do końca, i tak idzie najbliżej, jak się da (`NavStatus.Arrived` z powodem `Partial`).
- Postać gracza sterowana wejściem (`CharacterController` z predykcją) nie jest agentem: jej ruch liczy klient i serwer z akcji wejścia. Dla niej serwer (albo klient z navmeshem) liczy `Navigation.FindPath(start, punkt, rogi)`, a kod gry zamienia kierunek do następnego rogu na wejście ruchu — tak samo jak każdy inny „autopilot”.

## Podgląd ścieżki na kliencie

Z navmeshem na klientach te same zapytania działają po stronie klienta, bez pytania serwera — do podglądu, nie do decyzji:

```csharp
Span<Vector3> corners = stackalloc Vector3[32];
int n = Navigation.FindPath(start, hit.Point, corners, out bool complete);
// narysuj linię przez corners[0..n); complete == false: cel nieosiągalny do końca
```

Serwer i tak liczy własną ścieżkę: klient mógłby mieć inny navmesh (np. przeszkody wycinające są tylko na serwerze).

## Pułapki

- **Kamera zreplikowana z serwera** (nie `ClientOnly`) jest rysowana z interpolowanej pozycji, a `World.Get<Transform>` daje ostatnią otrzymaną: promień może być o ułamek ticku obok tego, co widać. Kamery są zwykle `ClientOnly`.
- **Klient widzi tylko encje w swoim zasięgu** (interest management): `Physics.Raycast` nie trafi w ruchome encje daleko od gracza, bo klient ich nie ma. Poziom (Static) ma zawsze.
- **Bez fokusu** (okno w tle, w edytorze inne okno niż Gra) `Input.MousePosition` i przyciski są zerami: kliknięcie w okno Gra oddaje mu mysz.
