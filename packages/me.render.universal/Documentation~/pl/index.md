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
                     | Cloud Shadows, Cloud Ambient, Clouds
                     | Water Spectrum, Water Waves, Water Slopes
                     | Fog Inject, Fog Integrate (mgła wolumetryczna)
BeforeOpaque         | Depth Prepass, GTAO, SSR, SSGI (when on)
                     | Opaque       (czyści cele kamery, chyba że feature narysował coś wcześniej)
                     | MSAA: Far Depth, Sky + Clouds do tła, Resolve
                     | Sky, Clouds (apply), Water, Aerial Perspective (apply), Fog / Underwater
AfterOpaque          | Grid         (tylko edytor)
BeforeTransparent    | Transparent  (od tyłu do przodu)
AfterTransparent
BeforePostProcessing | TAA, Depth Of Field, Motion Blur
                     | Exposure, Bloom, Color Grading LUT, Uber Post (HDR -> ekran)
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

Co robią, wynika z **volume'ów** kamery ([Volume](package:me.rendering/volumes)); ile mogą kosztować - z **poziomu jakości** (Ustawienia projektu → Quality). Bez volume'ów obraz jest neutralny: stała ekspozycja, przy której domyślne słońce wygląda jak wcześniej, bez tonemappingu.

Renderer features przed post-processingiem widzą obraz HDR (wartości powyżej 1, wstępnie naświetlone); po nim - obraz po korekcji, liniowy 0..1. W shaderach `meFrame.exposure.x` to pre-exposure, a `meExposed(nits)` zamienia fizyczną luminancję na skalę obrazu; emisja i kolory unlit nie są naświetlane (emisja 1 jest biała przy każdej ekspozycji).

## Niebo, światło otoczenia i odbicia

Efekt volume'u **Visual Environment** wybiera niebo: *None* (kolor tła kamery), *Gradient* (trzy kolory), *Cubemap* (tekstura panoramy equirectangular; jasność w nitach) albo *Physically Based* (atmosfera jak ziemska według Hillaire 2020). W każdej klatce, przed przejściem nieprzezroczystym:

| Przejście | Co robi |
|---|---|
| Sky Transmittance, Sky Multiple Scattering | Tablice atmosfery (256x64, 32x32). Tylko gdy zmienią się jej parametry. |
| Sky View | Światło nieba wokół kamery (192x108), z kierunku słońca i wysokości kamery (y = 0 świata to poziom morza). |
| Sky Cubemap | Niebo jako cubemapa 128², kilka ścian na klatkę (Quality → sky update frames), przefiltrowana do szorstkich odbić (GGX, jedna szorstkość na mip). |
| Sky Harmonics | Światło otoczenia: cubemapa jako harmoniki sferyczne L2. |
| Aerial Perspective | Powietrze przed obiektami: rozpraszanie i przepuszczalność w 32 warstwach widoku do 32 km. |

Po przejściu nieprzezroczystym **Sky** rysuje niebo tam, gdzie nic nie narysowano, a **Aerial Perspective (apply)** zamglenie na tym, co narysowano; materiały przezroczyste nakładają powietrze same. Z włączonym *Ambient From Sky* materiały biorą światło otoczenia (`meAmbient`) i odbicia (`meReflection`) z nieba zamiast z komponentu AmbientLight, a niebo fizyczne barwi światło słońca według tego, ile atmosfery przechodzi (czerwieńsze i ciemniejsze o zachodzie; na CPU `Sky::sunTransmittance`). Materiały widzą niebo przez set 0, bindingi 10–13 (`me_lighting.slang`).

Niebo z cubemapy przyjmuje na razie zwykłe 8-bitowe tekstury: jasność daje *Intensity*, nie plik (obrazy HDR nie są jeszcze importowane). Wypiekane reflection probe'y i oświetlenie nie są częścią tego.

## Chmury

**Volumetric Clouds** (tylko niebo fizyczne; poziom jakości *clouds* 1–3) to warstwa między dwiema sferami wokół planety (*Bottom Altitude*, *Thickness*). Kształt dają powtarzalne szumy 3D generowane przy starcie (Perlin-Worley i Worley, 64³ i 32³) i mapa pogody - tekstura (r = pokrycie, g = typ: stratus .. cumulus) albo szum proceduralny progowany przez *Coverage* - przesuwane wiatrem. Przejścia:

| Przejście | Co robi |
|---|---|
| Cloud Shadows | Mapa 256² wokół kamery (8 km): ile światła słońca przechodzi przez chmury. Czytają ją materiały i mgła wolumetryczna (`meCloudShadow`). |
| Cloud Ambient | 64 kierunki przez chmury: przyciemniają światło otoczenia i odbicia nieba i dodają własne światło (pochmurny dzień jest szary, nie niebieski). |
| Clouds | Ray-marching w ćwiartce (jakość 1) albo połowie rozdzielczości, 32–64 kroki, w każdej klatce z innym przesunięciem startu, mieszane z przeniesionymi poprzednimi klatkami. Oświetlone słońcem (krótki marsz w jego stronę, Beer + powder, dwupłatowa funkcja fazy) i niebem; zamglone aerial perspective. |
| Clouds (apply) | Na niebie (po jego tle, przed aerial perspective i mgłą), z **Cloud Layer** za nimi. |

**Cloud Layer** to tania warstwa 2D na danej wysokości (proceduralna albo z tekstury), dla każdego nieba; na poziomie jakości 0 to jedyne rysowane chmury. Chmury przesuwają się z `SceneView.time`: ten sam czas u każdego klienta daje to samo niebo.

## Woda

Powierzchnie wody z pakietu [me.water](package:me.water) (oceany, jeziora, rzeki) są rysowane po niebie i chmurach:

| Przejście | Co robi |
|---|---|
| Water Spectrum, Water Waves, Water Slopes | Dla każdego widma fal w widoku: amplitudy symulacji CPU rozwinięte do tego czasu (fazy w podwójnej precyzji) i przekształcone (dwie rozdzielne sumy po 64 wyrazy na pasmo) w mapy przesunięć i ich nachylenia. |
| Water Background | Kopia koloru i głębi kamery (to, co pokazuje refrakcja). |
| Water | Powierzchnie: siatka oceanu gęstsza przy kamerze, siatka na każdym jeziorze / rzece; odbicia, słońce, refrakcja z pochłanianiem i rozpraszaniem, piana, kaustyki. Zapisuje głębię: aerial perspective, mgła i obiekty przezroczyste są po niej. |
| Underwater | Z kamerą pod wodą (sprawdzane na CPU względem tych samych fal): woda przed wszystkim, zamiast aerial perspective i mgły. |

## Mgła

Efekt volume'u **Fog** to wykładnicza mgła wysokościowa: pełna gęstość (*Mean Free Path*: odległość, która zasłania ~63%) poniżej *Base Height*, rzednąca wyżej, nic dalej niż *Max Distance*. Jej kolor to rozmyte niebo w danym kierunku (razy *Tint*) albo stały kolor w nitach. Liczona analitycznie wzdłuż każdego promienia widoku, więc kosztuje jedno przejście pełnoekranowe (**Fog**, po niebie i aerial perspective); materiały przezroczyste nakładają ją same (`meApplyFog`).

Z włączonym **Volumetric** (i gdy pozwala poziom jakości) pierwsze *Volumetric Distance* metrów to siatka froxeli - kafelki ekranu po 8 albo 16 pikseli x 32–128 warstw głębi, gęściej przy kamerze:

| Przejście | Co robi |
|---|---|
| Fog Inject | Każdy froxel: gęstość mgły (mgła wysokościowa, *Noise* niesiony wiatrem, pudełka **LocalFogVolume**) i światło, które rozprasza w stronę kamery - słońce z mapą cieni (smugi światła), światło otoczenia albo nieba, klastrowane światła punktowe / spot / powierzchniowe z cieniami - z funkcją fazy Henyey-Greensteina (*Anisotropy*). Mieszany z froxelami poprzedniej klatki (przeniesionymi; *Temporal Blend*), w każdej klatce z innym przesunięciem w głąb. |
| Fog Integrate | Każda kolumna froxeli od kamery: rozproszone światło i przepuszczalność (całkowanie zachowujące energię). |

Za siatką ciągnie się mgła analityczna. Przejścia używają zestawu klatki sceny (set 0, także w compute) i własnego (set 1); scałkowany wolumen to binding 14 zestawu klatki (`me_fog.slang`). **LocalFogVolume** (Encja → Volume → Local Fog Volume) dodaje pudełko mgły z własnym kolorem, gęstością, miękkimi krawędziami i szumem; wymaga włączonej mgły globalnej i trybu wolumetrycznego.

## Efekty w przestrzeni ekranu

| Efekt (volume) | Jak |
|---|---|
| Ambient Occlusion | **Depth Prepass** (obiekty nieprzezroczyste z własnym etapem wierzchołków, zapisujące głębię i normalne), potem **GTAO** w połowie rozdzielczości (dwa przekroje, sześć kroków na stronę) i rozmycie zależne od głębi. Materiały mnożą przez nie światło otoczenia (a światło bezpośrednie według *Direct Lighting Strength*). |
| Screen Space Reflections | Ten sam prepass; promienie w połowie rozdzielczości, przycięte do ekranu, marszowane po głębi (trafienie: przejście promienia za powierzchnię, bisekcja, test grubości); wynik to miejsce trafienia w obrazie poprzedniej klatki i szerokość stożka tam. Materiały od *Min Smoothness* (domyślnie 0,2) czytają obraz poprzedniej klatki (historia koloru z mipami, wiązanie 24) z mipa dobranego do swojej chropowatości — ostro na gładkich, rozmyte na chropowatych. Woda śledzi własne odbicia po obrazie za nią. |
| Depth Of Field | Po TAA: *Gaussian* (zakresy bliży / dali) albo *Bokeh* (cienka soczewka: odległość ostrości, przysłona, ogniskowa); zbieranie 40 próbek z dysku, które zostawia ostry pierwszy plan ostrym. |
| Motion Blur | Po głębi ostrości: 12 próbek wzdłuż wektorów ruchu (z TAA; bez TAA liczone są wektory kamery). |

Materiały nieprzezroczyste czytają okluzję i odbicia przez bindingi 16 i 17 zestawu klatki; przezroczyste nie. Każdy efekt można wyłączyć dla poziomu jakości. FSR (AMD FidelityFX Super Resolution) nie jest jeszcze częścią pipeline'u: poniżej skali renderowania 1 skaluje TAA.

## Cienie słońca

Przed kamerą każda klatka rysuje kaskady słońca i kafelki atlasu świateł lokalnych (`ShadowPlanner`, `src/Shadows.cpp`), a materiały próbkują je w `me_shadows.slang`. Ustawienia projektu → Rendering → Shadows dokłada do tego (projekt: `docs/design/shadows-gi.md`, opis dla twórców gier: podręcznik „Cienie i oświetlenie globalne”):

| Funkcja | Jak |
|---|---|
| Kaskady dopasowane do głębi (*Fit cascades to the visible depth*, domyślnie) | pass **Depth Range** po obiektach nieprzezroczystych: min / max głębi i histogram 64 przedziałów log-głębi (`shadowfx.slang`), kopiowane dla CPU i czytane, gdy slot klatki wraca (2 klatki później). Planer dzieli kaskady programowaniem dynamicznym tak, żeby suma (promień kaskady / głębia piksela) po pikselach była najmniejsza; promienie sfer są kwantyzowane do kroków 2^(1/4) z histerezą, środki dalej przyciągane do texeli (bez migotania). Bez pomiaru (pierwsze klatki, cięcie kamery): podział jak dotąd. |
| *Cascade updates: Staggered* | kaskada 0 co klatkę, dalsze po kolei; zachowana kaskada trzyma macierz z chwili renderu, a shader bierze następną kaskadę, gdy punkt wypadł poza starą mapę. Mapy cieni są wspólne dla celów renderera: gdy cel się zmienił, rysowane są wszystkie. |
| *Sun direction step* | kierunek słońca dla cieni zmienia się krokami (oświetlenie używa prawdziwego) |
| *Contact shadows* | pass **Contact Shadows** po prepassie (włącza prepass): marsz promienia w stronę słońca po głębi, wynik w wiązaniu 20 zestawu klatki (`meScreenShadow` w `me_lighting.slang`), cień słońca materiałów nieprzezroczystych = min(kaskady, contact) |
| Widoki debug | `SceneRenderer::setShadowDebugView` (edytor: widok sceny → *Draw mode*): kaskady, gęstość texeli, aktualizacje w tej klatce, maska contact shadows |

C#: `GraphicsSettings.ContactShadows`, `CascadeUpdate`, `FitShadowsToDepth`, `SunDirectionStep` (nadpisania gracza), poziom jakości `contactShadowSteps`.

## Oświetlenie pośrednie w przestrzeni ekranu (SSGI)

Moduł `ScreenSpaceGI` (`src/ScreenSpaceGI.*`, `shaders/ssgi.slang`; wspólne zasoby ekranowe w `ScreenEffects`: `shaders/screenpyramid.slang`, `shaders/screenhistory.slang`, `shaders/lib/me_screen.slang`; projekt: `docs/design/ssgi.md`). Włącza go środowisko mapy (efekt **Screen Space GI** w volume'ach), jakość: `QualityLevel::ssgiQuality` (0 wyłączone, 1 Low, 2 Medium, 3 High), gracz: `GraphicsSettings.ScreenSpaceGI`. Wyłączony nie dokłada żadnego passa (wiązania 21–23 trzymają atrapy); włączony wyłącza GTAO.

| Pass | Co robi |
|---|---|
| Depth Prepass | + shadery z alpha clip (`psShadow` ich grafu, sama głębia) |
| Camera Motion, Object Motion | wektory ruchu zaraz po prepassie (TAA używa tych samych) |
| Depth Pyramid | liniowa głębia w widoku, mipy 0–7 (teksel mipa k = głębia piksela teksel · 2^k), dwa wywołania |
| SSGI Trace | ½ albo ¼ rozdzielczości: na piksel 1–2 plasterki, na stronę `steps` próbek w promieniu + 2 dalekie (warstwowo w logarytmie odległości do ½ wysokości ekranu, co klatkę gdzie indziej); maska widoczności 32 sektorów z grubością, a próbka na tej samej powierzchni co poprzednia zasłania też kąty między nimi (ściany i sufity bez szczelin); światło zasłoniętych sektorów z historii koloru poprzedniej klatki (filtrowane, mip wg odległości; dziura w historii sprawdzana głębią mipa 0), niebo (`meIndirectFallback`) w otwartych, niebo × otwartość w kierunkach za brzegiem ekranu; luminancja jako harmoniki L1 + chrominancja L0 (YCoCg) |
| SSGI Temporal | reprojekcja wektorami ruchu (teksel niskiej rozdzielczości trzyma lewy górny piksel swojego bloku), odrzucanie po głębi i normalnej, długość historii per piksel, drugi moment luminancji (wariancja czasowa); historia liczona jako krótsza, gdy odbiega od średniej surowych próbek wokół o więcej niż 3 σ (bez przycinania) |
| SSGI Filter | joint bilateral à-trous 3×3 (odległość od płaszczyzny, normalna, luminancja względem jej szumu: 4 σ z wariancji czasowej albo, przy młodej historii, z próbek filtra), 2 kroki |
| Color History | po opaque i niebie (przed wodą, powietrzem, mgłą, przezroczystymi): źródło światła następnej klatki, z mipami i głębią w alfie |

Materiały czytają wynik przez `meIndirectDiffuse(positionWS, normalWS)` (`me_lighting.slang`): upsampling bilateralny 4 tekseli niskiej rozdzielczości (głębia i normalna) i harmoniki dla normalnej materiału; `meShadeLit` używa tego zamiast `meAmbient × AO`, z przyciemnieniem odbić z widoczności. Węzeł Shader Graph / VFX Graph **Indirect Light** (*Światło pośrednie*). Widoki debug: `SceneRenderer::setShadowDebugView(SsgiLight | SsgiAccumulated | SsgiRaw | SsgiVisibility | SsgiHistory)`.

## Antyaliasing i skala renderowania

Wybierany dla poziomu jakości (Ustawienia projektu → Quality → Anti-aliasing):

- **TAA** (czasowy): w każdej klatce projekcja przesuwa się o ułamek piksela (ciąg Haltona); wektory ruchu pochodzą z głębi (kamera) i z małego przejścia, które rysuje tylko encje poruszone od poprzedniej klatki (`DrawItem::entity`). Resolve miesza klatkę z przeniesioną historią (próbkowanie Catmull-Rom, przycinanie wariancji w YCoCg, ruch z najbliższej głębi, ważenie przeciw migotaniu, opcjonalne wyostrzanie). Przy **skali renderowania** poniżej 1 scena jest rysowana mniejsza, a TAA odtwarza pełną rozdzielczość (temporal upscaling). Wektory ruchu są w grafie jako `MotionVectors` dla features (rozmycie ruchu, własne efekty).
- **SMAA** (morfologiczny, wzorce ortogonalne) i **FXAA**: po tonemappingu, bez historii: bez smużenia, trochę więcej migotania.
- **MSAA 2x / 4x / 8x** (multisampling): obiekty nieprzezroczyste (i prepass głębi + normalnych) są rasteryzowane do wielopróbkowego koloru i głębi: oświetlenie liczy się raz na piksel, pokrycie i głębia na próbkę, więc krawędzie geometrii są gładkie i stabilne od pierwszej klatki, bez historii i smużenia — naturalny wybór dla renderera forward. Potem, przed niebem: **MSAA Far Depth** (najdalsza próbka: tam, gdzie choć jedna próbka widzi niebo) → niebo i chmury rysują się do obrazu *Background* → **MSAA Resolve** uśrednia próbki z wagą 1 / (1 + luminancja) (średnia po tonemappingu: jasny refleks nie zjada krawędzi), próbki, które nic nie widziały, biorą tło, a zapisana głębia to najbliższa próbka. Wszystko dalej (woda, aerial perspective, mgła, przezroczyste, post-processing) działa na jednej próbce na piksel. GTAO i SSR dostają próbkę 0 z prepassu (**MSAA Resolve (prepass)**). Czego MSAA nie wygładza: aliasingu cieniowania (refleksy, tekstury), krawędzi alpha clip i przezroczystych. Liczba próbek jest ograniczana do tego, co obsługuje GPU (największa ≤ żądanej). Jeśli feature w *BeforeOpaque* już narysował coś do celów kamery, ta klatka idzie bez MSAA. Koszt: pamięć (×próbki dla koloru i głębi) i przepustowość; w 1080p 4x zwykle daje na forwardzie więcej jakości na milisekundę niż TAA, 8x rzadko się opłaca.
- **None**.

Renderery, którym nie podano poziomu jakości (miniatury, podglądy), nie używają TAA.

## Poziom Compat

Na starszych kartach (Vulkan 1.1, poziom Compat z [Grafiki](package:me.graphics)) pipeline rysuje te same sceny i materiały, a drogie efekty upraszcza. Limity są w jednym miejscu, `SceneRenderer::tierLimits`, i obowiązują niezależnie od poziomu jakości:

| Funkcja | Compat |
|---|---|
| Kaskady cienia słońca | najwyżej 2 (dopasowanie do głębi, harmonogram i contact shadows działają; contact shadows włączają prepass) |
| Chmury wolumetryczne | jakość najwyżej 1 (niska) |
| Mgła wolumetryczna | kafelki co najmniej 16 px, najwyżej 32 plastry |
| GTAO, SSR | wyłączone |
| Oświetlenie pośrednie (SSGI) | najwyżej Medium |
| Woda | jakość najwyżej 1 (niska) |
| VFX „Position: Mesh” | działa: bufory siatki są podpięte zamiast adresów |
| Reszta (TAA, MSAA, post-processing, DOF, motion blur, teren, Shader Graph, renderer features) | bez zmian |

`SceneRenderer::quality()` i `shadowSettings()` zwracają to, co renderer naprawdę rysuje. Gra sprawdza poziom w C# przez `Graphics.Tier` ([dane renderowania](package:me.rendering)). W edytorze: Preferences → Graphics → **Compat tier preview** (po ponownym uruchomieniu edytor rysuje jak urządzenie Compat).

Rozszerzenia (teren, woda, VFX) i typy renderer features mówią, od jakiego poziomu działają: `ExtensionType::tier` / `FeatureType::tier` (`rhi::Tier::Compat`: wszędzie; `rhi::Tier::Full`: na Compat pomijany, z komunikatem). Wszystkie wbudowane działają na Compat; renderer features z C# też.

## Rozgrzewanie shaderów

Pipeline'y (shader skompilowany przez sterownik dla celów i stanu) powstają przed pierwszym użyciem: przy pierwszym uruchomieniu, pod ekranem ładowania mapy albo w tle, na kilku wątkach, a wynik zostaje na dysku gracza. Ustawienia: Project Settings → Rendering → **Shader Warmup**; C#: `ShaderWarmup`, `Graphics.MissingPipelinePolicy`. Opis, poradnik ekranu przygotowania i dlaczego przycinki zdarzają się na nowym sprzęcie: [Rozgrzewanie shaderów](shader-warmup.md).

## Renderer features

Ustawienia projektu → Rendering → **Renderer Features** to lista dodatkowych passów pipeline'u: dodajesz feature, ustawiasz punkt wstrzyknięcia i pola, zmieniasz kolejność albo go wyłączasz. Dwa są wbudowane:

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
