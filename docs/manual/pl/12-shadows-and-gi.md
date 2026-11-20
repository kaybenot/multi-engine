# Cienie i oświetlenie globalne

Jak silnik rysuje cienie słońca i świateł lokalnych, jak je ustawić, ile kosztują i jak naprawić typowe problemy. Szczegóły techniczne i pomiary: `docs/design/shadows-gi.md` i `docs/design/shadows-gi-benchmark.md` w repozytorium silnika.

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


## Oświetlenie globalne (GI)

Bez GI światło otoczenia przychodzi z nieba (albo z `AmbientLight`) jednakowo wszędzie: wnętrze pokoju świeci na niebiesko jak podwórko, a czerwona ściana nie barwi podłogi. Z GI światło odbite liczy się z **sond** wokół kamery, w każdej klatce, bez wypiekania, więc działa z ruchomym słońcem, lampami i zmianami sceny.

**Jak włączyć:** środowisko mapy (Volume, profil środowiska) → **Global Illumination → Enabled**. *Intensity* mnoży światło odbite, *Sky Occlusion* mówi, jak bardzo przyciemnia niebo w odbiciach tam, gdzie sondy widzą mało nieba (wnętrza). Jakość na poziom jakości: *Quality → Global illumination* (0 wyłączone, 1 niska, 2 średnia, 3 wysoka).

**Jak działa:**

1. Wokół kamery są 2–4 siatki sond (16 × 12 × 16 każda, odstęp 1 / 3 / 9 / 27 m — zasięg ok. 430 m; na niskiej jakości 1,5 / 4,5 m). Przesuwają się z kamerą skokowo, całymi komórkami; nowe sondy na brzegu wchodzą stopniowo (przez pierwsze aktualizacje światło bierze sąsiednia, grubsza siatka), więc przy ruchu nic nie przeskakuje.
2. Scena jest zamieniana na woksele (kolor + zajętość) w takich samych warstwach wokół kamery — z trójkątów siatek (kolory wierzchołków × kolor modelu) i map wysokości terenu, jedna warstwa na klatkę po kolei — i na pole odległości do najbliższej przeszkody.
3. W każdej klatce kilkaset sond wysyła promienie (32 / 32 / 64 na sondę) przez pole odległości. Trafienie: kolor powierzchni × (słońce z cieniem + światło sond w tym miejscu, czyli kolejne odbicia z czasem). Chybienie: niebo.
4. Sonda pamięta światło z każdego kierunku i to, jak daleko widzi; materiał w danym punkcie miesza 8 najbliższych sond z wagami (kierunek normalnej, widoczność — dzięki niej światło nie przechodzi przez ściany). Sonda w ścianie przesuwa się na wolne miejsce albo się wyłącza.
5. GTAO dalej przyciemnia zagłębienia, SSR dalej odbija to, co na ekranie.

Działa z każdym materiałem (Shader Graph, teren, woda, efekty z oświetleniem) bez zmian w projektach.

**Koszt** (RTX 3070, 1080p, wysoka jakość): 0,5–1,2 ms GPU na klatkę razem z wokselizacją i aktualizacją sond (pomiary: `docs/design/shadows-gi-benchmark.md`); pamięć ok. 30 MB. Średnia i niska jakość: mniej warstw, promieni i sond na klatkę. Duże, gęste siatki na dalszych warstwach są zastępowane pudełkiem z ich granic.

**Ograniczenia:**

- Postacie ze skinningiem nie odbijają światła (ich kształt zmienia się co klatkę), ale je odbierają.
- Kolor odbity pochodzi z kolorów wierzchołków i koloru modelu, nie z tekstur materiału; emisja nie świeci w GI.
- Światła punktowe, reflektory i powierzchniowe nie wchodzą do GI (tylko słońce i niebo).
- Obiekty cieńsze niż pół woksela najbliższej warstwy (12 cm przy wysokiej jakości) mogą przepuszczać światło sond; ściany budynków rób grubsze.
- Ruchomy obiekt pojawia się w GI po kilku klatkach (warstwy są przebudowywane po kolei); po zmianie mapy GI dochodzi w ciągu ~0,2 s.

**Typowe problemy:**

| Objaw | Co zrobić |
|---|---|
| Światło przecieka do zamkniętego pokoju | grubsze ściany (≥ 0,3 m), sprawdź, czy ściana jest jedną bryłą bez szczelin |
| Plamy / „bąble” światła na ścianach | wyższa jakość GI (więcej promieni); materiał bardzo jasny przy bardzo ciemnym otoczeniu daje więcej szumu |
| Za ciemno we wnętrzu | *Intensity* powyżej 1, dodatkowe lampy (lampy nie wchodzą do GI), jaśniejsze ściany |
| Za jasne odbicia nieba w pomieszczeniu | *Sky Occlusion* = 1 |
| Odbicie koloru „spóźnia się” przy szybkim cyklu dnia | GI dogania zmiany w ~0,3–1 s; przy bardzo szybkim słońcu to widać — to koszt braku wypiekania |

| Poziom grafiki | GI |
|---|---|
| Full | jak w ustawieniach jakości |
| Compat (Vulkan 1.1+) | najwyżej niska jakość (2 warstwy sond co 1,5 m, 32 promienie, 256 sond na klatkę) |
| WebGPU | jak Compat |

## Poziomy grafiki

| Funkcja | Full | Compat (Vulkan 1.1+) | WebGPU |
|---|---|---|---|
| Kaskady dopasowane do głębi, harmonogram, krok słońca | tak | tak (najwyżej 2 kaskady) | tak (najwyżej 2 kaskady) |
| Contact shadows | tak | tak (włączają prepass, którego Compat inaczej nie ma) | tak |
| PCSS, atlas świateł lokalnych | tak | tak | tak |
