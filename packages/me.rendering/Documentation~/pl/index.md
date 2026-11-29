# Renderowanie (dane)

Jak wygląda świat, jako zwykłe dane wspólne dla wszystkich procesów. Ten pakiet **nie ma kodu graficznego**: definiuje komponenty i formaty zasobów, rejestruje je i pozwala im się replikować. Serwer dedykowany też je trzyma (nie ma GPU), żeby klienci dowiedzieli się, co narysować; [Grafika (Vulkan)](package:me.graphics) i pipeline renderowania, np. [Universal Render Pipeline](package:me.render.universal), rysują je na klientach i w edytorze.

| Komponent | Co to jest |
|---|---|
| [Model](api:Model) | siatka z materiałem, kolorem, flagami cieni i warstwami renderowania; nowy to wbudowany sześcian z materiałem Default Lit (szczegóły niżej) |
| [Foliage](api:Foliage) | wiele kopii jednego modelu (trawa, krzaki, drzewa) bez encji dla każdej: kopie są w pliku `.foliage` i rysowane jako instancje jednej siatki, do pewnej odległości od kamery. Hierarchy → **Zamień na roślinność** robi ją z encji pokazujących ten sam model |
| [DirectionalLight](api:DirectionalLight) | słońce: równoległe światło z kaskadowymi cieniami |
| [PointLight](api:PointLight), [SpotLight](api:SpotLight), [AreaLight](api:AreaLight) | światła lokalne o zasięgu, opcjonalnie z cieniami |
| [AmbientLight](api:AmbientLight) | kolory nieba / horyzontu / ziemi, lekko oświetlające wszystko |
| [Volume](api:Volume) | post-processing, niebo, mgła i chmury dla miejsca albo wszędzie, z profilu `.volume`. Zobacz [Volume](volumes.md) |
| [LocalFogVolume](api:LocalFogVolume) | prostopadłościan mgły wolumetrycznej |
| [Camera](api:Camera) | widok gracza: perspektywa albo ortograficzna, pole widzenia, zakres, priorytet, kolor tła. Tylko u klientów (encja `ClientOnly` albo tworzona przez kod klienta), nic nie jest replikowane; rysuje kamera o najwyższym priorytecie. Zob. [Wejście i kamery](input-and-cameras.md) |

Jednostki światła są fizyczne (luksy, lumeny, EV100): zobacz [Volume](volumes.md#jednostki).

Zasoby: `.volume` (profile volume'ów), `.mesh` (zaimportowane modele, zob. [Import modeli](package:me.modelimport.assimp)), materiały `.mat` i shader graphy ([Shader Graph](package:me.shadergraph)).

## Siatka i materiał modelu

Nowy `Model` (Dodaj komponent, **Encja → Obiekt 3D**, `new Model()` w C#, narzędzia MCP) ma od razu wpisane wartości, widoczne w inspektorze:

- **Mesh** = wbudowany **Cube** (`BuiltinAssets.Cube`); pozostałe wbudowane: Sphere, Plane, Cylinder, Capsule. W pickerze są na początku listy, oznaczone „(wbudowany)”.
- **Material** = wbudowany **Default Lit** (`BuiltinAssets.DefaultLit`): części zaimportowanego modelu dostają materiały, które zrobił dla nich importer; części bez materiału, wbudowane siatki i siatki bez części dostają domyślny materiał oświetlany (kolory wierzchołków × tint).

Brak wartości nigdy nie jest po cichu zastępowany:

| Sytuacja | Co widać |
|---|---|
| Mesh wyczyszczony (`AssetRef.None`) | nic się nie rysuje; inspektor ostrzega, w widoku Sceny encja ma ikonę |
| Mesh wskazany, ale niezaimportowany / plik nie istnieje | **siatka błędu**: sześcian z materiałem błędu, ostrzeżenie w konsoli |
| Material wyczyszczony | **materiał błędu**: fioletowo-czarna szachownica (pola 0,5 m w przestrzeni świata, bez oświetlenia), ostrzeżenie |
| Material nie istnieje, nie jest materiałem ani Shader Graphem, albo jego shader się nie skompilował | materiał błędu, ostrzeżenie z przyczyną |
| Efekt VFX się nie skompilował | siatka błędu (0,5 m) w miejscu efektu |
| Siatka albo tekstura jeszcze się wczytuje (edytor) | nic / wartość domyślna tekstury do czasu wczytania: to nie błąd |

Ostrzeżenie w konsoli pojawia się raz na encję i przyczynę (z nazwą encji), nie co klatkę. Materiał błędu rzuca cienie jak każda nieprzezroczysta powierzchnia i działa we wszystkich przebiegach (prepass, cienie, MSAA, wektory ruchu) na Vulkanie (Full i Compat) i WebGPU.

Sceny i prefaby zapisane przed wersją 4 miały 0 zarówno dla sześcianu, jak i dla „materiałów modelu”; przy wczytaniu te zera zamieniają się na Cube i Default Lit, więc stare sceny wyglądają tak samo. `Foliage` stosuje te same zasady.

## Przykład użycia

Skoro to dane, kod gry „renderuje”, zmieniając komponenty na serwerze - bez wywołań rysowania:

```csharp
// Scripts/Server/LampSystem.cs
using System.Numerics;

public sealed class LampSystem : ServerSystem
{
    public override void OnStart()
    {
        var lamp = World.Create();
        World.Add(lamp, new Transform { Position = new Vector3(2, 0, 0), Scale = new Vector3(0.3f, 2, 0.3f) });
        World.Add(lamp, new Model { Tint = 0xFF40C0FF });          // 0xAABBGGRR: pomarańczowy
        World.Add(lamp, new PointLight { Color = 0xFF40C0FF, Intensity = 4e6f, Range = 8f, CastShadows = 1 });
    }

    public override void OnTick(float dt)
    {
        // migotanie: replikowane do każdego klienta, który widzi lampę
        foreach (var e in World.Query<PointLight>())
            World.Get<PointLight>(e).Intensity = 3.5e6f + 0.5e6f * MathF.Sin(Environment.TickCount64 * 0.01f);
    }
}
```

Model jako zasób zwykle ustawia się w edytorze (przeciągnij model na scenę albo wybierz go w Inspektorze) albo trzyma w polu [AssetRef](api:AssetRef) własnego komponentu i kopiuje do `Model.Mesh`. Przykład **Orbiting Lights** buduje w ten sposób całą scenę.

Kolory są w sRGB spakowanym jako `0xAABBGGRR` (czerwony w najniższym bajcie) - w tym formacie czyta je GPU.

## Warstwy renderowania

`Model.Layers` to maska bitowa (warstwa 0 = 1, warstwa 1 = 2, ...). Sama niczego nie ukrywa: renderer features używają jej do wyboru obiektów, np. rysują warstwę 1 jeszcze raz jako obrys albo przez ściany (Ustawienia projektu → Rendering → Renderer Features).

## Ustawienia

Ustawienia projektu → **Rendering**: kolor tła, pole widzenia, ścieżka renderowania, limity świateł, cienie (kaskady, rozdzielczość, filtrowanie: sprzętowy PCF albo miękkie cienie PCSS, atlas świateł lokalnych i cache, bias), lista **renderer features** oraz **Graphics API** (co klient gry próbuje najpierw: Auto = Vulkan, a gdy nie działa, WebGPU z pakietem [Grafika (WebGPU)](package:me.graphics.webgpu)) i **Full tier** (wyłączony: klienci gry używają poziomu Compat na każdym komputerze, do sprawdzenia, jak gra wygląda na starszych kartach). Są zapisane tutaj, w pakiecie danych, żeby build serwera dedykowanego miał ten sam plik ustawień; używają ich tylko klienci.

## Urządzenie graficzne (C#)

`Graphics` mówi, czym klient rysuje: `Graphics.Backend` (`Vulkan` albo `WebGPU`; `None` na serwerze dedykowanym), `Graphics.Tier` (`Full` albo `Compat` na starszych kartach i na WebGPU), `Graphics.TierReason` (dlaczego ten poziom), `Graphics.BackendReason` (dlaczego to API: kto o nie poprosił i co nie ruszyło wcześniej), `Graphics.Adapter` (karta) i `Graphics.ApiVersion`. To samo pokazuje F3 w kliencie gry. Na Compat renderer sam ogranicza drogie efekty ([Universal Render Pipeline](package:me.render.universal)); gra może dodatkowo ukryć opcje, których tam nie ma:

```csharp
if (Graphics.Tier == GraphicsTier.Compat)
    Log.Info($"Starsza karta ({Graphics.Adapter}): {Graphics.TierReason}");
```

### Wybór API przez gracza

Silnik nie ma własnego menu ustawień; gra daje graczowi wybór API w swoim (np. Ustawienia → Grafika → API: Auto / Vulkan / WebGPU). Wybór jest zapisywany w Prefs klienta (klucz `graphics.api`) i działa od następnego startu gry. Klient czyta go, zanim powstanie okno. To preferencja: gdy wybrane API nie działa na komputerze, gra używa drugiego. `--rhi` w wierszu poleceń ma pierwszeństwo.

```csharp
// w systemie klienta (Prefs to prefs klienta)
if (GraphicsSettings.IsApiAvailable(GraphicsApi.WebGPU))   // build ma pakiet me.graphics.webgpu
{
    GraphicsSettings.SetApi(Prefs, GraphicsApi.WebGPU);     // zapisane od razu
    Session.Restart();                                      // gra startuje od nowa z tym samym wierszem poleceń
}
GraphicsApi chosen = GraphicsSettings.GetApi(Prefs);        // Auto, Vulkan albo WebGPU
```

`Session.Restart()` w trybie gry edytora i na serwerze tylko zapisuje informację w konsoli.

### Tryb okna, rozdzielczość i V-Sync

`DisplaySettings` zmienia okno gry w trakcie gry: **tryb okna** (`Windowed`: okno, `Borderless`: bez ramki na cały ekran w rozdzielczości pulpitu, `Fullscreen`: pełny ekran na wyłączność, monitor przełącza się na wybraną rozdzielczość), **rozdzielczość** (rozmiar okna albo tryb monitora w `Fullscreen`) i **V-Sync** (klatki czekają na monitor: bez rozrywania obrazu, najwyżej tyle klatek, ile odświeża monitor; wyłączony: tyle klatek, ile komputer narysuje, bez rozrywania tam, gdzie monitor na to pozwala). `Apply` zmienia okno przed następną klatką i zapisuje wybór w Prefs klienta (`display.windowMode`, `display.resolution`, `display.vsync`). Klient czyta je przy następnym starcie, zanim otworzy okno. Bez wyboru okno idzie za Project Settings → Player (rozmiar okna, Fullscreen = bez ramki, V-Sync); `--no-vsync` w wierszu poleceń nadal wyłącza V-Sync.

```csharp
// Ustawienia → Grafika w systemie klienta (Prefs to prefs klienta)
var now = DisplaySettings.Current;                          // null w trybie gry edytora i na serwerze
foreach (Resolution r in DisplaySettings.Resolutions)       // monitora, od największej: 2560x1440, 1920x1080, ...
    Log.Info($"{r.Width} x {r.Height}, {r.RefreshRate:0} Hz");
DisplaySettings.Apply(Prefs, new DisplayChoice(WindowMode.Fullscreen, new Resolution(1920, 1080), VSync: false));
DisplayChoice? stored = DisplaySettings.Load(Prefs);        // wybór gracza (null: brak)
DisplaySettings.Reset(Prefs);                               // od następnego startu znów Project Settings → Player
```

Rozdzielczość, której monitor nie ma w `Fullscreen`, zamienia się na najbliższą większą (gdy większej nie ma: rozdzielczość pulpitu). W trybie gry edytora nie ma okna gry: `IsAvailable` to false, `Apply` zapisuje wybór i notuje go w konsoli, a okno edytora się nie zmienia. Klient uruchomiony w tle przez narzędzia asystenta AI (`--background`) rysuje poza ekranem: `Windowed` zmienia rozmiar jego klatek, pozostałe tryby widać tylko w `Current`.
