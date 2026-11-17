# Shader Graph

Shadery budowane z node'ów w edytorze. Graf jest zamieniany na kod [Slang](https://shader-slang.com/) i kompilowany do SPIR-V; oświetlenie, cienie i transformacje silnika są dokładane wokół niego, więc graf opisuje tylko *powierzchnię*: kolor, normalną, metaliczność, gładkość, emisję, alfę i opcjonalnie ruch wierzchołków.

| Typ materiału | Do |
|---|---|
| **Lit** | obiektów oświetlanych przez światła i cienie (PBR: GGX + Lambert) |
| **Unlit** | płaskiego koloru, efektów, obiektów w stylu UI |
| **Full Screen** | post-processingu dla renderer feature Full Screen Pass: *Blit Source* to dotychczasowy obraz, *Scene Depth* - głębia ([Universal Render Pipeline](package:me.render.universal)) |

Pakiet importuje też tekstury (PNG, JPG, TGA, BMP, HDR; jako kolor, normal mapę albo dane) i edytuje materiały (`.mat`: graf plus wartości właściwości). To pakiet edytora: gry zawierają skompilowane shadery i zaimportowane tekstury, nigdy edytor grafów ani kompilator.

## Przykład użycia: materiał

1. Panel Projekt → Create → **Lit Shader Graph**, kliknij dwukrotnie.
2. Na tablicy (blackboard) **+** → *Texture 2D*: właściwość ustawiana per materiał, z nazwą referencyjną (np. `_MainTex`). Przeciągnij ją na płótno.
3. Spacja → *Sample Texture 2D*; połącz właściwość z jego wejściem Texture, a wyjście RGBA z **Base Color**.
4. Zapisz (Ctrl+S): graf się kompiluje; błędy pokazują się na node'ach.
5. Prawy przycisk na grafie → **Create Material**, ustaw teksturę w materiale, przeciągnij materiał na model (albo ustaw `Model.Material`).

W C# materiał albo graf to [AssetRef](api:AssetRef): pole twojego komponentu ustawione w Inspektorze i skopiowane do `Model.Material`:

```csharp
[Component]
public partial struct Skin : IComponent
{
    public AssetRef Gold;   // wybierz .mat w Inspektorze
}

// serwer: zmiana wyglądu encji; replikowana do każdego klienta, który ją widzi
ref var model = ref World.Get<Model>(entity);
model.Material = World.Get<Skin>(entity).Gold;
```

## Przykład użycia: efekt na cały ekran

Create → **Full Screen Shader Graph**. Domyślny graf łączy *Blit Source* z Base Color (obraz bez zmian). Wstaw node'y pomiędzy - np. *Saturation* albo *Scene Depth* do *Lerp* dla mgły - zapisz, potem dodaj **Full Screen Pass** w Ustawieniach projektu → Rendering → Renderer Features z *Effect: Material* i tym grafem.

## Modele ze szkieletem

Animowane modele ([Animacja](package:me.animation)) są deformowane, zanim graf się wykona, więc *Position* i *Normal Vector* to już poza po skinningu, a wejście Vertex może je dalej przesuwać. **Bind Pose Position** i **Bind Pose Normal** dają mesh sprzed skinningu (w przestrzeni obiektu albo świata): tekstura proceduralna albo triplanar podpięta pod nie trzyma się skóry, zamiast przesuwać się po niej podczas ruchu. Dla zwykłych meshy są takie same jak Position / Normal Vector.

## Własne node'y w Slangu

Dwa sposoby, bez przebudowy silnika:

- node **Custom Function**: wejścia i wyjścia zapisane jak lista parametrów (`float3 A, float B`) i ciało funkcji;
- **biblioteka node'ów**: dowolny plik `.slang` w `Assets`, którego funkcje są oznaczone `// @node Kategoria/Nazwa: opis` (Projekt → Create → Slang Node Library):

```hlsl
#include "me_nodes.slang"

// @node Retro/Posterize: Reduces each color channel to a few levels.
float3 Posterize(float3 Color, float Levels /*= 6*/)
{
    float l = max(Levels, 2.0);
    return floor(saturate(Color) * l) / (l - 1.0);
}
```

Parametry to wejścia node'a (`/*= wartość*/` ustawia domyślną), parametry `out` i wartość zwracana to wyjścia. Biblioteka może używać pomocników shaderów silnika (`me_core.slang`: kamera, czas, transformacje; `me_nodes.slang`: szum, mieszanie, funkcje koloru). Przykład **Effect Nodes** zawiera małą bibliotekę efektów retro.

Każdy graf jest kompilowany trzy razy: dla poziomu Full renderera, dla poziomu Compat (starsze karty, SPIR-V 1.3, [Grafika](package:me.graphics)) i dla WebGPU (WGSL, [Grafika (WebGPU)](package:me.graphics.webgpu)); wszystkie trafiają do skompilowanego shadera. Kod, który musi się różnić, sprawdza `#if ME_TIER_COMPAT` albo `#if ME_BACKEND_WEBGPU`. Na Compat `ddx`, `ddy` i `fwidth` to własne wersje silnika (`me_tier.slang`), więc biblioteki node'ów używają ich jak zwykle.
