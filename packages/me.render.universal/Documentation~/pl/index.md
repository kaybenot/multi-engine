# Universal Render Pipeline

Domyślny pipeline renderowania silnika, używany przez klienty gry i edytor:

- **clustered forward**: tysiące świateł punktowych, stożkowych i powierzchniowych, a każdy piksel liczy tylko światła swojego klastra;
- **cienie**: kaskadowe mapy cieni dla słońca, atlas dla świateł lokalnych, sprzętowy PCF albo miękkie cienie PCSS, cache cieni statycznych;
- **materiały i shader graphy** ([Shader Graph](package:me.shadergraph)), rysowanie instancjami, obiekty przezroczyste sortowane od tyłu;
- **skinning na GPU**: modele ze szkieletem pozowane przez pakiet [Animacja](package:me.animation) są deformowane raz na klatkę przez pass compute *Skinning*, a cienie i renderer features rysują wynik jak zwykły mesh;
- **render graph** ([Grafika](package:me.graphics)) budowany co klatkę i **renderer features**, które dokładają do niego passy.

## Klatka i punkty wstrzyknięcia

Co klatkę pipeline opisuje swoje passy w render graphie. Między nimi są **punkty wstrzyknięcia** (injection points), w których renderer features dodają własne passy:

```text
BeforeRendering
BeforeShadows        | Shadows      (kaskady słońca, atlas świateł lokalnych)
AfterShadows         | Sky        (tablice, cubemapa, harmoniki, aerial perspective)
BeforeOpaque         | Opaque       (czyści cele kamery, chyba że feature narysował coś wcześniej)
                     | Sky, Aerial Perspective (apply)
AfterOpaque          | Grid         (tylko edytor)
BeforeTransparent    | Transparent  (od tyłu do przodu)
AfterTransparent
BeforePostProcessing | Exposure, Bloom, Color Grading LUT, Uber Post (HDR -> ekran)
AfterPostProcessing
AfterRendering       | Encode sRGB  (gdy features działały po post-processingu)
```

Graf wykonuje potem całą pracę Vulkana: bariery, tymczasowe tekstury (dzielące pamięć, gdy ich czasy życia się nie nakładają) i odrzucanie passów, których wyniku nikt nie używa. Okno → Analysis → Frame Debugger pokazuje wynik: każdy pass, jego tekstury i czas na GPU.

## HDR i post-processing

Scena jest rysowana do koloru kamery w **półprecyzyjnych floatach, liniowo, wstępnie naświetlonego**: każde światło jest mnożone przez ekspozycję, jakiej klatka się spodziewa, więc 100000 lx słońca mieści się w 16-bitowych floatach, a precyzja jest tam, gdzie obraz. Potem **post-processing** działa jako kilka przejść grafu renderowania, między punktami wstrzykiwania *BeforePostProcessing* i *AfterPostProcessing*:

| Przejście | Co robi |
|---|---|
| Exposure Histogram, Exposure | Automatyczna ekspozycja: histogram EV100 obrazu (ważony środkiem albo średni), średnia między dwoma percentylami, płynnie od poprzedniej klatki. CPU odczytuje ją kilka klatek później jako pre-exposure kolejnych klatek. Tryby stałe pomijają histogram. |
| Bloom Prefilter / Down / Up | Łańcuch tekstur od połowy (albo ćwiartki) rozdzielczości do kilku pikseli i z powrotem: miękki próg, filtr 13 próbek, upsampling namiotowy. |
| Color Grading LUT | Balans bieli, kontrast, lift / gamma / gain, cienie / półtony / światła, split toning, odcień i nasycenie oraz tonemapper, wypieczone w tablicę (16³, 32³ albo 64³, w ARRI LogC). Tylko gdy jakaś wartość się zmieniła. |
| Uber Post | Jedno przejście pełnoekranowe: dystorsja, aberracja chromatyczna, ekspozycja, bloom i brud obiektywu, winieta, LUT, ziarno, kodowanie sRGB z ditheringiem. |

Co robią, wynika z **volume'ów** kamery ([Volume](package:me.rendering/volumes.md)); ile mogą kosztować - z **poziomu jakości** (Ustawienia projektu → Quality). Bez volume'ów obraz jest neutralny: stała ekspozycja, przy której domyślne słońce wygląda jak wcześniej, bez tonemappingu.

Renderer features przed post-processingiem widzą obraz HDR (wartości powyżej 1, wstępnie naświetlone); po nim - obraz po korekcji, liniowy 0..1. W shaderach `meFrame.exposure.x` to pre-exposure, a `meExposed(nits)` zamienia fizyczną luminancję na skalę obrazu; emisja i kolory unlit nie są naświetlane (emisja 1 jest biała przy każdej ekspozycji).

## Niebo, światło otoczenia i odbicia

Efekt volume'u **Visual Environment** wybiera niebo: *None* (kolor tła kamery), *Gradient* (trzy kolory), *Cubemap* (tekstura panoramy equirectangular; jasność w nitach) albo *Physically Based* (atmosfera jak ziemska według Hillaire 2020, jak Physically Based Sky w HDRP). W każdej klatce, przed przejściem nieprzezroczystym:

| Przejście | Co robi |
|---|---|
| Sky Transmittance, Sky Multiple Scattering | Tablice atmosfery (256x64, 32x32). Tylko gdy zmienią się jej parametry. |
| Sky View | Światło nieba wokół kamery (192x108), z kierunku słońca i wysokości kamery (y = 0 świata to poziom morza). |
| Sky Cubemap | Niebo jako cubemapa 128², kilka ścian na klatkę (Quality → sky update frames), przefiltrowana do szorstkich odbić (GGX, jedna szorstkość na mip). |
| Sky Harmonics | Światło otoczenia: cubemapa jako harmoniki sferyczne L2. |
| Aerial Perspective | Powietrze przed obiektami: rozpraszanie i przepuszczalność w 32 warstwach widoku do 32 km. |

Po przejściu nieprzezroczystym **Sky** rysuje niebo tam, gdzie nic nie narysowano, a **Aerial Perspective (apply)** zamglenie na tym, co narysowano; materiały przezroczyste nakładają powietrze same. Z włączonym *Ambient From Sky* materiały biorą światło otoczenia (`meAmbient`) i odbicia (`meReflection`) z nieba zamiast z komponentu AmbientLight, a niebo fizyczne barwi światło słońca według tego, ile atmosfery przechodzi (czerwieńsze i ciemniejsze o zachodzie; na CPU `Sky::sunTransmittance`). Materiały widzą niebo przez set 0, bindingi 10–13 (`me_lighting.slang`).

Niebo z cubemapy przyjmuje na razie zwykłe 8-bitowe tekstury: jasność daje *Intensity*, nie plik (obrazy HDR nie są jeszcze importowane). Wypiekane reflection probe'y i oświetlenie nie są częścią tego.

## Antyaliasing i skala renderowania

Wybierany dla poziomu jakości (Ustawienia projektu → Quality → Anti-aliasing):

- **TAA** (czasowy): w każdej klatce projekcja przesuwa się o ułamek piksela (ciąg Haltona); wektory ruchu pochodzą z głębi (kamera) i z małego przejścia, które rysuje tylko encje poruszone od poprzedniej klatki (`DrawItem::entity`). Resolve miesza klatkę z przeniesioną historią (próbkowanie Catmull-Rom, przycinanie wariancji w YCoCg, ruch z najbliższej głębi, ważenie przeciw migotaniu, opcjonalne wyostrzanie). Przy **skali renderowania** poniżej 1 scena jest rysowana mniejsza, a TAA odtwarza pełną rozdzielczość (temporal upscaling). Wektory ruchu są w grafie jako `MotionVectors` dla features (rozmycie ruchu, własne efekty).
- **SMAA** (morfologiczny, wzorce ortogonalne) i **FXAA**: po tonemappingu, bez historii: bez smużenia, trochę więcej migotania.
- **None**.

Renderery, którym nie podano poziomu jakości (miniatury, podglądy), nie używają TAA.

## Renderer features

Ustawienia projektu → Rendering → **Renderer Features** to lista dodatkowych passów pipeline'u, jak Renderer Features w URP z Unity: dodajesz feature, ustawiasz punkt wstrzyknięcia i pola, zmieniasz kolejność albo go wyłączasz. Dwa są wbudowane:

| Feature | Robi |
|---|---|
| **Full Screen Pass** | rysuje materiał na całym obrazie: wbudowany efekt (Grayscale, Invert, Sepia, Vignette) albo Shader Graph typu *Full Screen*, który czyta dotychczasowy obraz (*Blit Source*) i głębię (*Scene Depth*) |
| **Render Objects** | rysuje jeszcze raz obiekty z kolejki i warstw renderowania, opcjonalnie innym materiałem i z innym testem głębi: obrysy, obiekty widoczne przez ściany, warstwa zawsze na wierzchu |

Własne features to klasy C# w skryptach gry (albo C++ w pakiecie). Pojawiają się na tej samej liście.

## Przykład użycia

Efekt post-processingu w C#, bez C++ i bez shaderów - `Scripts/Client/DamageFlash.cs`:

```csharp
using MultiEngine.Rendering;

[RendererFeature("Damage Flash", InjectionPoint.BeforePostProcessing, Description = "Barwi ekran po otrzymaniu obrażeń.")]
public sealed class DamageFlash : RendererFeature
{
    [Range(0, 1)] public float Strength = 0.5f;   // pola publiczne = ustawienia w Ustawieniach projektu

    Material? _effect;

    protected override void Create(Renderer renderer) => _effect = renderer.CreateEffect(BuiltinEffect.Sepia);

    public override void Record(RenderContext ctx)
    {
        _effect!.SetFloat("_Intensity", Strength);
        ctx.FullScreen("Damage Flash", _effect, ctx.CameraColor, ctx.CameraColor);
    }
}
```

Zbuduj skrypty, potem Ustawienia projektu → Rendering → Renderer Features → **Add Renderer Feature** → *Damage Flash*. Własny wygląd: zrób shader graph typu Full Screen (Projekt → Create → Full Screen Shader Graph) i użyj `renderer.CreateMaterial(asset)` zamiast wbudowanego efektu.

Przykład **Renderer Features (C#)** ma trzy gotowe features: jeden pass, dwa passy połączone tymczasową teksturą i ponowne rysowanie wybranych obiektów przez ściany. [Pisanie renderer features](renderer-features.md) opisuje całe API, stronę C++ i wydajność.
