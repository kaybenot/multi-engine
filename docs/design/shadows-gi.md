# Ostre cienie słońca i dynamiczne oświetlenie globalne (GI)

Status: **etap 1 zrobiony** (etap 0: rozpoznanie, punkt odniesienia, projekt; etap 1: ostrzejsze cienie słońca, §3 i §3.6). Dotyczy: `me.render.universal` (planer cieni, renderer, biblioteka shaderów), `me.rendering` (ustawienia, środowisko, dane siatek), `me.graphics` (RHI: opcjonalne ray query), `me.terrain` (wkład terenu do GI), edytora (widoki debug). Pomiary: [shadows-gi-benchmark.md](shadows-gi-benchmark.md).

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
| 2 | GI na sondach z programowym śledzeniem w polu odległości | wyłączone, dopóki mapa nie włączy (`Environment`) |
| 3 | ray query (Full + karta RT): cienie słońca RT, sprzętowe śledzenie dla GI | wyłączone; ustawienie gracza |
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

### 3.3. Contact shadows (cienie ekranowe słońca)

Krótki marsz promienia po buforze głębi w kierunku słońca, w compute, w pełnej rozdzielczości (połowa rozdzielczości dawała w próbach schodkowe krawędzie przy MSAA i cienkich obiektach, a pełna mieści się w budżecie: wybór potwierdzony pomiarem w etapie 1).

- Wejście: głębia kamery z prepassu (przy MSAA: próbka 0). **Contact shadows wymagają prepassu**: gdy są włączone, prepass działa także bez GTAO / SSR (także na Compat, gdzie dziś go nie ma) — jego koszt jest w koszcie funkcji.
- Marsz: `steps` kroków (domyślnie 12) na długości `length` (domyślnie 0,4 m) w przestrzeni widoku, rzut każdego kroku na ekran, porównanie głębi promienia z głębią bufora. Trafienie, gdy promień jest za powierzchnią o mniej niż `thickness`. Start przesunięty o szum IGN (z TAA zmieniany co klatkę i uśredniany w czasie; bez TAA stały wzór 4×4).
- **Heurystyka grubości** (roślinność, cienkie obiekty): bufor głębi nie wie, jak grube są obiekty, więc kartka liścia 2 cm wyglądałaby jak nieskończenie gruba ściana i rzucałaby długi fałszywy cień. Grubość obiektu zakładamy jako `thickness · (1 + głębia_widoku / 20 m)` (dalej texel ekranu obejmuje więcej świata), domyślnie `thickness = 0,15 m`; trafienie za głębiej niż ta grubość jest ignorowane. Do tego cień contact zanika liniowo z długością promienia na ekranie (ostatnie 25% kroków), więc nawet źle oceniony cienki obiekt daje krótki, miękki cień, nie pas.
- Zasięg: tylko piksele bliżej niż `distance` (domyślnie 30 m, zanik na ostatnich 20%), tylko gdy N·L > 0.
- Wynik: tekstura R8 (format `RGBA8Unorm` — WebGPU nie ma zapisu `r8unorm` w storage) w zestawie 0, wiązanie 20 („screen shadows”); `meShadeLit` mnoży cień słońca przez `min(cień kaskad, contact)`. Tylko materiały nieprzezroczyste (jak AO). Mgła wolumetryczna i woda go nie używają.
- Światła lokalne: nie w tym etapie (pomiar w etapie 1 zdecyduje; zapis w otwartych sprawach).
- Poziomy: Full / Compat / WebGPU — ten sam shader (zwykły compute); poziom jakości ustala liczbę kroków (Low 6, Medium 8, High 12, Ultra 16).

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
## 4. Etap 2 — GI na sondach z programowym śledzeniem promieni

### 4.1. Reprezentacja sceny

Promienie z sond muszą trafiać w geometrię poza ekranem, więc potrzebna jest uproszczona kopia sceny na GPU. Rozważone:

| Reprezentacja | Budowa | Pamięć (przy zasięgu 4 kaskad ~128 m) | Śledzenie | Wady |
|---|---|---|---|---|
| A. Wokselizacja instancji do clipmapy (albedo + zajętość) | rasteryzacja z 3 osi albo compute po trójkątach przy każdej zmianie regionu | 4 × 64³ × RGBA8 = 4 MB | DDA po wokselach | koszt wokselizacji dużych meshy przy każdym przesunięciu clipmapy; bez geometry shaderów (WebGPU) wokselizacja trójkątów w compute jest droga; schodki |
| **B. Globalne pole odległości (SDF) w clipmapach, składane z pól odległości meshy** | pole odległości siatki liczone raz (import albo pierwsze użycie), składane do clipmap w compute tylko w zmienionych blokach | 4 × 64³ × (R32F + RGBA8) = 8 MB + pola siatek (~32 KB na siatkę) | sphere tracing (kilkanaście kroków na promień, jeden odczyt 3D na krok) | dokładność do ~½ woksela; cienkie obiekty (< woksel) znikają |
| C. Sprzętowe BVH (ray query) | BLAS per siatka, TLAS co klatkę | zależnie od sceny | sprzętowe | tylko Full z kartą RT (etap 3) |

**Wybór: B** (dla etapu 2; C jako drugi backend w etapie 3). Uzasadnienie: śledzenie jest tanie i ograniczone (stała liczba kroków), budowa przyrostowa (składanie bloków tylko tam, gdzie coś się zmieniło albo gdzie przesunęła się clipmapa), wszystko to zwykły compute + tekstury 3D + atomiki na buforach, więc działa na Full, Compat i WebGPU, a pole odległości daje też normalną w punkcie trafienia (gradient) i tanią widoczność słońca poza kaskadami.

**Pole odległości siatki.** Siatka woksel ≈ najdłuższy bok / 32 (maks. 32 na oś + 2 woksele marginesu), wartości R8 (odległość znormalizowana do ±4 woksele, poza tym wąskim pasem nasycona). Znak: ułamek promieni (12 kierunków) trafiających tylne ściany > 50% = wewnątrz (działa dla siatek nieszczelnych i pojedynczych płaszczyzn, które dostają „skorupę” grubości ½ woksela). Liczone na CPU z BVH w `me.rendering` (`MeshDistanceField`), więc to samo robi import modelu w edytorze (zapis do `Library/Imported/<id>.sdf`, osobny plik — format `.mesh` się nie zmienia) i renderer w wątku roboczym dla siatek bez pliku (stare assety, siatki z kodu: `addMesh`). Siatka bez gotowego pola po prostu jeszcze nie rzuca GI (pojawia się, gdy pole jest gotowe). Ponowny import (biblioteka nowsza) zapisuje plik.

**Clipmapy.** Poziom `i` (0..3) ma woksel `v_i = s_i / 4` (s_i = odstęp sond kaskady i) i 64³ wokseli, środek przyciągany do całych bloków 8³ wokół kamery (w **świecie bezwzględnym**, nie w przestrzeni renderowania, więc przesunięcie `renderOrigin` nic nie przebudowuje). Adresowanie toroidalne: przesunięcie poziomu o blok nie kopiuje danych, tylko oznacza nowy pas bloków jako brudny.

**Składanie (compute, „GI Scene”).** Dla każdego brudnego bloku 8³: lista instancji, których AABB nachodzi na blok (CPU, z listy elementów klatki), potem dla każdej instancji dispatch na jej przecięcie z blokiem: odległość z pola siatki (transformacja do przestrzeni siatki, skala nierówna: mnożnik min(skala)), `atomicMin` w buforze `uint`: 20 bitów odległości + 12 bitów albedo (RGB 4:4:4, kolor instancji × średni kolor siatki). Na koniec pass „finalize” przepisuje brudne bloki do tekstur 3D (R32F odległość, RGBA8 albedo) do filtrowanego odczytu. Budżet bloków na klatkę (Low 16 … Ultra 128), kolejność: bloki najbliżej kamery najpierw. Pierwsze wypełnienie po wejściu na mapę rozkłada się na kilka klatek (GI startuje od nieba i dochodzi w ciągu ~0,5 s), bez zacięcia.

**Teren** wchodzi do tego samego pola: rozszerzenie (me.terrain) podaje przez nowy punkt rozszerzeń `RendererExtension::giHeightfields()` swoje mapy wysokości i transformacje, a składanie liczy dla wokseli odległość `(y − h(x,z)) · cos(nachylenie)` (dolne oszacowanie), min z instancjami. Dzięki temu śledzenie zna tylko jedno pole.

**Obiekty ruchome.** Elementy klatki z encją porównywane z poprzednią klatką (jak wektory ruchu): przesunięty obiekt brudzi stare i nowe AABB. Obiekt, który rusza się dłużej niż 1 s, jest uznawany za dynamiczny i wypada z pola (nie rzuca GI) do czasu, aż stanie na 1 s — inaczej sto postaci brudziłoby setki bloków co klatkę. **Postacie ze skinningiem nie rzucają GI** (ich kształt zmienia się co klatkę), ale je odbierają (próbkują sondy jak każdy materiał). Streaming mapy (`maps-and-streaming.md`: komórki pojawiają się i znikają) to dla GI po prostu pojawianie się / znikanie elementów: brudzą swoje AABB.

### 4.2. Sondy

- **Kaskady sond** (clipmapy) wokół kamery: Low 2, Medium 3, High / Ultra 4 kaskady; każda siatka 16 × 8 × 16 sond (pion 8: wysokie ściany i jaskinie mieszczą się w kaskadzie 1+), odstęp `s_i = s_0 · 2^i`, `s_0` = 1 m (Low 1,5 m). Przesunięcie skokowe o całą komórkę przez adresowanie toroidalne (bez kopiowania); sondy, które weszły do siatki, są „świeże”: priorytet aktualizacji i historia zero.
- **Na sondę**: irradiancja w mapowaniu oktaedrycznym 6×6 (8×8 z ramką) RGBA16F; widoczność 14×14 (16×16 z ramką): średnia odległość i jej kwadrat (RGBA16F, użyte .rg — WebGPU nie zapisuje `rg16float` w storage). Atlas: `Texture2DArray`, warstwa = kaskada. Pamięć przy 4 kaskadach: irradiancja 1024×128×4 × 8 B = 4 MB, widoczność 2048×256×4 × 8 B = 16 MB.
- **Aktualizacja**: budżet promieni na klatkę (`rays/probe` × `probes/frame`: Low 16 × 512, Medium 32 × 1024, High 64 × 1536, Ultra 96 × 2048). Wybór sond: najpierw świeże, potem rotacyjnie z wagą (kaskada 0 częściej niż dalsze, sondy w polu widzenia częściej), lista budowana na CPU (bez odczytu z GPU). Kierunki promieni: spirala Fibonacciego obracana losowo co aktualizację.
- **Histereza**: `0,97` (jak DDGI); przy dużej zmianie (różnica luminancji > 25% w teksel) spada do `0,7` dla tego teksela — zachód słońca i zapalona lampa doganiają w kilka aktualizacji. Zmiana słońca o więcej niż 2° od ostatniej pełnej rotacji sond podnosi priorytet wszystkich sond (cykl dnia).
- **Sondy w geometrii**: przy aktualizacji pole odległości w miejscu sondy: wewnątrz (< 0) → przesunięcie wzdłuż gradientu do ½ odstępu; dalej wewnątrz → sonda wyłączona (waga 0 przy próbkowaniu); pod terenem to samo (teren jest w polu). Stan sondy (aktywna / przesunięta / wyłączona + przesunięcie) w buforze sond.

### 4.3. Trafienia promieni

- **Trafienie**: normalna z gradientu pola, albedo z clipmapy albedo; światło bezpośrednie słońca: cień z kaskad (`meMainLightShadow` — compute ma ten sam zestaw 0 co mgła wolumetryczna) × cień chmur; światła lokalne: tylko globalne (dodatkowe kierunkowe) i lampy z kafelkami cienia, najwyżej 16 najbliższych kamerze (pętla po wszystkich klastrach nie ma sensu poza ekranem); kolejne odbicia: irradiancja sond z poprzedniej aktualizacji w punkcie trafienia × albedo (wiele odbić „za darmo” w czasie).
- **Poza zasięgiem kaskad** (dalej niż `distance`): widoczność słońca krótkim promieniem cienia w polu odległości (16 kroków, Full) albo 1 (Compat / WebGPU) × cień chmur.
- **Chybienie**: radiancja nieba w kierunku promienia (cubemapa nieba na zgrubnym mipie; bez nieba: gradient `AmbientLight`).
- Promień wychodzący z kaskady clipmapy przechodzi do następnego (grubszego) poziomu; maks. długość = zasięg ostatniego poziomu.

### 4.4. Zastosowanie w oświetleniu

- `meShadeLit` (`me_lighting.slang`): rozproszony ambient `meAmbient(n)` zastępuje `meIndirectDiffuse(positionWS, n)` — gdy GI włączone, irradiancja z 8 sond najbliższej kaskady (trilinear × waga normalnej × Czebyszew z widoczności; przejście do następnej kaskady na ostatniej komórce), inaczej `meAmbient`. **GTAO dalej mnoży** (sondy nie widzą małych zagłębień).
- **Odbicia**: SSR + niebo jak dziś, ale niebo w odbiciach mnożone przez „otwartość na niebo” = luminancja(irradiancja GI) / luminancja(irradiancja nieba) w tym punkcie (obcięte do 0..1). W zamkniętym pokoju niebo w odbiciach gaśnie; na zewnątrz zostaje.
- Działa z każdym materiałem: Shader Graph (master „Lit” woła `meShadeLit`), teren, woda (woda czyta `meAmbient` przez tę samą funkcję), VFX z oświetleniem — przez bibliotekę shaderów; edytor sam rekompiluje grafy, gdy biblioteka jest nowsza.
- `AmbientLight` (bez nieba) jest wtedy źródłem światła „chybień” zamiast stałego ambientu.

### 4.5. Gdzie mieszka kod GI

GI **nie może być w całości osobnym pakietem**: (1) jego wynik czyta biblioteka shaderów (`me_lighting.slang`), z którą kompilują się wszystkie materiały projektów, (2) potrzebuje wiązań w zestawie 0 i pól w `MEFrame`, (3) potrzebuje listy instancji i siatek renderera. Pakiet nie może wstrzyknąć kodu do biblioteki shaderów bez rekompilacji materiałów. Dlatego:

- w `me.render.universal`: kontrakt shaderów (`me_gi.slang`), wiązania, moduł `GlobalIllumination` (jak `Fog`, `Clouds`, `Sky`: osobna klasa, zero passów i zero kosztu, gdy wyłączony) i interfejs śledzenia `GiTracer` (programowy: pole odległości; sprzętowy: ray query, etap 3) — reszta systemu sond nie wie, którym śledzi,
- nowy punkt rozszerzeń `RendererExtension::giHeightfields()` (teren) i `giInstances()` (rozszerzenie z własną geometrią, np. przyszłe HLOD) — pakiety dokładają geometrię do GI bez zmian w rendererze,
- `me.rendering`: ustawienia i `MeshDistanceField`.

### 4.6. Ustawienia

- **Mapa** (`EnvironmentSettings::globalIllumination`, volume): `enabled` (domyślnie 0), `intensity` (1), `skyOcclusion` (1: niebo w odbiciach przyciemniane przez GI). Zmiana mapy / instancji = `SceneView::cut`: historia sond i clipmapy zerowane, wypełnianie rozłożone na klatki (bez zacięcia).
- **Poziom jakości** (`QualityLevel`): `giQuality` 0 (wyłączone) .. 3; tabela w §4.2.
- **C#**: `GraphicsSettings.QualityLevel` (jak dziś) i pola środowiska w volume'ach.
- Objętości wpływu w ECS (komponent ograniczający / zagęszczający sondy w budynku): **nie w tym zadaniu** — clipmapa 1 m wokół kamery pokrywa typowe wnętrza; zapis w otwartych sprawach.

### 4.7. Poziomy

| | Full | Compat (Vulkan 1.1+) | WebGPU |
|---|---|---|---|
| Contact shadows | pełne | pełne (+ prepass) | pełne (+ prepass) |
| Kaskady dopasowane do głębi, harmonogram | pełne | pełne (maks. 2 kaskady) | pełne (maks. 2 kaskady) |
| GI | jak w ustawieniach | `giQuality` ≤ 1 (2 kaskady sond, 16 promieni), clipmapy 48³, bez promienia cienia w polu odległości | jak Compat (tekstury 3D, storage RGBA16F / R32F / RGBA8, atomiki na buforach — wszystko w rdzeniu WebGPU) |
| Cienie RT, sprzętowe GI | gdy karta ma ray query | wyłączone | wyłączone |

Limity w `SceneRenderer::tierLimits` (jak dziś dla chmur i mgły).

## 5. Etap 3 — ray query (Full, opcjonalnie)

- **RHI**: `Caps::rayQuery`; typy `rhi::AccelerationStructure` (BLAS / TLAS), polecenia `buildBlas`, `buildTlas` (z buforem instancji), `compactBlas`; nowy typ zasobu `AccelerationStructure` w zestawach. Vulkan: `VK_KHR_acceleration_structure` + `VK_KHR_ray_query` (+ `bufferDeviceAddress`, już wymagane na Full). WebGPU i Compat: `rayQuery = false`. Wynik w `client.log` i na nakładce F3.
- **Shadery RT** mają tylko wariant Full SPIR-V (`me_add_shaders` z opcją bez Compat / WGSL), ładowane wyłącznie przy `rayQuery`.
- **Struktury**: BLAS per siatka przy ładowaniu (kompaktowany), teren w kawałkach zgodnych z jego patchami, postacie ze skinningiem przez refit z limitem na klatkę (reszta poza RT), TLAS co klatkę z elementów w zasięgu (`distance` cieni / zasięg GI). Alpha clip (roślinność): kandydaci nieprzezroczyści w pętli ray query z testem alfa (tekstura materiału przez indeks — na Full bindless tablica tekstur materiałów).
- **Cienie słońca RT**: compute po prepassie: promień w stronę słońca z jitterem w stożku rozmiaru słońca (`sunAngle`), odszumianie czasowe (wektory ruchu, odrzucanie historii po głębi) + przestrzenne (5×5 z wagą głębi / normalnej). Wynik idzie do tej samej tekstury „screen shadows” co contact shadows (min). Poza `rtDistance` (domyślnie 60 m) albo przy przekroczeniu budżetu promieni — kaskady, z przejściem na ostatnich 10 m. Ustawienie gracza: `Kaskady` / `Ray tracing` (drugie dostępne tylko z `rayQuery`).
- **GI**: `GiTracer` sprzętowy (ray query, trafienie → albedo i normalna z trójkąta przez adresy buforów siatki), reszta systemu sond bez zmian; porównanie jakości i kosztu w benchmarku.
- Bez wsparcia: wszystko jak po etapach 1–2.

## 6. Konfiguracja (podsumowanie)

| Gdzie | Co |
|---|---|
| Project Settings → Rendering → Shadows (`ShadowSettings`) | dotychczasowe + `fitToDepth` (domyślnie tak), `cascadeUpdate`, `sunDirectionStep`, `contactShadows` (długość, kroki, grubość, zasięg), `rayTracedShadows` (etap 3) |
| Poziomy jakości (`QualityLevel`) | `contactShadows` (włącz / kroki), `giQuality`, `rayTracing` (etap 3) |
| Środowisko mapy (`EnvironmentSettings`, volume'y) | `globalIllumination` (włącz, intensywność, przyciemnianie nieba) |
| C# | `GraphicsSettings.QualityLevel`, pola volume'ów; `Graphics.RayQuery` (tylko odczyt) |

## 7. Wydajność i zasady

- Zasady z `rhi.md` obowiązują: brak wywołań wirtualnych i `if (backend)` na draw; brak alokacji w nagrywaniu klatki po rozgrzaniu (wektory planera i GI zachowują pojemność); wybór ścieżek przy starcie / zmianie ustawień. Ścieżka Full nie jest upraszczana pod Compat.
- Bez włączonych nowych funkcji: dopasowanie do głębi (domyślnie włączone) kosztuje jeden mały compute; reszta zero passów. Weryfikacja: `scripts/render-bench-ab.ps1` wobec `build\sgi-baseline`.
- Budżety („High”, RTX 3070 — karta klasy średniej-wyższej z 2020 r.; dla karty klasy średniej z mniejszą liczbą jednostek koszt ~1,5–2× — dopasowanie w etapie 4): contact shadows ≤ 0,3 ms, GI ≤ 1,5 ms (z aktualizacją sond i składaniem pola, średnio), cienie RT z odszumianiem ≤ 1,5 ms.
- Serwer: nic z tego nie dotyczy serwera (renderer jest tylko po stronie klienta), brak nowych zależności.

## 8. Testy

- `render_bench`: wszystkie sceny statyczne i z ruchomym słońcem, A/B z `build\sgi-baseline`, obrazy wzorcowe (`--compare`).
- `render_tests --gpu`: nowe testy obrazem per funkcja i poziom: kaskady dopasowane do głębi (ostrość krawędzi cienia we wnętrzu wobec bez dopasowania), harmonogram (obraz statycznej sceny taki sam jak przy `EveryFrame`), contact shadows (cień pod małym obiektem, brak cienia za cienką kartką dalej niż grubość), GI (pokój z oknem: jasność podłogi przy oknie > w kącie, brak przecieku światła przez ścianę, czerwona ściana → czerwonawa podłoga), Compat (`--tier=compat`), WebGPU (`webgpu_tests`).

## 9. Otwarte sprawy

- **Virtual shadow maps** (etap 5, tylko zapis): uzupełniane w etapie 5 na podstawie pomiarów.
- **Kaskady per cel.** Mapy cieni są wspólne dla celów renderera, więc harmonogram kaskad działa tylko, gdy kolejne klatki rysują ten sam cel (gra; edytor z jednym widokiem). Własne kaskady per cel podwajają pamięć kaskad (przy 4 × 2048² D32: +64 MB na widok). Propozycja: kaskady per cel tylko dla celów z `Staggered`, gdy edytor ma otwarte oba widoki.
- **Koszt CPU postaci ze skinningiem w cieniach.** Każda postać ze skinningiem to osobny draw w każdej ścianie kostki każdej lampy (scena `crowd`: ~1200 draw calli cieni). Propozycja: jeden draw instancjonowany na siatkę ze skinningiem (wierzchołki wszystkich postaci w jednym buforze klatki, przesunięcie przez `firstInstance` + bufor przesunięć) — niezależne od cieni, poprawia też opaque i prepass.
- **Objętości wpływu GI w ECS**: patrz §4.6.
- **Contact shadows świateł lokalnych.** Nie zrobione: każde światło to osobny marsz promienia na piksel w jego zasięgu (koszt rośnie z liczbą świateł w klastrze), a typowe lampy mają kafelki atlasu o wysokiej gęstości blisko źródła. Propozycja: tylko dla N najbliższych kamerze świateł z cieniem (N ≤ 4), w tym samym passie co słońce (kanały G/B/A tekstury), z indeksem światła w `MELight`.
- **Dopasowanie kaskad do głębi a odsłanianie dalekich obiektów.** Pomiar wraca po 2 klatkach, więc przy szybkim obrocie kamery w stronę czegoś dużo dalszego niż dotąd przez 2 klatki ostatnia kaskada kończy się bliżej (brak cienia za nią). Propozycja, jeśli będzie widać: dolna granica `farZ` = odległość do najdalszego elementu sceny w frustum (z CPU, bez opóźnienia).
