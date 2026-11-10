# Pisanie renderer features

Renderer feature dokłada passy do klatki w jednym punkcie wstrzyknięcia. Podczas nagrywania niczego sam nie rysuje: **opisuje** passy, a render graph wykonuje je później w C++. Dlatego features są tanie i dlatego features w C# są tak samo szybkie jak w C++.

## W C#

Feature to klasa dziedzicząca po [RendererFeature](api:MultiEngine.Rendering.RendererFeature), zwykle w `Scripts/Client` (features działają tam, gdzie jest renderowanie: w klientach gry i w edytorze). Silnik sam ją znajduje po zbudowaniu skryptów; atrybut [RendererFeature](api:MultiEngine.Rendering.RendererFeatureAttribute) nadaje jej nazwę, domyślny punkt wstrzyknięcia i opis.

| Składowa | Wołana |
|---|---|
| `Create(Renderer)` | raz, przed pierwszą klatką: utwórz materiały |
| `Record(RenderContext)` | co klatkę i kamerę, w punkcie wstrzyknięcia feature'a |
| `OnSettingsChanged()` | po zmianie pól w Ustawieniach projektu |
| `Destroy()` | gdy instancja znika; utworzone przez nią materiały i tak są zwalniane |

**Ustawienia.** Pola publiczne to ustawienia feature'a, pokazywane i zapisywane w Ustawieniach projektu: `float` (z [Range](api:MultiEngine.Rendering.RangeAttribute) - suwak), `int`, `bool`, wyliczenia, `Vector4` z [Color](api:MultiEngine.Rendering.ColorAttribute), `AssetRef` (materiał), `uint` z [LayerMask](api:MultiEngine.Rendering.LayerMaskAttribute) (warstwy renderowania) i `string`. [Tooltip](api:MultiEngine.Rendering.TooltipAttribute) dodaje podpowiedź.

**Co daje [RenderContext](api:MultiEngine.Rendering.RenderContext):**

| Wywołanie | Dodaje |
|---|---|
| `FullScreen(nazwa, materiał, źródło, cel)` | trójkąt na cały ekran z materiałem, który czyta `źródło` jako Blit Source; źródło i cel mogą być tą samą teksturą |
| `DrawRenderers(nazwa, ustawienia)` | obiekty sceny jeszcze raz, wybrane po kolejce i warstwach renderowania, z opcjonalnym materiałem zastępczym, testem i zapisem głębi oraz cullingiem, do dowolnych celów |
| `Blit(nazwa, źródło, cel)` | kopię (skalowaną, gdy rozmiary się różnią) |
| `CreateTexture(nazwa, w, h, format)` | tymczasową teksturę na tę klatkę |
| `SetCameraColor(tekstura)` | robi z innej tekstury obraz kamery (używa go reszta klatki i ekran) |
| `CameraColor`, `CameraDepth`, `Width`, `Height`, `GetCamera(...)` | cele i kamera klatki |

Materiały daje [Renderer](api:MultiEngine.Rendering.Renderer): `CreateEffect(BuiltinEffect.X)` albo `CreateMaterial(asset)` dla `.mat` / `.shadergraph` (grafy Full Screen do `FullScreen`, dowolny graf jako materiał zastępczy). [Material.SetFloat / SetVector / SetColor](api:MultiEngine.Rendering.Material) ustawiają jego właściwości po nazwie (reference).

**Łączenie passów** przez tymczasową teksturę:

```csharp
public override void Record(RenderContext ctx)
{
    var toned = ctx.CreateTexture(Name + " Sepia", ctx.Width, ctx.Height);
    ctx.FullScreen(Name + " Sepia", _sepia!, ctx.CameraColor, toned);
    ctx.FullScreen(Name + " Vignette", _vignette!, toned, ctx.CameraColor);
}
```

**Ponowne rysowanie obiektów** - obiekty z warstwy renderowania 1 widoczne przez ściany:

```csharp
public override void Record(RenderContext ctx)
{
    ctx.DrawRenderers(Name, new DrawRenderersSettings(RenderQueue.Opaque)
    {
        LayerMask = 1u << 1,
        OverrideMaterial = _xray,          // np. płaski, jasny shader graph; null = ich własne materiały
        DepthTest = DepthTest.Greater,     // tylko tam, gdzie coś bliższego już jest narysowane
        DepthWrite = false,
    });
}
```

Błędy: wyjątek w `Record` wyłącza feature, dopóki nie zostanie utworzony ponownie (zmiana ustawień albo przebudowa skryptów), i trafia do konsoli - reszta klatki renderuje się dalej.

## W C++

Pakiet natywny rejestruje typ feature'a w `RendererFeatureRegistry` (`me/render/RendererFeature.h`) i implementuje `me::render::RendererFeature`. API C++ ma wszystko to, co C#, plus sam graf (`ctx.graph()`) do passów compute, własnych pipeline'ów i wszystkiego, co da się wyrazić w [render graphie](package:me.graphics).

```cpp
#include "me/packages/Package.h"
#include "me/render/RendererFeature.h"
#include "me/render/SceneRenderer.h"
using namespace me::render;

class TintFeature final : public RendererFeature {
    uint64_t asset_ = 0;
    void configure(const nlohmann::json& s) override { asset_ = s.value("material", uint64_t{0}); }
    void record(RenderContext& ctx) override {
        MaterialHandle m = ctx.renderer().materialFor(asset_);  // shader graph typu Full Screen
        ctx.fullScreen(ctx.name(), m, ctx.cameraColor(), ctx.cameraColor());
    }
};

class TintPackage final : public me::Package {
public:
    TintPackage() {
        RendererFeatureRegistry::instance().add({
            .id = "MyStudio.Tint", .displayName = "Tint", .description = "Graf Full Screen na obrazie.",
            .defaultInjection = InjectionPoint::BeforePostProcessing,
            .fields = {{"material", FeatureField::Kind::Material, uint64_t{0}, 0, 0, {}, "Shader graph typu Full Screen."}},
            .create = [] { return std::make_unique<TintFeature>(); },
            .source = "com.mystudio.tint"});
    }
    ~TintPackage() override { RendererFeatureRegistry::instance().removeSource("com.mystudio.tint"); }
};
```

Pakiet wpisuje `me.render.universal` w zależnościach `package.json` i buduje się z SDK jak każdy pakiet natywny (`me_add_package(... RUNTIME_FACTORY createTintPackage)`).

## Wydajność

- Feature kosztuje tyle, co jego passy, i nic ponad to. Nagrywanie odbywa się raz na klatkę i kamerę; zbudowanie i skompilowanie grafu to mikrosekundy dla kilkudziesięciu passów.
- **C# nie jest tu wolniejszy.** `Record` wykonuje kilka wywołań opisujących passy (kilka mikrosekund na klatkę); samo rysowanie - wiązanie pipeline'ów, descriptor sety, draw calle, bariery - zawsze dzieje się w C++. Efekt post-processingu w C# i ten sam efekt w C++ dają identyczną pracę GPU. Tak samo działa URP w Unity.
- Czas GPU kosztuje sama praca: każdy pass pełnoekranowy czyta i zapisuje cały obraz, a `DrawRenderers` rysuje wybrane obiekty jeszcze raz. Frame Debugger pokazuje czas GPU każdego passa.
- Tymczasowe tekstury są w puli: ten sam rozmiar i format w następnej klatce dostaje ten sam obraz, a tekstury o nienakładających się czasach życia dzielą pamięć.
- Passy, których nikt nie czyta, są odrzucane: feature renderujący do tekstury, której nikt nie używa, nic nie kosztuje na GPU.
