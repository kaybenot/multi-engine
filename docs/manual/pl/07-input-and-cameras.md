# Wejście i kamery

Sterowanie i kamera należą do gry, nie do silnika. Silnik daje dwie rzeczy: **akcje wejścia** (co gracz robi i jakie klawisze to robią) i **kamery jako encje** (co gracz widzi). Systemy klienta łączą je w sterowanie konkretnej gry.

## Akcje wejścia

Akcja to nazwana czynność gracza: `Jump`, `Move`, `Look`. Do akcji przypisuje się **bindingi**: klawisze, przyciski myszy, gałki i przyciski pada. Kod gry pyta tylko o akcje, więc zmiana klawisza nie wymaga zmiany kodu, a gracz może przypisać własne klawisze.

Akcje są w `ProjectSettings/Input.json`, a edytuje się je w oknie **Okno → Ogólne → Akcje wejścia** (też: Ustawienia projektu → Input):

| Kolumna | Co tam jest |
|---|---|
| **Mapy akcji** | grupy akcji włączane i wyłączane razem, np. `Player` (chodzenie) i `UI` (menu) |
| **Akcje** | akcje mapy, pod każdą jej bindingi. PPM na akcji: dodaj binding, kompozyt, binding z modyfikatorem, duplikuj, usuń |
| **Właściwości** | zaznaczonej akcji (nazwa, typ, interakcja) albo bindingu (kontrolka, skala) |

Kontrolkę wybiera się z listy (klawiatura, mysz, pad, z wyszukiwarką) albo przyciskiem **Nasłuchuj**: naciśnij klawisz, przycisk albo wychyl gałkę. Zmiany zapisują się same i działają od razu, także w trwającym trybie gry.

### Typy akcji

| Typ | Wartość | Przykład |
|---|---|---|
| `Button` | wciśnięta albo nie | skok, atak, interakcja |
| `Axis` | jedna liczba | zoom, przepustnica |
| `Vector2` | dwie liczby (X w prawo, Y w górę) | ruch, rozglądanie się |

Gdy kilka bindingów działa naraz, wygrywa najsilniejszy (np. gałka wychylona do połowy przegrywa z wciśniętym `W`).

### Kompozyty

| Kompozyt | Części | Do czego |
|---|---|---|
| **Góra/Dół/Lewo/Prawo** (`2DVector`) | `up`, `down`, `left`, `right` | WASD albo strzałki jako `Vector2`; po skosie długość 1 |
| **Ujemny/Dodatni** (`1DAxis`) | `negative`, `positive` | dwa klawisze jako jedna oś, np. `-` / `=` do zoomu |
| **Z modyfikatorem** (`Modifier`) | `modifier`, `binding` | binding działa tylko z przytrzymanym modyfikatorem: PPM + ruch myszy, Shift + klik |

Każdy binding akcji `Axis` i `Vector2` ma **skalę** (X, Y). Ujemna odwraca oś. Ruch myszy jest w pikselach na klatkę, więc zwykle dostaje małą skalę (np. 0,005, żeby wynik był w radianach), a gałki dają -1..1 (z martwą strefą z ustawień).

### Interakcje (akcje `Button`)

| Interakcja | `Triggered` jest `true`... |
|---|---|
| **Press** (domyślna) | w klatce wciśnięcia |
| **Release** | w klatce puszczenia |
| **Hold** | raz, gdy jest trzymana przez *Hold time*; `HoldProgress` pokazuje postęp 0..1 |
| **Tap** | przy puszczeniu, jeśli była wciśnięta krócej niż *Max tap time* |
| **Multi tap** | na ostatnim z *Taps* szybkich stuknięć (2 = podwójne) |

Niezależnie od interakcji `IsPressed`, `WasPressed` i `WasReleased` mówią, co dzieje się z przyciskiem.

### Czytanie akcji w kodzie

```csharp
public sealed class PlayerControls : ClientSystem
{
    public override void OnTick(float dt)
    {
        Vector2 move = Input.Action("Move").Vector;        // WASD, strzałki albo lewa gałka
        if (Input.Action("Jump").Triggered) { /* ... */ }  // Spacja albo South (A / Cross)

        var use = Input.Action("Interact");                // Hold 0,5 s
        if (use.HoldProgress > 0) ShowProgress(use.HoldProgress);
        if (use.Triggered) Net.Send(new UseObject(target));
    }
}
```

Silnik liczy wszystkie akcje **raz na klatkę, zanim ruszy pierwszy system klienta**, więc każdy system widzi w tej klatce te same wartości. Nie ma callbacków ani zdarzeń wejścia do subskrybowania: system po prostu czyta stan akcji w `OnTick`. To celowe:

- ruch i rozglądanie się to wartości ciągłe, a nie zdarzenia (zdarzenie co klatkę albo stan odtwarzany ze zdarzeń to więcej kodu i błędów),
- przyciski i tak mają pola „w tej klatce” (`Triggered`, `WasPressed`), więc jednorazowe akcje są równie proste,
- jedna stała chwila liczenia daje deterministyczną kolejność i zero alokacji.

Wejście istnieje tylko u klienta. Serwer dostaje to, co klient z niego zrobi: `Net.SetMoveIntent` (ruch z predykcją) albo wiadomości RPC.

`Input.Action("Player/Jump")` wybiera mapę, gdy dwie mają akcję o tej samej nazwie. Nieznana nazwa zapisuje jeden błąd w konsoli i daje akcję, która nigdy nie jest wciśnięta. Mapę wyłącza `Input.Map("Player").Enabled = false` (np. gdy czat ma klawiaturę).

### Własne klawisze gracza

```csharp
var jump = Input.Action("Jump");
// menu „naciśnij nowy klawisz”:
if (Input.PressedControl is { } control) jump.SetBinding(0, control);   // np. "Keyboard/E"
Input.Action("Move").SetBinding(0, "Keyboard/I", part: "up");           // część kompozytu
jump.ResetBinding(0);       // jak w ustawieniach projektu
Input.ResetBindings();      // wszystko
```

Zmiany zapisują się w `Prefs` klienta (klucz `input.bindings`), więc przetrwają restart gry. `Bindings[i].DisplayName` daje tekst do menu (`Space`, `W/S/A/D`).

### Urządzenia bezpośrednio

Do rzeczy, które nie są akcjami: `Input.MousePosition` (piksele od lewego górnego rogu widoku, np. do wskazywania kursorem), `Input.ViewSize`, `Input.IsDown(Key.F3)` (skróty deweloperskie), `Input.IsDown(GamepadButton.Start)`, `Input.GamepadConnected`. Bez fokusu okna wszystko czyta się jako zero.

### Kursor

`Input.CursorMode` mówi, co robi kursor, gdy gra ma klawiaturę i mysz (`Input.HasFocus`):

| `CursorMode` | Kursor |
|---|---|
| `Free` (domyślnie) | widoczny, może wyjść poza widok: menu, ekwipunek |
| `Locked` | ukryty i trzymany w miejscu, mysz daje tylko `Input.MouseDelta` (obracanie kamerą); UI gry nie dostaje wskaźnika. Po zdjęciu blokady kursor wraca na środek widoku |
| `Confined` | widoczny, ale nie wyjdzie poza widok (przewijanie przy krawędzi, gra w oknie obok drugiego ekranu) |

Ustawiaj go przy zmianie stanu gry (otwarte menu: `Free`; powrót do gry: `Locked`); wartość zostaje. `Input.CursorLocked = true / false` to skrót dla `Locked` / `Free`. Bez fokusu (okno w tle) kursor jest zawsze wolny, a gra nie czyta żadnego wejścia; tryb wraca razem z fokusem.

W edytorze tym oknem jest okno Gra. Dopóki ma wejście, każdy klawisz trafia tylko do gry (Tab, strzałki i Alt nie chodzą po edytorze), a zablokowany kursor nie najeżdża na inne panele i w nie nie klika. **Shift+Esc** oddaje klawiaturę i mysz edytorowi; tak samo przejście do innej aplikacji albo kliknięcie w inny panel (przy wolnym kursorze). Kliknięcie w widok zabiera je z powrotem. Klawisze trybu gry działają także wtedy, gdy wejście ma gra: F5 / Ctrl+P zatrzymują, F6 / Ctrl+Shift+P pauzują (gra w pauzie oddaje wejście).

### Wejście symulowane (testy, asystenci AI)

Akcję można też „nacisnąć” bez urządzenia: narzędzie MCP `play_input` (i lista `inputs` w `play_run`) wciska, przytrzymuje i puszcza akcje albo ustawia wartość osi wybranemu klientowi trybu gry. W C++ to `ClientHost::simulateAction("Player/Jump", 1, 0, sekundy)`. Wartość jest łączona z urządzeniami (wygrywa silniejsza), działa bez fokusu okna, a interakcje (przytrzymanie, stuknięcie) liczą się jak dla klawisza. Kod gry nie musi nic o tym wiedzieć.

Symulowana mysz i klawiatura (`play_pointer`, `ui_interact`, `build_client_ui`, `build_client_input`; w C++ `ClientHost::queueSimulated`) zastępują wartości urządzenia raz na klatkę, na początku aktualizacji klienta, przed tym, jak UI weźmie swoje wejście. To, czego użyło UI, gra nie widzi, tak samo jak przy prawdziwej myszy: kliknięcie w przycisk albo w cokolwiek pod dokumentem Modal (menu pauzy) nigdy nie dochodzi do akcji gry.

## Kamery

Kamera to encja z komponentem [Camera](api:Camera) i [Transform](api:Transform). Klient rysuje to, co widzi kamera o najwyższym `Priority`, patrząc wzdłuż osi „do przodu” encji (-Z). Bez kamery widać czarny ekran z napisem *No camera*.

| Pole | Znaczenie |
|---|---|
| `Projection` | perspektywa albo ortograficzna (strategie, izometria, 2D) |
| `FieldOfView` | pionowy kąt widzenia w stopniach (perspektywa) |
| `OrthographicSize` | połowa wysokości widoku w metrach (ortograficzna) |
| `NearClip`, `FarClip` | zakres odległości, który jest rysowany |
| `Priority` | przy kilku kamerach rysuje ta z najwyższym; zmiana priorytetów przełącza kamery |
| `ClearColor` | kolor tła |

### Kamera jest po stronie klienta

Każdy gracz ma własną kamerę, a serwer nie potrzebuje żadnej. Dlatego kamera w scenie ma komponent **ClientOnly**: serwer nie tworzy takiej encji, a każdy klient przy starcie tworzy jej własną kopię (z lokalnym id) i może ją dowolnie przesuwać. Nic z niej nie idzie przez sieć. **Encja → Kamera** w edytorze tworzy encję z `Camera` i `ClientOnly`, ustawioną tak, jak patrzy widok sceny. `ClientOnly` przyda się też do innych rzeczy tylko dla klientów: dekoracji, efektów, punktów zaczepienia UI.

Kamerę można też utworzyć w kodzie klienta (`World.Create()` + `World.Add(e, new Camera())`): encje tworzone przez klienta są zawsze lokalne.

### Kamera za graczem

Kamerę prowadzi system klienta. Stan kamery (kąt, odległość) trzymaj w komponencie na encji kamery, nie w polach systemu:

```csharp
[Component]
public partial struct OrbitCamera : IComponent   // Scripts/Client: tylko klient, nic nie jest replikowane
{
    public float Yaw, Pitch, Distance;
    public OrbitCamera() { Pitch = -0.4f; Distance = 12; }
}

public sealed class CameraSystem : ClientSystem
{
    public override void OnTick(float dt)
    {
        var camera = Camera.FindActive(World);
        if (!camera.IsValid || !World.Has<OrbitCamera>(camera)) return;
        ref var orbit = ref World.Get<OrbitCamera>(camera);
        Vector2 look = Input.Action("Look").Vector;     // np. PPM + ruch myszy, skala 0,005
        orbit.Yaw -= look.X;
        orbit.Pitch = Math.Clamp(orbit.Pitch + look.Y, -1.4f, 0.2f);

        var player = MyCharacter();                     // encja, którą ten klient steruje
        if (!player.IsValid) return;
        Net.TryGetInterpolated(player, out var target, out _);
        target.Y += 1.5f;
        var forward = new Vector3(-MathF.Sin(orbit.Yaw) * MathF.Cos(orbit.Pitch), MathF.Sin(orbit.Pitch),
                                  -MathF.Cos(orbit.Yaw) * MathF.Cos(orbit.Pitch));
        ref var view = ref World.Get<Transform>(camera);
        view.Position = target - forward * orbit.Distance;
        view.LookAt(target);
    }
}
```

Ruch względem kamery: `Transform.Forward` / `Transform.Right` kamery albo jej `Yaw`. Kursor → promień w świecie: `camera.ScreenPointToRay(transform, Input.MousePosition, Input.ViewSize, out origin, out direction)`; cały łańcuch aż do celu jednostki na navmeshu: [Od kliknięcia do punktu w świecie](click-to-world.md).

## Edytor: widoki Scena i Gra

- **Scena** zawsze ma kamerę edytora (PPM + WASD/QE lot), także w trybie gry. Pokazuje świat wybrany w Hierarchii (serwer albo klient N): można w nim zaznaczać encje, przesuwać je gizmem i przeglądać ich komponenty. Zmiany w trybie gry znikają po Stop.
  Siatka na wysokości 0 (linie co 1 m i co 10 m, oś X czerwona, Z niebieska) nigdy nie przykrywa powierzchni leżących w jej płaszczyźnie (wbudowany Plane, spód sześcianu, teren na wysokości 0) i nie widać jej pod obiektami; obiekty przechodzące przez y = 0 przecinają ją tam, gdzie przechodzą. Linie gasną tam, gdzie oczko siatki ma tylko kilka pikseli (daleko i przy patrzeniu wzdłuż płaszczyzny), żeby nie tworzyły mory.
- **Gra** pokazuje to, co widzi gracz: kamerę klienta (wybór klienta na pasku okna, gdy jest ich kilka) z jego regułami rysowania, bez siatki i nakładek edytora. Ma proporcje do wyboru (dowolne, 16:9, 16:10, 4:3, 21:9). W trybie gry to okno gracza: kliknij w nie, żeby klawiatura, mysz i pad szły do tego klienta, Shift+Esc oddaje je edytorowi ([Kursor](#kursor)). Poza trybem gry pokazuje kamerę ze sceny, więc widać kadr przed uruchomieniem.

Oba widoki są zakładkami obok siebie, a przeciągnięcie zakładki obok drugiej pozwala oglądać je naraz (np. graj w oknie Gra i zaznaczaj rzeczy w Scenie). Rysowane jest tylko to, co widać.
