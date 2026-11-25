# Ostre cienie słońca (i wycofane GI na sondach)

Status: **etap 1 zrobiony, etap 2 wycofany** (etap 0: rozpoznanie, punkt odniesienia, projekt; etap 1: ostrzejsze cienie słońca, §3 i §3.6; etap 2: GI na sondach — zrobione, po teście użytkownika usunięte, §4 i §9). Oświetlenie pośrednie: [ssgi.md](ssgi.md). Dotyczy: `me.render.universal` (planer cieni, renderer, biblioteka shaderów), `me.rendering` (ustawienia), `me.graphics` (RHI: opcjonalne ray query), edytora (widoki debug). Pomiary: [shadows-gi-benchmark.md](shadows-gi-benchmark.md).

Silnik ma działać w wielu scenariuszach naraz: ruchome słońce (cykl dnia, także szybki), statyczne słońce, setki ruchomych postaci (MMO), otwarty teren, wnętrza, gęsta roślinność. Każdy cache opisany niżej ma więc zapisane zachowanie przy obracającym się słońcu i przy ruchomych obiektach.

## 1. Stan obecny (sprawdzony w kodzie)

| Obszar | Co jest | Gdzie |
|---|---|---|
| Ścieżka renderowania | clustered forward; prepass głębi + normalnych **tylko gdy GTAO albo SSR** go potrzebują; MSAA (prepass wielopróbkowy, do efektów próbka 0: `ScreenEffects::recordMsaaPrepassResolve`); TAA z jitterem i wektorami ruchu | `SceneRenderer::renderView`, `ScreenEffects.*`, `PostProcess.*` |
| Kaskady słońca | 1–4 warstwy `Texture2DArray`; każda kaskada to sfera opisana na wycinku widoku `[split_i, split_i+1]` z podziałem mieszanym (równy / logarytmiczny, `cascadeSplit`), promień zaokrąglony w górę do 1/16 m, środek przyciągany do texeli w przestrzeni światła; depth clamp (pancaking). **Wszystkie kaskady czyszczone i rysowane co klatkę**, zakres podziału zawsze `[near, min(far, distance)]` | `Shadows.cpp` (`planCascades`), `SceneRenderer::planShadows / recordShadows` |
| Wybór kaskady w shaderze | pierwsza kaskada, której `splitFar` ≥ głębia widoku punktu; brak przejścia między kaskadami; zanik na końcu `distance` | `me_shadows.slang` (`meCascadeIndex`, `meMainLightShadow`) |
| Światła lokalne | jeden atlas, kafelki z alokatora buddy (rozmiar od pokrycia ekranu), cache kafelka po haszu casterów. **Caster ze skinningiem albo z przesunięciem wierzchołków dopisuje do hasza numer klatki: każdy kafelek, w którego zasięgu stoi postać, jest rysowany co klatkę w całości** (także statyczne castery) | `Shadows.cpp` (`planLocal`, `resolveCache`), `SceneRenderer::planShadows` |
| Filtrowanie | PCF 1 / 4 / 9 / 16 próbek (Castaño), PCSS dla słońca (16 + 16 próbek Poissona, obrót szumem IGN), bias w texelach mapy (depth bias przy rysowaniu, normal bias przy odczycie, receiver-plane przy szerokich filtrach) | `me_shadows.slang` |
| Mapy cieni a cele | **jedne mapy cieni na renderer**, wspólne dla wszystkich celów (`Target`): w edytorze widok sceny i widok gry rysują po kolei do tych samych kaskad | `SceneRenderer::ShadowMaps` |
| Compat | maks. 2 kaskady; GTAO / SSR wyłączone, więc bez prepassu | `SceneRenderer::tierLimits` |
| Ambient | niebo (harmoniki L2 z cubemapy nieba, `ambientFromSky`) albo gradient `AmbientLight`; odbicia: cubemapa nieba (+ chmury), SSR; GTAO tłumi ambient (i opcjonalnie światło bezpośrednie). **Wnętrza dostają pełne światło nieba** (zob. obraz sceny `interior` w benchmarku: podłoga zamkniętego pokoju świeci na niebiesko) | `me_lighting.slang` (`meAmbient`, `meReflection`, `meShadeLit`) |
| Wiązania zestawu 0 | 0–19 zajęte (dane klatki, materiał, światła, klastry, cienie, niebo, mgła, chmury, AO, SSR, światła cząstek); `FrameData` 1296 B, `MEFrame` w `me_core.slang` | `SceneRenderer.cpp`, `me_core.slang` |
| Rendering względem kamery | pozycje w GPU = świat − `renderOrigin` (kroki 1000 m w XZ) | `SceneRenderer::render` |
| Odczyt GPU → CPU | wzorzec: bufor `Readback` per ramka w locie, czytany, gdy ramka wraca (ekspozycja) | `PostProcess.cpp` („Exposure Readback”) |
| Rozszerzenia | `RendererExtension` (teren, woda, VFX): `prepare`, `record`, `drawPrepass`, `drawOpaque`, `drawShadows` (tylko kaskady), `recordAfterSky`; brak punktu, przez który rozszerzenie mogłoby dać coś do zestawu 0 albo do GI | `RendererExtension.h` |

Pomiar punktu odniesienia (etap 0) potwierdził dwa wąskie gardła istotne dla tego zadania:

- **crowd** (200 postaci ze skinningiem, 12 lamp z cieniami): 44 z 52 kafelków atlasu rysowane co klatkę (8 zostaje w cache), ok. 1200 draw calli cieni na klatkę (0,6 ms GPU passa cieni, z czego postacie ~0,47 ms). Każda postać to osobny draw (elementy ze skinningiem nie łączą się w instancje) w każdej ścianie kostki każdej lampy w zasięgu.
- **forest**: wszystkie 4 kaskady co klatkę, ~4 mln trójkątów cieni na klatkę (1,5 ms GPU); kaskada 0 to ~60% kosztu cieni.
- **interior**: przez okno widać teren do ~150 m, więc dopasowanie samym zakresem min / max głębi nic nie daje (sprawdzone w etapie 1: obraz wręcz gorszy przez kwantyzację promienia) — potrzebny jest rozkład pikseli (histogram, §3.1).

## 2. Plan etapów

| Etap | Zakres | Zmiana zachowania przy domyślnych ustawieniach |
|---|---|---|
| 0 | ten dokument, sceny `interior` / `forest` / `crowd` i warianty z ruchomym słońcem w `render_bench`, punkt odniesienia | brak |
| 1 | kaskady dopasowane do widocznej głębi, harmonogram kaskad, krok kierunku słońca, contact shadows, (atlas: statyczne + dynamiczne, jeśli pomiar pokaże zysk), widoki debug | dopasowanie do głębi: włączone (ostrzejsze cienie, ten sam koszt); reszta wyłączona domyślnie albo zależna od poziomu jakości |
| 2 | GI na sondach z programowym śledzeniem w polu odległości — **zrobione i wycofane** (§4); oświetlenie pośrednie: SSGI ([ssgi.md](ssgi.md)) | brak (kod usunięty) |
| 3 | ray query (Full + karta RT): cienie słońca RT | wyłączone; ustawienie gracza |
| 4 | pełne pomiary, testy obrazem wszystkich kombinacji, dokumentacja, showcase | brak |
| 5 | tylko zapis: virtual shadow maps jako przyszła opcja | brak |

## 3. Etap 1 — ostrzejsze cienie słońca

### 3.1. Kaskady dopasowane do widocznej głębi

**Pomiar zakresu.** Pass compute „Depth Range” po ostatecznej głębi kamery (po passie opaque; przy MSAA po `recordMsaaResolve`, który zostawia w `build_.depth` najbliższą próbkę) redukuje głębię do `min/max` z pominięciem tła (głębia 1). Grupa 16×16 wątków, każdy wątek czyta 2×2 piksele, redukcja w pamięci grupy, potem `atomicMin / atomicMax` na buforze dwóch `uint` (dodatnie floaty porównują się jak `uint`). Bufor jest czyszczony w tym samym passie (`fillBuffer`) i kopiowany do bufora `Readback` slotu klatki (wzorzec ekspozycji). Działa na każdym poziomie (zwykły compute + atomiki na buforze; WebGPU: `Atomic<uint>`). Głębia liniowa liczona na CPU z macierzy rzutu klatki, z której pochodzi wynik (zapamiętanej przy slocie).

- Bez prepassu: pass idzie po opaque, czyli wynik dotyczy tej klatki, a planer go użyje za `kFramesInFlight` klatek. Z prepassem mógłby iść wcześniej, ale i tak cienie tej klatki są już zaplanowane (planowanie jest na CPU przed nagraniem), więc kolejność nic nie zmienia.
- Odczyt: gdy slot ramki wraca (płot już czekał), bez czekania na GPU. Opóźnienie 2 klatki (2 ramki w locie).
- Per cel (`Target`): każdy widok ma własny zakres.

**Użycie w planerze.** `planCascades` dostaje `DepthRange{near, far, valid}`. Zakres `[n', f']`:

1. `n' = max(near, min·(1 − m))`, `f' = min(distance, max·(1 + m) + d)`, margines `m = 0,15` i stała `d = 2 m` (ruch kamery przez 2 klatki opóźnienia).
2. Wygładzanie z histerezą: rozszerzenie zakresu natychmiast (nic nie może wypaść z cieni), zawężenie wykładniczo (połowa różnicy na ~0,25 s), więc granice kaskad nie skaczą przy każdym ruchu myszy.
3. Gdy wyniku brak (pierwsze klatki, `cut`, zmiana rozmiaru celu, readback nieważny): dzisiejszy podział `[near, min(far, distance)]`.
4. Podział na kaskady (mieszany równy / logarytmiczny) liczony w `[n', f']`. Zanik cieni zostaje na `distance` (to ustawienie projektu), ale ostatnia kaskada kończy się na `f'`, więc gdy cała scena jest bliżej niż `distance`, rozdzielczość idzie tam, gdzie są piksele.

**Pogodzenie ze stabilizacją.** Dziś stabilność krawędzi daje to, że promień sfery kaskady jest stały (zależy tylko od podziału i kąta widzenia), a środek przyciągany do texeli. Przy zmiennym `[n', f']` promień zmieniałby się co klatkę i texel „pływałby” (migotanie krawędzi). Dlatego:

- promień kaskady jest **kwantyzowany w górę do kroków geometrycznych** `r_q = 2^(k/4)` (kroki ~19%); krok w dół dopiero, gdy potrzebny promień spadnie poniżej `0,8 · r_q(k−1)` (histereza, brak oscylacji na granicy kroku),
- przyciąganie środka do texeli zostaje bez zmian (dla skwantyzowanego promienia),
- zmiana kroku to jednorazowa zmiana gęstości texeli (krawędź cienia „przeskakuje” o ułamek texela w jednej klatce, nie migocze); przy obrocie kamery promień się nie zmienia, przy ruchu tylko wtedy, gdy zmienia się widoczna głębia o kilkanaście procent.

Zysk zależy od sceny: we wnętrzu i w gęstym lesie (`max` ≪ `distance`) gęstość texeli w bliskiej kaskadzie rośnie kilkukrotnie; na otwartym terenie z horyzontem `max` ≥ `distance`, więc zostaje dzisiejszy podział (bez straty). Koszt: jeden pass compute (~0,02 ms przy 1080p) i kopia 8 B.

### 3.2. Harmonogram aktualizacji kaskad

Ustawienie `ShadowSettings::cascadeUpdate`: `EveryFrame` albo `Staggered` (**domyślne od etapu 1**: razem z dopasowaniem do głębi daje ostrzejsze cienie taniej niż przedtem, zob. benchmark).

- `Staggered`: kaskada 0 co klatkę; kaskady 1..N−1 po kolei, **najwyżej jedna dalsza kaskada na klatkę** (round robin; przy 4 kaskadach każda dalsza co 3 klatki, przy 2 kaskadach druga co 2). Koszt klatki jest stały (bez skoków), a średni koszt cieni słońca spada do `c0 + średnia(c1..cN−1)`.
- Kaskada nierysowana w tej klatce zostaje w mapie razem z **macierzą z chwili renderu** (`ShadowPlanner` trzyma ją per kaskada) i shader używa tej macierzy. Wynik jest spójny przy ruchu kamery i słońca: kaskada pokazuje świat z chwili rysowania, a ruch kamery tylko przesuwa, które piksele do niej trafiają.
- Bo kamera się przesunęła, punkt z wycinka `i` może wypaść poza obszar starej mapy `i`. Shader sprawdza więc, czy uv punktu mieści się w mapie (z marginesem filtra); jeśli nie, bierze następną kaskadę (dziś tylko po głębi). Ostatnia kaskada poza zasięgiem = brak cienia (jak dziś za `distance`).
- Przesunięcie `renderOrigin` (kroki 1000 m), `cut` albo skok słońca o więcej niż 2° od narysowania kaskady (skrypt ustawił porę dnia; cykl dnia przesuwa słońce między rysowaniami kaskady dużo mniej): wszystkie kaskady w tej klatce.
- **Mapy cieni są wspólne dla celów** (§1). Harmonogram działa tylko, gdy kolejne `render()` rysują ten sam cel; gdy cel się zmienił od ostatniego rysowania kaskad (widok sceny + widok gry w edytorze), wszystkie kaskady są rysowane (jak dziś). Własne kaskady per cel to otwarta sprawa (§9).
- Ruchome obiekty w dalszych kaskadach (postacie 40 m dalej) mają cień opóźniony o 1–2 klatki. Przy 60 FPS to do ~5 cm przy biegu; dalsze kaskady mają texele 10–50 cm, więc tego nie widać. Dlatego ustawienie dotyczy tylko kaskad ≥ 1.

**Ruchome słońce.** Ustawienie `ShadowSettings::sunDirectionStep` (stopnie, 0 = co klatkę, domyślnie 0): kierunek słońca dla cieni zmienia się dopiero, gdy prawdziwe słońce oddali się od niego o krok. Między krokami siatka texeli w przestrzeni światła stoi w miejscu (zero migotania przy obrocie światła, które dziś przy wolnym cyklu dnia daje lekkie „pełzanie” krawędzi), a przy kroku wszystkie cienie przesuwają się o kąt kroku naraz. Oświetlenie (N·L) używa zawsze prawdziwego kierunku. Przy `Staggered` każda kaskada ma swój kierunek z chwili renderu; na granicy kaskad różnica kierunków to najwyżej (liczba klatek opóźnienia × prędkość kątowa słońca): przy dobie w 60 s i kaskadzie co 3 klatki 0,3°, czyli przesunięcie krawędzi o 5 mm na każdy metr wysokości castera. Płynne przejście między starym i nowym kierunkiem wymagałoby drugiego zestawu map (podwójna pamięć i koszt), więc go nie ma; kroki ≤ 0,5° są w praktyce niewidoczne.

Zachowanie przy szybkim cyklu dnia mierzy benchmark (sceny `*_sun`: pełny obrót słońca w 60 s).

**Poprawka (ruchome postacie a kaskady rysowane rzadziej):** przy aktualizacji naprzemiennej kaskada dalsza niż pierwsza pokazuje świat sprzed 1–2 klatek. Postać w takiej kaskadzie (z kamerą z trzeciej osoby i podziałem według głębi na ekranie to częste) była w mapie cieni tam, gdzie była wcześniej; biegnąc tyłem do słońca, miała na plecach czarny cień od własnego wcześniejszego ciała. Teraz `planShadows` przerysowuje w tej klatce każdą zachowaną kaskadę, w której jest ruchomy rzucający cień (siatka ze skinningiem albo encja, której transform się zmienił) zajmujący co najmniej ~5% wysokości ekranu — z macierzą, z którą kaskada była narysowana (`ShadowPlanner::redrawCascade`). Dalekie, małe ruchome obiekty zostają przy rzadszym rysowaniu (ich opóźnienie to piksel czy dwa). Koszt: przy postaci gracza w kaskadzie 1 ta kaskada jest rysowana co klatkę.

### 3.3. Contact shadows (cienie ekranowe słońca)

Krótki marsz promienia po buforze głębi w kierunku słońca, w compute, w pełnej rozdzielczości (połowa rozdzielczości dawała w próbach schodkowe krawędzie przy MSAA i cienkich obiektach, a pełna mieści się w budżecie: wybór potwierdzony pomiarem w etapie 1).

- Wejście: głębia kamery z prepassu (przy MSAA: próbka 0). **Contact shadows wymagają prepassu**: gdy są włączone, prepass działa także bez GTAO / SSR (także na Compat, gdzie dziś go nie ma) — jego koszt jest w koszcie funkcji.
- Marsz: `steps` kroków (domyślnie 12) na długości `length` (domyślnie 0,4 m) w przestrzeni widoku, rzut każdego kroku na ekran, porównanie głębi promienia z głębią bufora. Trafienie, gdy promień jest za powierzchnią o mniej niż `thickness`. Start przesunięty o szum IGN (z TAA zmieniany co klatkę i uśredniany w czasie; bez TAA stały wzór 4×4).
- **Heurystyka grubości** (roślinność, cienkie obiekty): bufor głębi nie wie, jak grube są obiekty, więc kartka liścia 2 cm wyglądałaby jak nieskończenie gruba ściana i rzucałaby długi fałszywy cień. Grubość obiektu zakładamy jako `thickness · (1 + głębia_widoku / 20 m)` (dalej texel ekranu obejmuje więcej świata), domyślnie `thickness = 0,15 m`; trafienie za głębiej niż ta grubość jest ignorowane. Do tego cień contact zanika liniowo z długością promienia na ekranie (ostatnie 25% kroków), więc nawet źle oceniony cienki obiekt daje krótki, miękki cień, nie pas.
- Zasięg: tylko piksele bliżej niż `distance` (domyślnie 30 m, zanik na ostatnich 20%), tylko gdy N·L > 0.
- Wynik: tekstura R8 (format `RGBA8Unorm` — WebGPU nie ma zapisu `r8unorm` w storage) w zestawie 0, wiązanie 20 („screen shadows”); `meShadeLit` mnoży cień słońca przez `min(cień kaskad, contact)`. Tylko materiały nieprzezroczyste (jak AO). Mgła wolumetryczna i woda go nie używają.
- Światła lokalne: nie w tym etapie (pomiar w etapie 1 zdecyduje; zapis w otwartych sprawach).
- Poziomy: Full / Compat / WebGPU — ten sam shader (zwykły compute); poziom jakości ustala liczbę kroków (Low 6, Medium 8, High 12, Ultra 16).

**Poprawka (po teście z postacią i skrzyniami):** dwa błędy w `csContactShadows`. (1) Wypukła, animowana powierzchnia oświetlona pod ostrym kątem (plecy postaci odwróconej od słońca) zacieniała sama siebie: promień w stronę słońca wypadał „za” jej własnymi sąsiednimi pikselami, bliższymi kamery — migający cień zmieniający się z animacją. Teraz pass czyta normalne prepassu: promień startuje odsunięty wzdłuż normalnej (`0,005 + 0,002 · głębia` m), powierzchnia odwrócona od słońca nie jest liczona (N·L i kaskady), a zasłonić promień może tylko punkt bufora głębi **nad płaszczyzną styczną** powierzchni (promień w stronę słońca wychodzi z niej w górę; nic pod nią nie stoi mu na drodze). (2) Trafienie wymagało, żeby sam krok (z losowym przesunięciem) wylądował w pasie grubości za obiektem: sąsiednie piksele trafiały i chybiały, ziarniste i „ścięte” cienie u podstaw obiektów, zmieniające się z kamerą. Teraz trafienie to przejście promienia z przodu na tył bufora głębi, dopracowane bisekcją (4 kroki) i przyjęte, gdy w tym miejscu promień jest za powierzchnią najwyżej o grubość. Bez normalnych (powierzchnie z alpha clip) zostaje dawne zachowanie bez testu płaszczyzny.

### 3.4. Światła lokalne a ruchome postacie

Pomiar etapu 0 (scena `crowd`): ruchome castery unieważniają całe kafelki. Rozwiązanie, jeśli pomiar pokaże zysk: kafelek z ruchomymi casterami trzyma w drugim atlasie („statycznym”) głębię samych statycznych casterów (przerysowaną tylko, gdy zmieni się ich hasz), a co klatkę kopiuje ją do atlasu głównego pełnoekranowym trójkątem zapisującym głębię (kopia regionu głębi `copyTexture` nie działa w WebGPU dla części zasobu głębi) i dorysowuje tylko ruchome castery. Koszt: druga tekstura atlasu (przy 4096² D32: +64 MB) i jeden trójkąt na kafelek. Zysk: rysowanie statycznych casterów w kafelkach z postaciami. W scenie `crowd` statyczne castery w zasięgu lamp to głównie podłoże i ściany budynków (mało trójkątów), a koszt CPU idzie w setki draw calli postaci (każda postać osobno w każdej ścianie kostki), więc zysk może być mały — decyzja w etapie 1 na podstawie pomiaru (wariant `crowd` z wyłączonym cache i bez postaci daje koszt statycznych casterów).

**Decyzja (pomiar etapu 1, `shadows-gi-benchmark.md`):** statyczne castery we wszystkich 52 kafelkach sceny `crowd` kosztują 0,10 ms GPU i 0,035 ms CPU, postacie 0,47 ms GPU. Rozdzielenie oszczędziłoby najwyżej ~0,09 ms przy +64 MB i kopii głębi na kafelek (koszt rzędu oszczędności), więc **nie jest zrobione**. Co dałoby zysk: instancjonowane rysowanie postaci ze skinningiem i limit postaci rzucających cień od lamp (otwarte sprawy).


### 3.5. Widoki debug (Scene view → tryb rysowania)

- **Kaskady**: kolor kaskady, z której piksel bierze cień (zielony, niebieski, żółty, czerwony; szary = poza cieniami).
- **Gęstość texeli cienia**: siatka texeli kaskady na powierzchni (szachownica co texel), z jasnością od rozmiaru texela na ekranie.
- **Aktualizacje cieni**: kaskady i kafelki atlasu narysowane w tej klatce (kolor) i wzięte z cache (szary).
- **Maska contact shadows**.

Wszystkie jako jeden pełnoekranowy pass debug (`ShadowDebug`) po opaque, wybierany przez `SceneRenderer::setDebugView()` (edytor) — w grze niedostępne, zero kosztu, gdy wyłączone.


### 3.6. Co wyszło w trakcie etapu 1 (zmiany wobec projektu)

- **Sam zakres min / max to za mało.** Pierwsza wersja dopasowania brała tylko min / max głębi; w scenie `interior` przez okno widać teren do ~150 m, więc zakres się nie skracał, a kwantyzacja promienia (do +19%) i wyższe `nearZ` przy mieszanym podziale (składnik równy rośnie z bliską granicą) dały obraz **gorszy** niż przed zmianą. Stąd histogram (64 przedziały log-głębi, ten sam pass, zwykłe atomiki na buforze; na WebGPU wprost do bufora, na SPIR-V przez pamięć grupy) i podział programowaniem dynamicznym: dla każdej kaskady koszt = promień sfery wycinka R(a, b) = √(b²·k + ¼(b − a)²) (k = tan²(fov/2)·(1 + aspekt²)) × suma (udział pikseli / głębia) w przedziale; O(kaskady × przedziały²) = 16 tys. operacji na klatkę. Wynik w teście jednostkowym (pokój z oknem, 95% pikseli w 1–10 m): podziały 3,1 / 6,1 / 10,8 / 150 m zamiast 9,9 / 21,7 / 46,2 / 150 m, texel kaskady 0 3,9 mm zamiast 12,4 mm.
- **Wygładzanie**: zakres i histogram zbiegają wykładniczo (0,25 s / 0,15 s), poszerzenie zakresu natychmiast; przy `deltaTime = 0` (pauza, testy) jak przy 60 FPS, żeby dopasowanie nie zamarzało.
- **PCSS**: limity promienia wyszukiwania / filtra w texelach podniesione z 24 / 32 do 64 / 96 — przy gęstszych texelach dopasowanej kaskady ten sam półcień w metrach zajmuje więcej texeli (liczba próbek bez zmian: 16 + 16).
- **Po cięciu kamery** dwie pierwsze klatki mają kaskady niedopasowane (pomiar wraca z GPU po 2 klatkach); udokumentowane w podręczniku. Test „scena 50 km od środka świata” porównuje obrazy po ustaleniu pomiaru.
- **Harmonogram przy 2 kaskadach** (Compat): cykl ma co najmniej 2 sloty, więc druga kaskada co drugą klatkę.
- **Przy okazji**: `PostProcess::uploadParams` rezerwuje co najmniej `sizeof(PostParams)` — wywołujący, którzy wgrywali mniejszy blok bez `uniformSize`, dostawali wiązanie wychodzące poza bufor 64 KB przy jego końcu (15 błędów walidacji `render_tests --tier=compat` na punkcie odniesienia; teraz 0).
- **Contact shadows w pełnej rozdzielczości** (wybór po pomiarze, §3.3 i benchmark).
### 3.7. Szwy kaskad (poprawka)

Granice kaskad były wyraźnie widoczne z dwóch powodów (`me_shadows.slang: meMainLightShadow`):

1. **Brak przejścia.** Piksel brał cień z jednej kaskady; na granicy twardy przeskok rozdzielczości i przesunięć (bias w texelach). Teraz w ostatnich 15% wycinka kaskady cień jest mieszany (smoothstep) z cieniem następnej kaskady — dwa odczyty tylko w tym pasie (`meCascadeShadow` dla obu).
2. **Filtr o stałej szerokości w texelach.** PCF 3×3 w kaskadzie o 2–3× większym texelu jest 2–3× szerszy w świecie: krawędź cienia nagle grubieje za każdym szwem. Teraz jądro PCF jest dobierane na kaskadę tak, żeby szerokość w świecie była zbliżona do jądra z ustawień w kaskadzie 0 (`jądro · texel₀ / texel_c`, zaokrąglone w dół do 7 / 5 / 3 / 1, nie więcej niż w ustawieniach). PCSS ma półcień w jednostkach świata, więc bez zmian.

**Przejście tylko między kaskadami o podobnej szczegółowości (poprawka do punktu 1).** Na Compat (2 kaskady) przejście psuło cienie: w pierwszej, niedopasowanej klatce kaskada 0 sięga 21,7 m (texel 27 mm), a kaskada 1 do 150 m (texel 184 mm, **6,8×** grubszy). Pas 15% wycinka to wtedy ~3 m najbliższego planu, w którym cień brał prawie w całości z mapy tak grubej, że małe obiekty tracą w niej cień (bias normalny i głębi rośnie z texelem): kanciaste cienie, rozświetlone punkty styku z podłożem, `render_tests --tier=compat` / `--rhi=webgpu` (RenderTests.cpp:581, „pcss 8 deg”: koniec cienia PCF 0,669 zamiast 0,504; stopa w teście contact shadows 0,669 zamiast 0,272). Pomiar rozstrzygnął przyczynę: samo jądro PCF (punkt 2) nie jest winne — minimum 3×3 w grubszych kaskadach poprawia koniec cienia tylko do 0,638, a wyłączenie przejścia przy jądrze 1 daje 0,513 / 0,272. Teraz waga przejścia jest mnożona przez `saturate(3 − texel_{c+1} / texel_c / 2)`: pełne przejście, gdy następna kaskada ma texel do 4× większy, żadne od 6× (twardy szew jak przed poprawką — lepszy niż ostre cienie zastąpione kanciastymi na całym pasie). Na Full stosunek sąsiednich kaskad to 1,2–1,7× po dopasowaniu i do 3,3× bez niego, więc obraz jest bez zmian (obrazy `render_tests` Full identyczne co do bitu); na Compat po dopasowaniu (21,5 / 43,2 m, 2×) przejście też działa. Za szwem Compat zostaje gruba kaskada 1 z jądrem 1 (szerokość w świecie i tak większa niż 3×3 w kaskadzie 0) — kanciasta krawędź małych obiektów daleko od kamery to koszt 2 kaskad.

**Cienie odstające od obiektów** (peter-panning) biorą się z biasów w texelach (`depthBias` przesuwa castery od światła, `normalBias` odbiorniki wzdłuż normalnej): przy nisko stojącym słońcu szczelina na podłodze rośnie jak cotangens kąta słońca, w dalszych kaskadach proporcjonalnie do texela. Nie zmieniam domyślnych biasów na ślepo (za małe dają „trądzik” na powierzchniach pod ostrym kątem do słońca); szczelinę przy styku z podłożem zamykają **contact shadows** (§3.3), domyślnie wyłączone — zalecane włączenie w grach z postaciami. Lepsze rozwiązanie na przyszłość: bias zależny od nachylenia castera w passie cieni (dziś stały) — w otwartych sprawach.

## 4. Etap 2 — GI na sondach (zrobione i wycofane)

Etap 2 dodał oświetlenie globalne na sondach z programowym śledzeniem promieni w polu odległości (woksele w clipmapach z trójkątów siatek i map wysokości terenu, kaskady siatek sond 16 × 12 × 16 wokół kamery, irradiancja oktaedryczna z testem widoczności Czebyszewa). **Zostało usunięte w całości** (kod, shadery, ustawienia, testy) — w pierwszym teście użytkownika dało słaby obraz przy dużej złożoności. Co z niego zostało jako wiedza: §9 („GI na sondach — wycofane”). Oświetlenie pośrednie robi teraz SSGI w przestrzeni ekranu: [ssgi.md](ssgi.md); przyszłe GI w przestrzeni świata podpina się jako fallback SSGI.

## 5. Etap 3 — ray query (Full, opcjonalnie)

**Status: nie zrobione w tym zadaniu** — plan wykonania w §9 (otwarte sprawy). Silnik bez ray query zachowuje się jak po etapie 1 na każdym sprzęcie. Sprzętowe śledzenie dla GI (pierwotnie część tego etapu) odpadło razem z GI na sondach. Poniżej pierwotny projekt.

- **RHI**: `Caps::rayQuery`; typy `rhi::AccelerationStructure` (BLAS / TLAS), polecenia `buildBlas`, `buildTlas` (z buforem instancji), `compactBlas`; nowy typ zasobu `AccelerationStructure` w zestawach. Vulkan: `VK_KHR_acceleration_structure` + `VK_KHR_ray_query` (+ `bufferDeviceAddress`, już wymagane na Full). WebGPU i Compat: `rayQuery = false`. Wynik w `client.log` i na nakładce F3.
- **Shadery RT** mają tylko wariant Full SPIR-V (`me_add_shaders` z opcją bez Compat / WGSL), ładowane wyłącznie przy `rayQuery`.
- **Struktury**: BLAS per siatka przy ładowaniu (kompaktowany), teren w kawałkach zgodnych z jego patchami, postacie ze skinningiem przez refit z limitem na klatkę (reszta poza RT), TLAS co klatkę z elementów w zasięgu (`distance` cieni). Alpha clip (roślinność): kandydaci nieprzezroczyści w pętli ray query z testem alfa (tekstura materiału przez indeks — na Full bindless tablica tekstur materiałów).
- **Cienie słońca RT**: compute po prepassie: promień w stronę słońca z jitterem w stożku rozmiaru słońca (`sunAngle`), odszumianie czasowe (wektory ruchu, odrzucanie historii po głębi) + przestrzenne (5×5 z wagą głębi / normalnej). Wynik idzie do tej samej tekstury „screen shadows” co contact shadows (min). Poza `rtDistance` (domyślnie 60 m) albo przy przekroczeniu budżetu promieni — kaskady, z przejściem na ostatnich 10 m. Ustawienie gracza: `Kaskady` / `Ray tracing` (drugie dostępne tylko z `rayQuery`).
- Bez wsparcia: wszystko jak po etapie 1.

## 6. Konfiguracja (podsumowanie)

| Gdzie | Co |
|---|---|
| Project Settings → Rendering → Shadows (`ShadowSettings`) | dotychczasowe + `fitToDepth` (domyślnie tak), `cascadeUpdate`, `sunDirectionStep`, `contactShadows` (długość, kroki, grubość, zasięg), `rayTracedShadows` (etap 3) |
| Poziomy jakości (`QualityLevel`) | `contactShadows` (włącz / kroki), `rayTracing` (etap 3) |
| C# | `GraphicsSettings.QualityLevel`, pola volume'ów; `Graphics.RayQuery` (tylko odczyt) |

## 7. Wydajność i zasady

- Zasady z `rhi.md` obowiązują: brak wywołań wirtualnych i `if (backend)` na draw; brak alokacji w nagrywaniu klatki po rozgrzaniu (wektory planera zachowują pojemność); wybór ścieżek przy starcie / zmianie ustawień. Ścieżka Full nie jest upraszczana pod Compat.
- Bez włączonych nowych funkcji: dopasowanie do głębi (domyślnie włączone) kosztuje jeden mały compute; reszta zero passów. Weryfikacja: `scripts/render-bench-ab.ps1` wobec `build\sgi-baseline`.
- Budżety („High”, RTX 3070 — karta klasy średniej-wyższej z 2020 r.; dla karty klasy średniej z mniejszą liczbą jednostek koszt ~1,5–2× — dopasowanie w etapie 4): contact shadows ≤ 0,3 ms, cienie RT z odszumianiem ≤ 1,5 ms.
- Serwer: nic z tego nie dotyczy serwera (renderer jest tylko po stronie klienta), brak nowych zależności.

## 8. Testy

- `render_bench`: wszystkie sceny statyczne i z ruchomym słońcem, A/B z `build\sgi-baseline`, obrazy wzorcowe (`--compare`).
- `render_tests --gpu`: nowe testy obrazem per funkcja i poziom: kaskady dopasowane do głębi (ostrość krawędzi cienia we wnętrzu wobec bez dopasowania), harmonogram (obraz statycznej sceny taki sam jak przy `EveryFrame`), contact shadows (cień pod małym obiektem, brak cienia za cienką kartką dalej niż grubość), Compat (`--tier=compat`), WebGPU (`webgpu_tests`).

## 9. Otwarte sprawy

- **Ray query (etap 3) — nie zrobione w tym zadaniu.** Zakres okazał się porównywalny z etapami 1 i 2 (GI na sondach) razem, a zrobiony na skróty (np. bez kompaktowania BLAS, bez odszumiania, bez alpha clip) dawałby gorsze cienie niż kaskady po etapie 1. Plan, gotowy do osobnego zadania:
  1. **RHI** (`me.graphics`): `Caps::rayQuery`; uchwyty `rhi::AccelerationStructure`; `Device::createBlas(BlasDesc: bufory wierzchołków / indeksów, zakresy, flagi compact / update)`, `createTlas(maxInstances)`, `blasCompactedSize`; polecenia listy `buildBlas`, `refitBlas`, `buildTlas(bufor instancji)`, `compactBlas`; typ zasobu `ResourceType::AccelerationStructure` w zestawach. Vulkan: `VK_KHR_acceleration_structure` + `VK_KHR_deferred_host_operations` + `VK_KHR_ray_query` (+ istniejące BDA), funkcje `accelerationStructure`, `rayQuery`; zapytania rozmiaru kompaktowania. WebGPU i Compat: `rayQuery = false`, polecenia nie istnieją w ich listach (backend odrzuca je w debug). Log `client.log` i F3: „ray query: yes / no (powód)”.
  2. **Shadery tylko-Full**: `me_add_shaders` z opcją `FULL_ONLY` (bez `.compat.spv` i `.wgsl`), ładowane wyłącznie przy `rayQuery`; Slang `RayQuery<RAY_FLAG_...>` → SPIR-V `SPV_KHR_ray_query`.
  3. **Struktury** (`src/RayTracing.*`, moduł jak `Fog` czy `Clouds`): BLAS per siatka przy wgraniu (budowa + kompaktowanie w tle kolejnych klatek, budżet ms), teren per patch zgodnie z CDLOD (refit przy zmianie poziomu), postacie ze skinningiem przez refit z bufora skinningu z limitem na klatkę (reszta poza RT: cień z kaskad); TLAS co klatkę z `sorted_` w zasięgu (`rtDistance`), instancje z transformacji `SceneInstance` (macierz 3×4), maska: castery.
  4. **Alpha clip**: kandydaci nieprzezroczyści w pętli `Proceed()`; tekstura bazowa przez indeks w danych instancji (tablica tekstur materiałów na Full).
  5. **Cienie słońca RT**: compute po prepassie, 1 promień / piksel z jitterem w stożku `sunAngle` (szum niebieski, obrót TAA), odszumianie czasowe (wektory ruchu, odrzucanie po głębi i normalnej, historia per cel) + 2 przejścia przestrzenne (à-trous 5×5 z wagami głębi / normalnej / wariancji). Wynik do tekstury „screen shadows” (wiązanie 20, min z contact shadows); `meShadeLit` bierze ją zamiast kaskad do `rtDistance` z przejściem na kaskady na ostatnich 10 m. Ustawienie gracza: `GraphicsSettings.SunShadows = Cascades / RayTraced` (tylko przy `rayQuery`).
  6. **Pomiar** w benchmarku: Full, Full + RT; budżet 1,5 ms dla cieni RT z odszumianiem.
- **Virtual shadow maps (etap 5, tylko zapis).** Jedna wirtualna mapa słońca 16k² (strony 128², bufor stron fizycznych np. 4096²) z clipmapą poziomów zamiast kaskad: strona rysowana tylko, gdy jakiś piksel jej potrzebuje i nie ma jej w cache. **Warunki, przy których warto wrócić:**
  1. *Rendering sterowany z GPU*: culling instancji / klastrów w compute i multi-draw-indirect. Bez tego każda strona do przerysowania to osobny przebieg CPU po casterach — przy setkach stron na klatkę CPU nagrania byłby wielokrotnie większy niż dziś (scena `forest`: 5,6 ms CPU przy 4 kaskadach, z czego culling ~0,2–0,3 ms na kaskadę).
  2. *Ruchome słońce*: cache stron unieważnia się przy każdej zmianie kierunku; przy dobie w 60 s (0,1°/klatkę) wszystkie strony co kilka klatek. Rozwiązanie: kierunek słońca dla VSM w krokach (`sunDirectionStep` już jest) i przerysowanie rozłożone w czasie (budżet stron na klatkę, najpierw bliskie kamerze), z tymczasowym użyciem stron poprzedniego kroku.
  3. *Wiele ruchomych postaci (MMO)*: każda postać brudzi strony, przez które przechodzi jej cień; przy 200 postaciach (`crowd`) w praktyce wszystkie strony w okolicy kamery co klatkę. Potrzebny podział na strony statyczne (cache) i dynamiczne (co klatkę, tylko ruchome castery — jak dzisiejszy atlas, gdyby rozdzielenie miało sens).
  4. *Pamięć*: pula stron 4096² D32 = 64 MB + tablica stron; porównywalnie z kaskadami 4 × 2048² (64 MB).

  **Zakres pracy** (oszacowanie): culling na GPU + MDI dla wszystkich passów (warunek 1) — 3–4 tygodnie; sama VSM (tablica stron, oznaczanie potrzebnych stron z głębi, alokacja, rysowanie stron, próbkowanie z filtrowaniem między stronami, cache z unieważnianiem) — 3–4 tygodnie; testy i strojenie przy ruchomym słońcu — 1–2 tygodnie.

  **Zysk względem stanu po etapie 1**: kaskady dopasowane do głębi dają w bliskiej kaskadzie texel 3,9 mm w pokoju z oknem (VSM: ~1 mm przy tej samej pamięci) i kosztują mniej niż przed zmianami (forest −35% GPU). VSM opłaci się dopiero w otwartych światach z dużym zasięgiem cieni (wiele kilometrów) i przy statycznym słońcu lub wolnym cyklu dnia; przy szybkim cyklu i tłumie postaci zysk znika (warunki 2–3). Decyzja: wrócić, gdy powstanie rendering sterowany z GPU i gra z zasięgiem cieni > 500 m.
- **Kaskady per cel.** Mapy cieni są wspólne dla celów renderera, więc harmonogram kaskad działa tylko, gdy kolejne klatki rysują ten sam cel (gra; edytor z jednym widokiem). Własne kaskady per cel podwajają pamięć kaskad (przy 4 × 2048² D32: +64 MB na widok). Propozycja: kaskady per cel tylko dla celów z `Staggered`, gdy edytor ma otwarte oba widoki.
- **Koszt CPU postaci ze skinningiem w cieniach.** Każda postać ze skinningiem to osobny draw w każdej ścianie kostki każdej lampy (scena `crowd`: ~1200 draw calli cieni). Propozycja: jeden draw instancjonowany na siatkę ze skinningiem (wierzchołki wszystkich postaci w jednym buforze klatki, przesunięcie przez `firstInstance` + bufor przesunięć) — niezależne od cieni, poprawia też opaque i prepass.
- **Contact shadows świateł lokalnych.** Nie zrobione: każde światło to osobny marsz promienia na piksel w jego zasięgu (koszt rośnie z liczbą świateł w klastrze), a typowe lampy mają kafelki atlasu o wysokiej gęstości blisko źródła. Propozycja: tylko dla N najbliższych kamerze świateł z cieniem (N ≤ 4), w tym samym passie co słońce (kanały G/B/A tekstury), z indeksem światła w `MELight`.
- **Dopasowanie kaskad do głębi a odsłanianie dalekich obiektów.** Pomiar wraca po 2 klatkach, więc przy szybkim obrocie kamery w stronę czegoś dużo dalszego niż dotąd przez 2 klatki ostatnia kaskada kończy się bliżej (brak cienia za nią). Propozycja, jeśli będzie widać: dolna granica `farZ` = odległość do najdalszego elementu sceny w frustum (z CPU, bez opóźnienia).
- **GI na sondach — wycofane (etap 2).** Zrobione było: woksele sceny w 4 clipmapach 64³ budowane w compute z trójkątów siatek (jeden poziom na klatkę, gęste siatki na dalszych poziomach jako pudełka z granic) i map wysokości terenu, dokładna transformata odległości w 3 przejściach; kaskady siatek sond 16 × 12 × 16 (odstęp 1 / 3 / 9 / 27 m, adresowanie toroidalne), 32–64 promieni na sondę przez pole odległości (słońce z kaskad, poza nimi promień cienia w polu, kolejne odbicia z sond, niebo przy chybieniu), irradiancja oktaedryczna 6×6 i widoczność 14×14 z testem Czebyszewa; materiały mieszały 8 sond zamiast ambientu nieba. Koszt 0,5–1,2 ms GPU na High (RTX 3070), ok. 2200 linii kodu, nowy punkt rozszerzeń dla terenu i storage w buforach wszystkich siatek.
  **Czemu usunięte:** w teście użytkownika obraz był słaby (skoki i plamy światła przy ruchu, mały zasięg pierwszej wersji, szum widoczności przy 32–64 promieniach, rozmyte odbicie koloru przez wielkość woksela i brak tekstur materiałów), a każda poprawka dokładała złożoności (kaskady, histereza, wejście nowych sond, wyjątki dla gęstych siatek), której utrzymanie nie było warte wyniku.
  **Wnioski (z §4.8 etapu 2):** (1) wygaszanie kaskad trzeba liczyć od ciągłej pozycji kamery, nie od siatki skaczącej o komórkę; (2) nowe sondy muszą wchodzić stopniowo, inaczej pierwsza zaszumiona aktualizacja wskakuje na ekran; (3) przy kilkudziesięciu promieniach na sondę reguła „szybciej przy dużej zmianie” wzmacnia migotanie zamiast reakcji — szybka reakcja na oświetlenie wymaga ograniczenia historii do sąsiedztwa (clamp), nie samej histerezy; (4) widoczność sond z małą liczbą promieni przecieka przez ściany cieńsze niż ½ woksela i potrzebuje promieni cienia w polu także poza kaskadami; (5) przesunięcie próbkowania w stronę kamery daje „pływające” oświetlenie; (6) wokselizacja trójkątów w compute działa na wszystkich poziomach (Full / Compat / WebGPU), ale jej koszt zależy od wielkości trójkątów i gęstości siatek, więc potrzebuje budżetu na poziom.
  **Dalej:** oświetlenie pośrednie robi SSGI ([ssgi.md](ssgi.md)): kierunki, które wychodzą poza ekran albo trafiają w nieznane, biorą fallback z jednej funkcji (`meIndirectFallback`, dziś niebo / `AmbientLight`). Przyszłe GI w przestrzeni świata (np. radiance cascades) podpina się w ten fallback bez zmian w SSGI. Sprzętowe GI z etapu 3 odpadło razem z sondami.
