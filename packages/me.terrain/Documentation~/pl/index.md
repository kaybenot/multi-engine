# Teren

Duże tereny z mapy wysokości: poziom szczegółów bez szwów i „przeskakiwania”, materiał z warstw z regułami proceduralnymi pod ręcznym malowaniem, pędzle rzeźbienia z erozją, niedestrukcyjne **Terrain Volumes** (plateau, rampy, drogi, rzeki, góry...) i kolizja Jolt po stronie serwera i klientów. [Terrain](api:Terrain) to komponent jak każdy inny: Universal Render Pipeline go rysuje, fizyka robi z niego height field, a `Terrain.Sample` w C# odpowiada tak samo na serwerze i u klientów.

Encja → Terrain → Terrain (1 km, 1 m detalu) tworzy teren wraz z plikami w `Assets/Terrains/`:

| Plik | Co zawiera |
|---|---|
| `.terrain` | wysokości (rzeźbione i końcowe, z wolumenami), malowane warstwy, dziury |
| `.terrainmat` | warstwy (tekstury, kolor, tiling) i ich reguły; może go współdzielić kilka terenów |

Narożnik terenu (nie środek) jest w pozycji Transform; obrót i skala są ignorowane, więc tereny układa się obok siebie (Settings → Neighbors robi sąsiada z dopasowaną krawędzią i tym samym materiałem). Zapis sceny zapisuje też tereny.

## Poziom szczegółów

CDLOD: drzewo czwórkowe z min/max wysokości wybiera dla każdego widoku płatki siatki 32 × 32; im dalej, tym większe płatki o tej samej liczbie trójkątów. Wierzchołki płynnie przechodzą (geomorphing) w siatkę następnego poziomu, zanim się on zacznie, więc poziomy łączą się bez pęknięć i nic nie „przeskakuje”. Zasięgi poziomów dostosowują się do rozdzielczości widoku i pola widzenia (na ekranie zawsze ten sam detal); `Detail` > 1 daje pełny detal dalej. Normalne, krzywizna i dziury pochodzą z mapy w pełnej rozdzielczości, więc oświetlenie jest szczegółowe także na odległej, rzadszej geometrii. Kaskady cieni słońca rysują te same płatki.

Gizmos → Terrain View pokazuje: nachylenie (zielone chodliwe < 35°, pomarańczowe < 50°, czerwone za strome dla postaci), poziomy szczegółów, warstwy i siatkę.

## Materiał

Do 16 warstw w stosie. Każda ma tekstury (albedo, normal map, mask map jak w HDRP: R metallic, G occlusion, B wysokość, A smoothness), kolor, tiling w metrach i **regułę**: iloczyn masek wysokości (z poszarpaną granicą - naturalna linia śniegu), nachylenia, krzywizny (grzbiety vs żleby) i szumu. Najwyższa warstwa bierze, co chce jej reguła, następna to, co zostało, a warstwa 0 (grunt) resztę. Malowanie nadpisuje reguły tam, gdzie malowano; pędzel Restore Rules przywraca reguły.

Domyślny materiał (trawa, ziemia na zboczach i w łatach, skała na stromiznach, śnieg powyżej 140 m) wygląda dobrze bez żadnej tekstury. Przy rysowaniu cztery najsilniejsze warstwy są mieszane po wysokościach swoich tekstur (kamienie przebijają się przez piasek), warstwy oznaczone *Triplanar* na urwiskach są rzutowane z boków (bez rozciągania), z daleka miesza się czterokrotnie większa kopia tekstur (bez widocznych powtórzeń), a duże plamy jaśniejszego, ciemniejszego, cieplejszego gruntu łamią monotonię.

## Rzeźbienie i malowanie

Inspektor terenu: **Sculpt** (Raise, Lower, Smooth, Flatten, Set Height, Noise, Terrace, Erosion - hydrauliczna, Thermal - osypywanie, Ramp - przeciągnij od dołu do góry, Stamp - kształt jednym kliknięciem), **Paint** (warstwa, waga docelowa, filtry nachylenia i wysokości), **Holes** (wejścia do jaskiń: bez gruntu i kolizji), **Settings** (rozmiar, rozdzielczość, import / eksport 16-bitowego RAW z World Machine / Gaea, sąsiedzi). Shift odwraca pędzel, Ctrl+klik bierze wysokość docelową z terenu, `[` i `]` zmieniają rozmiar. Maski pędzla: miękka, twarda, kwadrat, szum, skalista, pierścień, smugi, plamki albo dowolna tekstura. Każde pociągnięcie to jeden krok cofania.

## Terrain Volumes

Encja → Terrain → Terrain Volume. Wolumen kształtuje tereny pod sobą **nie niszcząc** tego, co wyrzeźbiono: przesuń go, zmień, usuń - teren wraca. Edytor wypieka wynik do pliku terenu, więc gra nic za wolumeny nie płaci (serwer i klienci czytają te same wysokości, wolumeny nie trafiają do klientów).

| Kształt | Co robi |
|---|---|
| Plateau | płaski szczyt na wysokości Transform, nasypy nie bardziej strome niż `Slope` (pod limitem postaci są chodliwe) |
| Ramp | wznosi się o `Size.y` na długości `Size.z` (w stronę lokalnego +Z), z nasypami jak plateau |
| Road | płaski pas szerokości `Width` po punktach (splajn), nasypy i wykopy pod `Slope`, maluje warstwę drogi |
| River Bed | koryto `Size.y` pod punktami, brzegi pod `Slope` (pod Water → River) |
| Hill, Mountain, Crater, Ridge, Valley | kształty o wysokości / głębokości `Size.y`; góra z grzbietami i żlebami z szumu |
| Terraces, Noise, Smooth | stopnie co `Step` metrów, fraktalne nierówności, wygładzanie |

`Blend` mówi, jak kształt spotyka grunt (Auto: plateau, rampy i drogi kopią i nasypują, rzeki tylko kopią, reszta dodaje), `Priority` - kolejność (droga na plateau: wyższy priorytet), `Paint Layer` - warstwa malowana pod kształtem. Punkty drogi i rzeki przeciąga się w widoku sceny (Ctrl+klik dodaje punkt, Alt+klik usuwa, klik w środek odcinka wstawia); inspektor pokazuje najbardziej strome nachylenie. *Bake Into Terrain* wtapia wolumen w rzeźbę i go usuwa.

## Kod gry

```csharp
// serwer albo klient: grunt pod punktem
if (Terrain.Sample(position, out var ground))
{
    position.Y = ground.Height;
    var surface = Terrain.LayerName(ground.Entity, ground.Layer);  // "Grass", "Rock", ... - dźwięk kroków
    if (ground.Slope > 45) Log.Info("za stromo");
}
float y = Terrain.SampleHeight(new Vector3(100, 0, 40), fallback: 0);
```

Postacie i ciała kolidują z terenem bez żadnego kodu (pakiet Physics, `Collision` w komponencie). Asystent AI w edytorze ma narzędzia `terrain_create`, `terrain_add_volume`, `terrain_sculpt`, `terrain_sample`, `terrain_view` i `terrain_save`.
