# Volume: post-processing, niebo, mgła i chmury

To, jak wygląda obraz kamery - ekspozycja, tonemapping, bloom, korekcja kolorów, efekty obiektywu, niebo, mgła i chmury - pochodzi z **volume'ów**, jak w Volume framework Unity, ale jako zwykłe dane ECS:

- komponent [Volume](api:Volume) na encji: kształt (**Global**, **Box** albo **Sphere**), odległość przejścia, waga, priorytet, maska warstw i **profil**;
- **profil volume'u** (zasób `.volume`, Utwórz → Volume Profile): efekty, które nadpisuje, i ich wartości.

W każdej klatce każda kamera miesza volume'y, które do niej sięgają: najpierw **domyślny profil** projektu (Ustawienia projektu → Quality), potem każdy volume, którego warstwy pasują do `VolumeLayers` kamery, od najniższego priorytetu, każdy ze swoją wagą (volume'y box i sphere wygaszają się na odległości przejścia). Liczby i kolory są interpolowane; przełączniki, tryby i tekstury zmieniają się, gdy tylko volume w ogóle się liczy. Renderer widzi tylko wynik mieszania - zmieszanie kilku volume'ów to mikrosekundy, czas GPU zajmują same efekty (a wyłączony efekt nie dodaje żadnego przejścia).

**Encja → Volume** tworzy volume'y; *Global Volume (sky, fog, auto exposure)* zaczyna nową scenę plenerową z fizycznym niebem, mgłą wysokościową, automatyczną ekspozycją i tonemappingiem ACES.

## Efekty

| Grupa | Efekt | Co robi |
|---|---|---|
| Camera | Exposure | Stałe EV100, **Automatic** (histogram, adaptuje się jak oko, limity i szybkości) albo Physical Camera (przysłona, migawka, ISO). Kompensacja w EV. |
| Camera | Bloom | Poświata wokół jasnych miejsc; próg, rozproszenie, kolor, limit, tekstura brudu na obiektywie. |
| Camera | Vignette, Chromatic Aberration, Lens Distortion, Film Grain | Efekty obiektywu. |
| Color | Tonemapping | None, **Neutral** (Khronos PBR Neutral: zachowuje kolory), **ACES**, **AgX** (base / punchy), Reinhard. |
| Color | Color Adjustments, White Balance, Lift Gamma Gain, Shadows Midtones Highlights, Split Toning | Korekcja kolorów. Wypiekana razem z tonemapperem do tablicy LUT tylko wtedy, gdy wartości się zmienią. |
| Sky | Visual Environment | Które niebo (brak, gradient, cubemapa, fizyczne); światło otoczenia i odbicia z nieba. |
| Sky | Gradient Sky, Cubemap Sky, Physically Based Sky | Rodzaje nieba. |
| Fog | Fog | Mgła wysokościowa, opcjonalnie wolumetryczna (oświetlona słońcem z cieniami i światłami lokalnymi). |
| Clouds | Volumetric Clouds, Cloud Layer | Chmury 3D (ray marching) i tania warstwa 2D. |
| Lens | Depth Of Field, Motion Blur | |
| Lighting | Ambient Occlusion, Screen Space Reflections | |

Najedź na parametr w inspektorze, żeby zobaczyć jego znaczenie i jednostkę. Narzędzie edytora `render_volume_profile` wypisuje je wszystkie dla asystentów AI.

## Jednostki

Światło jest fizyczne, jak w HDRP: słońce ([DirectionalLight](api:DirectionalLight)) i [AmbientLight](api:AmbientLight) w **luksach**, światła punktowe / reflektory / powierzchniowe w **lumenach**, jasność nieba w **nitach**, ekspozycja w **EV100** (słoneczny dzień ~15, pochmurno ~12, wnętrza ~7, noc ~0). Obraz renderowany jest w HDR i *wstępnie naświetlony* (pre-exposure); automatyczna ekspozycja mierzy go na GPU. Sceny zapisane przed jednostkami fizycznymi są przeliczane przy wczytaniu (1 stare słońce = 100000 lx).

Wartości domyślne: słońce 100000 lx, światła punktowe milion lumenów - dość, żeby było je widać przy dziennej ekspozycji. Prawdziwe lampy (żarówka 60 W to ~800 lm) potrzebują ciemniejszej sceny albo automatycznej ekspozycji.

## Volume'y, serwer i pogoda

Volume'y to zwykle encje **ClientOnly** (Encja → Volume dodaje ten znacznik): ma je każdy klient, serwer nie. Volume należący do **serwera** jest za to replikowany do każdego klienta bez względu na odległość - zmień jego `Weight` na serwerze, a każdy gracz zobaczy tę samą burzę, mgłę czy noc. Razem ze słońcem (też replikowanym do wszystkich) to wspólna pora dnia i pogoda w MMO, bez osobnego protokołu:

```csharp
// Scripts/Server/WeatherSystem.cs
public sealed class WeatherSystem : ServerSystem
{
    EntityId _storm;
    float _target;

    public override void OnStart()
    {
        _storm = World.Create();
        World.Add(_storm, new Transform());
        World.Add(_storm, new Volume { Profile = Assets.Storm, Weight = 0, Priority = 10 });
    }

    public void StartStorm() => _target = 1;

    public override void OnTick(float dt)
    {
        ref var v = ref World.Get<Volume>(_storm);
        v.Weight += (_target - v.Weight) * MathF.Min(1, dt / 30f);   // przejście 30 s
    }
}
```

## Strefy, które podążają za graczem

Volume'y box i sphere wybiera pozycja kamery albo encja w `Camera.VolumeTrigger` - w grze TPP ustaw tam lokalnego gracza, żeby jaskinie, wnętrza i strefy pod wodą podążały za postacią, a nie za kamerą za nią.

## Zmiana profili z kodu

[VolumeProfiles](api:VolumeProfiles) zmienia wartości profilu w czasie gry w tym procesie (plik zostaje bez zmian):

```csharp
VolumeProfiles.Set(lowHealth, "colorAdjustments.saturation", -100f * (1 - hp / maxHp));
VolumeProfiles.Set(lowHealth, "vignette.color", new Vector3(0.4f, 0, 0));
VolumeProfiles.Reset(lowHealth);
```

## Poziomy jakości

Ustawienia projektu → **Quality** to lista tego, ile może wydać GPU (domyślnie Low, Medium, High, Ultra): post-processing, jakość bloomu, rozmiar LUT korekcji kolorów, antyaliasing, skala renderowania, rozdzielczość mgły wolumetrycznej, jakość chmur i wody, ambient occlusion, odbicia, głębia ostrości, rozmycie ruchu. Gry oferują je jako opcje grafiki przez [GraphicsSettings.QualityLevel](api:GraphicsSettings). Volume'y mówią, jak coś wygląda; poziomy jakości - ile może to kosztować.
