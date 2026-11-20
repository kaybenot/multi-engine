# Cienie i oświetlenie globalne

Jak silnik rysuje cienie słońca i świateł lokalnych oraz oświetlenie pośrednie (SSGI), jak je ustawić, ile kosztują i jak naprawić typowe problemy. Szczegóły techniczne i pomiary: `docs/design/shadows-gi.md` i `docs/design/shadows-gi-benchmark.md`, `docs/design/ssgi.md` i `docs/design/ssgi-benchmark.md` w repozytorium silnika.

## Cienie słońca

Słońce (pierwsze `DirectionalLight` z `castShadows`) rzuca cień przez **kaskady**: widok kamery do *Shadow distance* jest pocięty na 1–4 wycinki, a każdy ma własną mapę głębi o boku *Cascade resolution*. Bliższe wycinki są mniejsze, więc blisko kamery texel cienia obejmuje mniej świata.

Ustawienia projektu → Rendering → **Shadows**:

| Ustawienie | Co robi | Koszt |
|---|---|---|
| **Fit cascades to the visible depth** (domyślnie włączone) | GPU mierzy, na jakich głębokościach są piksele (zakres i histogram), a kaskady dzielą się tam, gdzie piksele naprawdę są. We wnętrzu z oknem trzy kaskady zostają w pokoju, a czwarta bierze widok za oknem: texel bliskiej kaskady jest kilka razy mniejszy. Na otwartym terenie z dalekim horyzontem tak samo jak bez tego. | jeden mały compute (~0,02 ms) |
| **Cascade updates**: *Every frame* / *Staggered* (domyślnie) | *Staggered*: najbliższa kaskada co klatkę, dalsze po kolei (jedna na klatkę). Każda klatka kosztuje tyle samo (bez skoków), cienie słońca razem średnio o ok. ⅓ kosztu dalszych kaskad mniej. | mniej niż *Every frame* |
| **Sun direction step** | 0: cienie podążają za słońcem co klatkę. Powyżej 0: słońce cieni przesuwa się krokami (stopnie), więc krawędzie stoją w miejscu przy wolnym cyklu dnia i przesuwają się razem przy kroku. | brak |
| **Contact shadows** | krótki promień w stronę słońca po buforze głębi z każdego piksela: małe, ostre cienie tam, gdzie obiekt dotyka podłoża albo gdzie kaskady są za grube. Liczba kroków na poziom jakości (*Quality → Contact shadow steps*: Low 6, Medium 8, High 12, Ultra 16, 0 = wyłączone). Włącza prepass głębi. | ok. 0,1–0,3 ms GPU w 1080p (+ prepass, jeśli nic innego go nie włączało) |

Gracz może zmienić to w grze przez C#: `GraphicsSettings.ContactShadows`, `GraphicsSettings.CascadeUpdate`, `GraphicsSettings.FitShadowsToDepth`, `GraphicsSettings.SunDirectionStep` (null = ustawienie projektu) oraz poziom jakości `GraphicsSettings.QualityLevel`.

```csharp
// menu graficzne gry: tańsze cienie na słabszym komputerze
GraphicsSettings.CascadeUpdate = ShadowCascadeUpdate.Staggered;
GraphicsSettings.ContactShadows = false;
```

### Ruchome słońce (cykl dnia)

- Koszt cieni się nie zmienia: kaskady i tak są rysowane co klatkę (przy *Staggered*: najbliższa co klatkę, dalsze co 2–3 klatki).
- Przy *Staggered* każda kaskada używa kierunku słońca z chwili, gdy była rysowana; przy dobie w 60 s różnica między kaskadami to ułamek stopnia (niewidoczne).
- Przy bardzo wolnym słońcu krawędzie cieni mogą lekko „pełzać” (siatka texeli obraca się razem ze światłem). *Sun direction step* 0,1–0,25° to zatrzymuje.

### Po teleportacji

Pomiar głębi wraca z GPU po dwóch klatkach. Po cięciu kamery (`SceneView.cut`, zmiana mapy, teleport) pierwsze dwie klatki mają kaskady niedopasowane (jak bez tej opcji), potem cienie się wyostrzają. Gdy kamera obraca się i odsłania coś dużo dalej niż dotąd, kaskady rozszerzają się z tym samym opóźnieniem dwóch klatek.

## Światła lokalne

Światła punktowe, reflektory i powierzchniowe z `castShadows` dostają kafelki jednego atlasu (reflektor 1, punktowe i powierzchniowe 6). Kafelek jest rysowany ponownie tylko wtedy, gdy zmieniło się to, co widzi (*Cache static shadows*). **Ruchoma postać w zasięgu lampy rysuje kafelek co klatkę**: w scenie z 200 postaciami i 12 lampami to ~0,5 ms GPU. Jeśli to za dużo: mniej lamp z cieniem (*Max shadowed lights*), mniejszy zasięg lamp albo postacie bez cienia od lamp (`Model` → *Cast shadows*).

## Widoki debug (edytor)

Widok sceny → przycisk **Draw mode** (ikona światła) na pasku:

- **Shadow cascades**: kolor kaskady, z której piksel bierze cień (zielony, niebieski, żółty, czerwony; szary: bez cienia).
- **Shadow texel density**: szachownica, jeden kwadrat na texel cienia. Duże kwadraty blisko kamery = rozmyte cienie: zmniejsz *Shadow distance*, zwiększ *Cascade resolution* albo włącz dopasowanie do głębi.
- **Shadow updates this frame**: kaskady narysowane w tej klatce jasno, zachowane ciemno; na magentowo powierzchnie oświetlone lampą, której kafelek był rysowany w tej klatce (szukaj lamp, które ciągle się przerysowują).
- **Contact shadows**: maska cieni kontaktowych.

Widok gry zawsze rysuje normalnie.

## Typowe problemy

| Objaw | Przyczyna | Co zrobić |
|---|---|---|
| Paski / kropki cienia na oświetlonych powierzchniach (**acne**) | powierzchnia zasłania samą siebie w mapie cieni | zwiększ *Depth bias* (0,5 → 1,5) albo *Normal bias*; na stromych zboczach głównie *Normal bias* |
| Cień „odklejony” od obiektu, szczelina przy podstawie (**peter-panning**) | za duży bias | zmniejsz *Depth bias*; włącz **contact shadows** (domykają cień przy podstawie niezależnie od biasu) |
| Rozmyte, schodkowe cienie blisko kamery | za duży texel bliskiej kaskady | widok **Shadow texel density**; włącz *Fit cascades to the visible depth*, zmniejsz *Shadow distance*, zwiększ rozdzielczość |
| Długie fałszywe cienie za liśćmi, płotami, kratami | contact shadows uważają cienkie obiekty za grube | zmniejsz *Thickness* contact shadows (np. 0,05 m) |
| Cienie kontaktowe rwą się pod grubymi obiektami | grubość za mała | zwiększ *Thickness* |
| Cienie dalekich ruchomych obiektów lekko spóźnione | *Staggered* rysuje dalsze kaskady co 2–3 klatki | *Every frame* albo pogódź się z tym (zwykle niewidoczne) |
| Skok jasności cieni przy granicy kaskad | różna gęstość texeli sąsiednich kaskad | więcej kaskad albo wyższe *Cascade split*; PCSS wygładza różnicę |
| Za ostre cienie przy dużym słońcu PCSS | limit promienia filtra w texelach (96) | mniejszy *Sun size* albo mniejsza rozdzielczość kaskad |

## Oświetlenie pośrednie (SSGI)

Bez SSGI rozproszone światło otoczenia przychodzi z nieba (albo z `AmbientLight`) jednakowo wszędzie, przyciemnione tylko przez okluzję otoczenia (GTAO): wnętrze pokoju świeci na niebiesko jak podwórko, a czerwona ściana nie barwi podłogi. **SSGI** (screen-space global illumination) liczy w każdej klatce światło odbite od tego, co **widać na ekranie**: plama słońca na podłodze rozjaśnia ściany, czerwona ściana barwi podłogę, wnętrze jest ciemniejsze niż podwórko, świecący materiał oświetla otoczenie. Bez wypiekania — działa z ruchomym słońcem, lampami i zmianami sceny.

**Jak włączyć:** środowisko mapy (Volume, profil środowiska) → **Screen Space GI → Enabled**. Jakość na poziom jakości: *Ustawienia projektu → Quality → Screen space GI* (Off / Low / Medium / High). Gracz może to zmienić w czasie gry: `GraphicsSettings.ScreenSpaceGI = ScreenSpaceGIQuality.Medium` (null = poziom jakości). Gdy SSGI działa, **zastępuje Ambient Occlusion** (GTAO się nie wykonuje — okluzja pochodzi z SSGI).

| Ustawienie (efekt Screen Space GI) | Co robi |
|---|---|
| Intensity | mnoży całe światło pośrednie |
| Radius (m) | jak daleko piksel szuka dokładnie (cienkie obiekty, kąty, zagłębienia); dalej — kilka próbek do brzegu ekranu, które zasłaniają jak horyzont. Większy: dalsze odbicia, więcej szumu |
| Thickness (m) | zakładana grubość obiektów w promieniu: za cieńszymi (słupy, pnie, postacie) światło przechodzi |
| Bounce | 0..1: światło z ekranu (i każde kolejne odbicie, bo historia klatki zawiera już SSGI). 1 = fizycznie; mniej, gdy jasne zamknięte pomieszczenia są za jasne |
| Sky Intensity | niebo / `AmbientLight` w kierunkach, w których na ekranie nic nie ma |

**Jak działa (w skrócie):** w ½ albo ¼ rozdzielczości, dla każdego piksela 1–2 kierunki na ekranie; wzdłuż każdego kilka próbek głębi. Każda próbka zasłania część półsfery nad pikselem (maska 32 sektorów ze stałą grubością) i oddaje jej światło z poprzedniej klatki. Kierunki, których nic nie zasłoniło, dostają niebo; kierunki, których ekran nie może pokazać (wychodzą z kadru — np. sufit nad kamerą), dostają niebo w takiej części, w jakiej otwarte są kierunki widoczne. Wynik jest uśredniany w czasie (z odrzucaniem historii przy ruchu i odsłonięciach), filtrowany przestrzennie i zapisany jako harmoniki sferyczne, które materiał liczy dla swojej normalnej — także z normal mapą.

**Kto korzysta:** materiały Shader Graph z oświetleniem, domyślny materiał, teren i obiekty z alpha clip — bez zmian w projektach. **Nie korzystają** (zostają przy niebie / `AmbientLight`): przezroczyste, powierzchnia wody, cząsteczki, mgła, chmury. Węzeł Shader Graph / VFX Graph **Indirect Light** (*Światło pośrednie*) daje to światło do własnego oświetlenia (w przezroczystych: niebo).

**Koszt** (RTX 3070, 1920×1080; pomiary w `docs/design/ssgi-benchmark.md`): Low +0,1–0,3 ms, Medium +0,45–0,7 ms, High +0,6–1,1 ms GPU na klatkę (netto — razem z tym, że GTAO się nie wykonuje); CPU +0,02–0,05 ms. Pamięć ok. 75 MB na widok przy High (piramida głębi, historia koloru z mipami, historia SSGI). W lesie z liśćmi z alpha clip dochodzi ~0,2 ms (liście trafiają do prepassu).

**Ograniczenia (z definicji ekranowe) i jak z nimi żyć:**

- SSGI zna tylko to, co na ekranie (i w poprzedniej klatce). Światło od czegoś poza kadrem (słoneczna ściana za kamerą) nie dociera; obrócenie kamery w jej stronę dodaje je w ciągu kilku klatek. Kierunki poza kadrem dostają światło nieba w takiej części, w jakiej otwarte są kierunki widoczne — w zamkniętym pomieszczeniu jest to ciemno, na otwartej przestrzeni niebo.
- Jaskinia: ciemno w głębi, o ile jej ściany są na ekranie. Gdy kamera patrzy na sam wylot z ciemnego wnętrza, część światła nieba wraca (ekran pokazuje głównie jasny wylot).
- Pierwsza klatka po cięciu kamery / zmianie mapy wygląda jak bez SSGI; wynik dochodzi w ciągu ~30 klatek. Gdy zmienia się światło (lampa, okno, coś przechodzi obok), odbite światło nadąża w ciągu około pół sekundy: idzie przez obraz poprzedniej klatki.
- Mały, bardzo jasny świecący obiekt w ciemnym pomieszczeniu daje wokół siebie więcej szumu (mało próbek go trafia) — do oświetlenia otoczenia użyj światła punktowego, emisja zostaje dla wyglądu.
- Ruchomy obiekt odbija światło ze swoją pozycją z poprzedniej klatki; przy szybkich obrotach kamery nowo odsłonięte miejsca przez kilka klatek mają mniej odbitego światła.

**Typowe problemy:**

| Objaw | Co zrobić |
|---|---|
| Zamknięte jasne pomieszczenie za jasne | *Bounce* poniżej 1 (np. 0,7) |
| Plamy / szum na ścianach | wyższa jakość (High: dwa kierunki, dwa kroki filtra), mniejszy *Radius* |
| Za ciemno za cienkimi słupami / postaciami | mniejsza *Thickness* |
| Światło „przecieka” za grube ściany | większa *Thickness* |
| Za ciemno we wnętrzu | *Intensity* > 1, lampy (światła lokalne działają niezależnie od SSGI) |

Widoki debug (Scene view → tryb rysowania): *Screen-space GI: indirect light* (samo światło pośrednie), *accumulated, unfiltered*, *raw trace*, *visibility (AO)*, *history length* (czerwone: świeżo odsłonięte).

## Odbicia otoczenia

Każda powierzchnia odbija otoczenie: niemetale słabo patrząc na wprost (ok. 4%) i coraz mocniej pod ostrym kątem, metale w kolorze metalu. Gładkość decyduje o tym, jak ostre jest odbicie. Silnik składa je z warstw:

1. **Screen Space Reflections** (środowisko mapy → *Screen Space Reflections*): to, co widać na ekranie — ostro na gładkich powierzchniach, coraz bardziej rozmyte na chropowatych (od *Min Smoothness*, domyślnie 0,2). Nie pokazuje tego, czego nie ma w kadrze (np. rzeczy za kamerą).
2. **Otoczenie z SSGI** (gdy *Screen Space GI* jest włączone): tam, gdzie otoczenie jest zamknięte (pokój), odbicie ma światło i kolor tego otoczenia z kierunku odbicia (rozmyte, bez szczegółów), a nie niebo.
3. **Niebo** (cubemapa nieba, rozmyta według chropowatości): tam, gdzie otoczenie jest otwarte, i bez SSGI.

Sond odbić (reflection probes) na razie nie ma: przy wyłączonym SSGI wnętrza odbijają niebo, a z SSGI — rozmyte światło pokoju.

## Poziomy grafiki

| Funkcja | Full | Compat (Vulkan 1.1+) | WebGPU |
|---|---|---|---|
| Kaskady dopasowane do głębi, harmonogram, krok słońca | tak | tak (najwyżej 2 kaskady) | tak (najwyżej 2 kaskady) |
| Contact shadows | tak | tak (włączają prepass, którego Compat inaczej nie ma) | tak |
| PCSS, atlas świateł lokalnych | tak | tak | tak |
| Oświetlenie pośrednie (SSGI) | tak (Low / Medium / High) | najwyżej Medium | najwyżej Medium |
