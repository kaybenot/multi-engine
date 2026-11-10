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
AfterShadows
BeforeOpaque         | Opaque       (czyści cele kamery, chyba że feature narysował coś wcześniej)
AfterOpaque          | Grid         (tylko edytor)
BeforeTransparent    | Transparent  (od tyłu do przodu)
AfterTransparent
BeforePostProcessing
AfterPostProcessing
AfterRendering       | Final        (kopiuje obraz kamery na ekran, jeśli feature go podmienił)
```

Graf wykonuje potem całą pracę Vulkana: bariery, tymczasowe tekstury (dzielące pamięć, gdy ich czasy życia się nie nakładają) i odrzucanie passów, których wyniku nikt nie używa. Okno → Analysis → Frame Debugger pokazuje wynik: każdy pass, jego tekstury i czas na GPU.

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
