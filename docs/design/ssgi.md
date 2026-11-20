# Oświetlenie pośrednie w przestrzeni ekranu (SSGI)

Status: **etap 1 zrobiony** (etap 0: usunięcie GI na sondach, rozpoznanie, projekt; etap 1: wspólna infrastruktura ekranowa, §3 i §3.7). Dotyczy: `me.render.universal` (efekty ekranowe, nowy moduł `ScreenSpaceGI`, biblioteka shaderów), `me.rendering` (ustawienia, środowisko), `me.shadergraph` / `me.vfx` (węzeł „Indirect Light”), edytora (widoki debug), C# (`Engine.Managed`). Pomiary: [ssgi-benchmark.md](ssgi-benchmark.md). Poprzednie podejście (GI na sondach, wycofane): [shadows-gi.md](shadows-gi.md) §4 i §9.

Cel: rozproszone światło odbite od tego, co widać na ekranie, liczone co klatkę w niskiej rozdzielczości, odszumione w czasie i w przestrzeni, zapisane jako harmoniki sferyczne (SH), żeby materiał wyliczył je dla **własnej** normalnej (z normal mapą). Działa z ruchomym słońcem i bez wypiekania, na Full, Compat i WebGPU. Wspólna infrastruktura ekranowa z SSR (piramida głębi, historia koloru z mipmapami, reprojekcja, odszumianie, upsampling), bez łączenia SSR i SSGI w jeden shader.

## 1. Stan obecny (sprawdzony w kodzie, po usunięciu GI)

| Obszar | Co jest | Gdzie |
|---|---|---|
| Prepass | głębia + normalne (`kNormalFormat` = RGBA16F, normalna z wierzchołka w `xyz·0,5+0,5`, alfa = 1), tylko gdy GTAO, SSR albo contact shadows go potrzebują. **Nie trafiają do niego**: shadery przezroczyste, pełnoekranowe, z alpha clip (roślinność!) i z `vertexSource != 0` (cząsteczki); teren tak (`drawExtensionsPrepass`) | `SceneRenderer::prepassPipelineFor`, `shaders/prepass.slang` |
| MSAA | prepass wielopróbkowy; do efektów próbka 0 głębi i normalnej (`recordMsaaPrepassResolve`); opaque rysuje do celów MSAA, potem `recordMsaaFarDepth` + niebo do tła + `recordMsaaResolve` | `ScreenEffects.cpp` |
| GTAO | połowa rozdzielczości, 2 plasterki × 2 strony × 6 kroków, rozmycie 5×5 z głębią; materiały czytają je (wiązanie 16) i mnożą ambient (rozproszony i lustrzany), opcjonalnie światło bezpośrednie (`ao.y`) | `screenfx.slang` (`csGTAO`, `csAOBlur`) |
| SSR | połowa rozdzielczości, liniowy marsz 40 kroków po głębi pełnej rozdzielczości + 4 kroki bisekcji, kolor z poprzedniej klatki z reprojekcją przez `prevViewProj` (wiązanie 17); ufność z brzegu ekranu i długości promienia | `screenfx.slang` (`csSSR`) |
| Historia koloru | `recordHistory`: **kopia całego obrazu HDR przed TAA** (po niebie, chmurach, wodzie, powietrzu, mgle, przezroczystych i VFX), pełna rozdzielczość, jeden mip, tylko gdy SSR jest włączone; zapamiętana ekspozycja (`historyExposure`), przeliczana przy odczycie | `SceneRenderer::renderView` („this frame's image for next frame's screen-space reflections”) |
| Wektory ruchu | `recordCameraMotion` (z głębi i macierzy) + „Object Motion” (ruchome elementy), **po passie opaque**, tylko z TAA (albo przy motion blur) | `PostProcess::recordCameraMotion`, `SceneRenderer::renderView` |
| Ambient w materiale | `meShadeLit`: `meAmbient(n)` (niebo: harmoniki L2 irradiancji / π, albo gradient `AmbientLight`) × AO; odbicia: `meReflection` + SSR | `me_lighting.slang` |
| Wiązania zestawu 0 | 0–20 zajęte (21–23 zwolnione po GI) | `SceneRenderer.cpp` (`kFrameBindings`), `me_core.slang` |
| Układ efektów ekranowych | układ zestawu `PostProcess` (1 UBO, 4 tekstury z samplerem, **1** obraz storage RGBA16F, 2 bufory) — za mało dla SSGI (kilka wyjść na pass) | `PostProcess::SetBindings` |
| Mipy w grafie | graf śledzi teksturę w całości (bez widoków mipów); wzorzec mipów: własna tekstura z widokami per mip, jeden pass z `readWrite` i barierami w środku (prefiltr nieba) | `Sky.cpp`, `RenderGraph.h` |

## 2. Rozpoznanie (etap 0)

### 2.1. Historia koloru: gdzie i co w niej jest

Dziś historia to obraz tuż przed post-processingiem: zawiera mgłę wolumetryczną i analityczną, perspektywę powietrzną, chmury, wodę (rysowaną po niebie przez rozszerzenie), przezroczyste i VFX. Dla SSGI to złe źródło światła:

- **mgła i powietrze „świecą”**: piksel daleko za mgłą ma w historii kolor mgły (zależny od drogi od kamery, nie od powierzchni), więc odbita od niego „powierzchnia” oświetlałaby ściany obok kolorem mgły — i to zmieniającym się z ruchem kamery;
- **przezroczyste i VFX** nie są w głębi (prepass ich nie ma), więc ich kolor siedziałby na głębi tego, co za nimi: dym rozświetlałby ścianę za sobą.

**Decyzja:** kopia historii w nowym miejscu — **po passie opaque, niebie i chmurach (przy MSAA po `recordMsaaResolve`), przed rozszerzeniami po niebie (woda), perspektywą powietrzną, mgłą i przezroczystymi**. Niebo zostaje w historii: promień, który trafia w piksel nieba, nie zasłania niczego (głębia 1), więc i tak bierze fallback w swoim kierunku; kolor nieba w historii przydaje się SSR.

**SSR też na tym zyskuje** — **jedna kopia dla obu**:
- SSR odbija dziś kolor przezroczystych / VFX położony na głębi powierzchni za nimi (dym „przyklejony” do ściany w odbiciu podłogi) i mgłę policzoną po drodze od kamery, nie po drodze odbitego promienia (powierzchnia odbijająca dostaje potem swoją mgłę jeszcze raz w `fogApply` — podwójnie). Bez nich odbicie jest poprawniejsze; strata: przezroczyste i cząsteczki znikają z odbić SSR (zostaje cubemapa nieba). Woda ma własne odbicia.
- Historia jest tworzona, gdy SSR **albo** SSGI jest włączone; mipy (§3.2) tylko, gdy ich ktoś czyta (SSGI albo rozmyte odbicia SSR).

### 2.2. Obiekty poza prepassem

| Czego nie ma w prepassie | Skutek dla SSGI | Decyzja |
|---|---|---|
| **alpha clip** (liście, trawa, ogrodzenia) | nie zasłaniają i nie odbijają światła w SSGI (ani w GTAO / SSR dziś); same nie mają SSGI w miejscach, gdzie stoją przed czymś innym — dostałyby wynik powierzchni za sobą | **prepass z alpha clip**: potok z fragmentem `psShadow` grafu (już skompilowany dla cieni na każdy poziom; tylko `discard`), zapis samej głębi (maska koloru 0, normalna zostaje 0 = „brak normalnej”); efekty ekranowe odtwarzają normalną z głębi tam, gdzie jej nie ma. Bez zmian formatu skompilowanych shaderów i bez rekompilacji projektów. Koszt mierzony w etapie 1 w scenie leśnej z liśćmi z alpha clip (`render_bench`, wariant `forest` z kartami liści z alpha clip) |
| przezroczyste, VFX, pełnoekranowe | z definicji poza SSGI | zostają przy `meAmbient` / `meAmbientAverage` (§6.3) |
| `vertexSource != 0` (cząsteczki z siatek) | jak przezroczyste | bez zmian |
| woda (rysowana po niebie) | jej powierzchnia nie jest w głębi prepassu; dno widać przez wodę | bez zmian: woda nie korzysta z SSGI (§6.3) |

Bez alpha clip w prepassie las wyglądałby źle: korony z kart liści nie zacieniałyby ziemi pod sobą (poza cieniem słońca), a pień za liśćmi dostawałby światło jak bez liści.

### 2.3. MSAA

- Efekty ekranowe czytają **próbkę 0** głębi i normalnej (bez zmian). Materiał w passie opaque cieniuje raz na piksel (nie na próbkę) w środku piksela / centroidzie; odczyt AO i SSR to dziś prosta próbka biliniowa w `uv` piksela.
- Upsampling bilateralny przy odczycie w materiale (§3.6) porównuje **głębię fragmentu, który cieniuje** (z `positionWS`), z głębiami 4 próbek niskiej rozdzielczości — na krawędzi piksel MSAA cieniowany jest osobno dla każdego trójkąta, który go pokrywa, i każdy wybiera próbki ze swojej strony krawędzi. **Próbki MSAA w upsamplingu nie są potrzebne.** Osobny pass upsamplingu do pełnej rozdzielczości (wariant do pomiaru w etapie 3) musiałby za to wybrać jedną wartość na piksel — na krawędziach MSAA dałby obwódkę; to argument za odczytem w materiale.

### 2.4. Wektory ruchu przed opaque

Akumulacja czasowa SSGI działa **przed** passem opaque (materiały czytają wynik), a wektory ruchu powstają dziś po nim. Gdy SSGI jest włączone, kamera + ruchome obiekty są rysowane do wektorów ruchu **zaraz po prepassie** (te same passy, ta sama tekstura; TAA i motion blur używają jej później). Warunek: prepass zawiera wszystko nieprzezroczyste — dlatego też alpha clip (§2.2). Bez TAA (i bez motion blur) SSGI i tak potrzebuje wektorów ruchu: wtedy powstają tylko dla niego (koszt: jeden pass pełnoekranowy + ruchome obiekty, ~0,03–0,1 ms).

## 3. Wspólna infrastruktura ekranowa (etap 1)

Wszystko w `ScreenEffects` (per cel renderowania), funkcje shaderów w `shaders/lib/me_screen.slang` (wspólne dla `screenfx.slang`, `ssgi.slang` i materiałów).

### 3.1. Piramida głębi

- **Liniowa głębia w widoku** (metry, dodatnia), R32F, mip 0 w pełnej rozdzielczości, mipy 1–6 (do 1/64): **minimum** (najbliższa powierzchnia) z 2×2.
- Dlaczego tylko min: SSGI z maską widoczności traktuje próbkę jako przedni horyzont + stała grubość — najbliższa powierzchnia w obszarze daleko od piksela to zachowawcza (mocniej zasłaniająca) i stabilna wartość; SSR maszeruje liniowo z grubością i dla Hi-Z także potrzebowałby min. Max (tył obiektów) nie zastąpiłby stałej grubości (piramida nie zna grubości obiektów), więc go nie ma.
- Liniowa głębia przyspiesza śledzenie: odległość próbki bez mnożenia przez macierz odwrotną (pozycja w widoku = kierunek piksela × głębia).
- Budowa: compute po prepassie (przy MSAA po rozwiązaniu próbki 0), raz na klatkę: wywołanie 1 liczy mip 0–3 (grupa 8×8 wątków, każdy 2×2 piksele, redukcja w pamięci grupy), wywołanie 2 mipy 4–6 z mipa 3. **Dwa wywołania na każdym poziomie**: WebGPU pozwala na 4 tekstury storage na etap, a jedno wywołanie na wszystkie mipy na Full nie daje zysku wartego osobnej ścieżki (pass ~0,03 ms — sprawdzić pomiarem).
- Tekstura własna (`ScreenEffects`) z widokami per mip, importowana do grafu (wzorzec z `Sky.cpp`).

### 3.2. Historia koloru z mipmapami

- RGBA16F, pełna rozdzielczość, mipy do ~1/64. **rgb** = kolor HDR (przed mgłą, §2.1, przemnożony przez ekspozycję klatki — `historyExposure`, przeliczany przy odczycie), **a** = liniowa głębia tej klatki (z piramidy) — po to, żeby SSGI wykrył dziury w historii (§4.4) bez osobnej tekstury głębi poprzedniej klatki.
- Tworzenie: pass compute zamiast kopii (`copyTexture` nie dopisze głębi): mip 0 z koloru i piramidy, potem mipy box 2×2 (prefiltr) w tym samym passie (dwa wywołania jak przy piramidzie). Mipy tylko przy SSGI (SSR bez SSGI: sam mip 0 jak dziś, chyba że pomiar pokaże zysk z rozmytych odbić — etap 1).
- Przy SSGI odczyt dalekich próbek z wyższych mipów: mip ≈ log2(odległość próbki w pikselach pełnej rozdzielczości / rozstaw próbek) — mniej szumu, lepszy cache.

### 3.3. Reprojekcja i odrzucanie historii (biblioteka)

`me_screen.slang`:
- `meScreenReproject(uv, motion)` → uv poprzedniej klatki (z wektora ruchu: `uv − motion`),
- `meScreenPrevUv(positionWS)` → uv przez `prevViewProj` (punkt statyczny; dla próbek SSGI i SSR — ruch obiektu w próbce i tak nie jest znany),
- `meHistoryWeight(depthNow, depthPrev, normalNow, normalPrev)` → waga 0..1 (odrzucenie po względnej różnicy głębi > ~5% i po normalnej),
- `meBilinearWeights(uv, size)` → 4 wagi + tekstel, z których akumulacja bierze ważoną (po głębi) średnią 4 próbek historii — ważona bilinearnie bez rozmazywania krawędzi.

### 3.4. Upsampling bilateralny (biblioteka)

`meBilateralUpsample(uvFull, depthFull, normalFull, …)` → wagi 4 tekseli niskiej rozdzielczości: biliniowa × `exp(−|Δz| / (σ·z))` × `max(0, n·n_i)^k`; gdy suma wag ≈ 0 (cienki obiekt widoczny tylko w pełnej rozdzielczości) — tekstel o najbliższej głębi. Używane przy odczycie w materiale (§3.6) i w ewentualnym osobnym passie upsamplingu.

### 3.5. Normalna odtwarzana z głębi

Piksele bez normalnej z prepassu (alpha clip, §2.2) dostają w efektach normalną z różnic głębi (mniejsza z różnic w lewo / prawo i w górę / dół — bez skoków na krawędziach). Jedna funkcja w `me_screen.slang`, używana przez GTAO, SSR i SSGI.

### 3.6. Odczyt w materiale czy osobny pass do pełnej rozdzielczości

Dwa warianty do zmierzenia w etapie 3:
- **A. Odczyt w materiale** (domyślny projekt): materiał czyta 4 teksele niskiej rozdzielczości (SH + głębia + normalna) i robi upsampling bilateralny; zero pamięci pełnej rozdzielczości, krawędzie MSAA poprawne (§2.3); koszt w passie opaque (12 odczytów tekstur na piksel).
- **B. Osobny pass**: 2 tekstury RGBA16F pełnej rozdzielczości (33 MB przy 1080p), materiał czyta 2 teksele; upsampling raz na piksel (nie raz na nakładający się fragment), ale krawędzie MSAA i obiekty przed obiektami (overdraw opaque z innym `z`) dostają wartość próbki 0.

### 3.7. Co wyszło w etapie 1 (zmiany wobec projektu)

- **SSR bez SSGI zostaje przy kopii** mipa 0 (`copyTexture`), bez piramidy i mipów: compute z głębią w alfie i mipami kosztował +0,073 ms przy 1080p (`outdoor`: +3,5…4,3% GPU), a SSR nie czyta ani piramidy, ani mipów (marsz liniowy po głębi pełnej rozdzielczości). Wspólna jest tekstura i jej **nowe miejsce w klatce** (przed wodą, powietrzem, mgłą i przezroczystymi — §2.1); obraz SSR w teście (`render_tests`) bez zmian (średnia zmiana 0,101 jak przed). Piramida i historia z mipami powstają tylko przy SSGI (wtedy historia ma flagę „z głębią i mipami”; SSGI nie czyta historii zrobionej samą kopią).
- **Rozmyte odbicia SSR z mipów** — nie zrobione: SSR ma dziś jeden promień na piksel bez szorstkości (próg gładkości `minSmoothness`), więc mip zależny od szorstkości nie miałby czego rozmywać bez zmiany samego SSR (otwarte sprawy).
- **Układ passów ekranowych**: `ScreenEffects::screenSet` / `screenPipeline` — własny układ (UBO, 8 tekstur bez samplera, sampler liniowy i punktowy z mipami, 4 obrazy storage), pule zestawów per ramka; SSGI używa go jako zestawu 1 obok zestawu klatki (jak mgła).
- **Prepass z alpha clip**: potok z `psShadow` grafu, maska koloru 0 (`PipelineDesc::writeColor`), tylko gdy `prepassAlphaClip_` (SSGI albo `setPrepassAlphaClip` w testach); koszt w scenie leśnej z liśćmi z alpha clip +0,19 ms GPU (benchmark). Materiał testowy `shaders/defaultclip.slang` (domyślny z maską liścia) dla `render_bench --clip-leaves` i testów.
- Piramida: mipy 0–7 (do 1/128) w dwóch wywołaniach; liniowa głębia nieba = 65000 (mieści się w half floatach historii).
## 4. Śledzenie (etap 2): maska widoczności

Technika: horyzonty z maską widoczności (Therrien, Levesque, Gilet, „Screen Space Indirect Lighting with Visibility Bitmask”, 2023). Uzasadnienie wyboru (zadanie): koszt rzędu GTAO, mało szumu przy kilku kierunkach na piksel, a maska ze stałą grubością przepuszcza światło za cienkimi obiektami (słupy, pnie, postacie), które klasyczny horyzont (HBIL) zaciemnia w całości. Z tej samej maski wychodzi AO, więc przy włączonym SSGI **pass GTAO się nie wykonuje**.

### 4.1. Pass `SSGI Trace` (compute, niska rozdzielczość)

| Poziom | Rozdzielczość | Plasterki (kierunki) na piksel | Próbki na stronę plasterka | Iteracje filtra |
|---|---|---|---|---|
| Low | ¼ w każdej osi (1/16 pikseli) | 1 | 6 | 1 |
| Medium | ½ w każdej osi (1/4 pikseli) | 1 | 8 | 1 |
| High | ½ w każdej osi | 2 | 8 | 2 |

(Do skorygowania pomiarem w etapie 2–3; budżety: High ≤ 1,0 ms, Medium ≤ 0,6 ms, Low ≤ 0,35 ms razem z piramidą, mipami historii, odszumianiem.)

Dla piksela niskiej rozdzielczości (głębia z piramidy na mipie rozdzielczości śledzenia, normalna z prepassu w środku tekstela):

1. Kierunek plasterka φ: szum przeplatany (IGN) z przesunięciem co klatkę (sekwencja R2 z numeru klatki — zgrana z jitterem TAA o innej podstawie, żeby wzór nie rezonował), plus obrót o π/plasterki dla kolejnych plasterków.
2. Na każdą stronę plasterka N próbek w odległościach rozłożonych wykładniczo (`t²`) do promienia `radius` (metry, przeliczony na piksele ekranu z ograniczeniem do `maxRadiusPx`), przesuniętych szumem.
3. Próbka: pozycja w widoku z piramidy (mip wg odległości w pikselach), przedni horyzont θ_f = kąt do próbki, tylny θ_b = kąt do próbki przesuniętej o **grubość** w stronę od kamery. Kąty względem normalnej rzutowanej na plasterek (n), sektory = 32 równe przedziały kąta w [n − π/2, n + π/2]; bity między θ_f i θ_b zasłonięte.
4. Światło: dla bitów nowo zasłoniętych przez próbkę (`maska_próbki & ~zasłonięte`) radiancja z historii koloru w uv poprzedniej klatki (`meScreenPrevUv`, mip wg odległości), jeśli powierzchnia próbki jest zwrócona do piksela (normalna próbki) i historia jest ważna (§4.4); inaczej fallback w kierunku próbki. Dopisana do SH z wagą kąta bryłowego sektorów (`|sin θ| Δθ Δφ`, parametryzacja plasterków względem widoku jak w GTAO).
5. Na końcu plasterka: bity niezasłonięte (poza ekranem, poza promieniem, nic nie zasłoniło) → **fallback** w kierunku sektora (8 grup po 4 bity), dopisany do SH; ta sama pętla daje widoczność (AO) ważoną kosinusem.

**Fallback = jedna funkcja** `meIndirectFallback(positionWS, dirWS)` w `me_lighting.slang`: dziś radiancja nieba z harmonik L2 (odwrócony splot z kosinusem) albo gradient `AmbientLight`, × intensywność fallbacku z ustawień. To punkt podpięcia przyszłego GI w przestrzeni świata (np. radiance cascades) — SSGI nie wie, skąd fallback bierze światło.

### 4.2. Wynik: SH L1 w YCoCg

- Radiancja padająca (ekran + fallback) jako SH: **luminancja Y — L1 (4 współczynniki)**, chrominancja Co, Cg — L0 (średnia). 6 wartości na piksel.
- Tekstury (RGBA16F, bo WebGPU nie zapisuje `rg16float` w storage): **A** = Y (L0, L1x, L1y, L1z), **B** = (Co, Cg, widoczność, liniowa głębia piksela — do upsamplingu). Trzecia, **C** = RGBA8: normalna (oktaedrycznie, rg), długość historii (b) — z akumulacji (§5).
- Pełne L1 RGB (12 wartości) tylko, jeśli pomiar pokaże wyraźnie lepszy obraz (etap 3).
- W materiale: Y(n) z rekonstrukcji nieliniowej L1 (Hazel, „Geomerics”: nieujemna, dokładniejsza dla świateł bliskich półsferze niż liniowa), chrominancja jako ułamek luminancji L0 (`Co/Y0`, `Cg/Y0`) przemnożony przez Y(n) — bez przesunięć koloru w ciemnych kierunkach.

### 4.3. Wiele odbić

Historia koloru zawiera światło SSGI poprzedniej klatki, więc kolejne odbicia przychodzą same (po jednej klatce na odbicie). Ustawienie **Bounce** (0..1, domyślnie 1) mnoży radiancję próbek z ekranu w śledzeniu: 1 = fizycznie (w zamkniętym białym pokoju jasność rośnie zbieżnie do granicy ~1 / (1 − albedo × pokrycie), jak w rzeczywistości), mniej = słabsze wielokrotne odbicia (pierwsze też, bo w historii nie da się ich rozdzielić — opisane w podręczniku). Sprzężenie jest stabilne (każde odbicie mnożone przez albedo < 1); test w etapie 2: zamknięty pokój z białymi ścianami nie rośnie bez końca.

### 4.4. Brzegi ekranu i dziury w historii

- Próbka, której uv poprzedniej klatki jest poza ekranem albo blisko brzegu: wkład światła płynnie przechodzi w fallback (ostatnie ~5% ekranu), zasłanianie zostaje.
- Dziura w historii (świeżo odsłonięte miejsce): głębia z kanału **a** historii w uv poprzedniej klatki różni się od oczekiwanej (odległość próbki od kamery poprzedniej klatki) o > ~10% → fallback zamiast koloru (nie czerń, nie kolor czegoś innego).
- Piksel nieba (głębia 1) nie zasłania; promień tam bierze fallback.

### 4.5. Emisja

Świecące materiały są w historii koloru jak wszystko inne, więc oświetlają otoczenie bez dodatkowej pracy (test w etapie 2: świecąca płyta obok ściany).

### 4.6. AO

Widoczność z maski (kosinusowo ważona część niezasłoniętych sektorów) trafia do **B.z**, filtrowana razem z SH. Przy włączonym SSGI: GTAO się nie wykonuje, wiązanie 16 dostaje białą atrapę (`meFrame.ao.x = 0`), a materiał bierze widoczność z SSGI (specular occlusion, opcjonalne przyciemnienie światła bezpośredniego jak dziś `ao.y`). Przy wyłączonym SSGI GTAO działa jak dziś.

## 5. Odszumianie i upsampling (etap 3)

### 5.1. Akumulacja czasowa (`SSGI Temporal`, niska rozdzielczość)

- Historia SH osobna od historii koloru: zestawy A / B / C w dwóch kopiach (ping-pong), trwałe per cel.
- Reprojekcja z wektorów ruchu (pełna rozdzielczość, w środku tekstela niskiej rozdzielczości), 4 teksele historii z wagami biliniowymi × `meHistoryWeight` (głębia z B.w, normalna z C). Suma wag ~0 → odrzucenie (długość historii 0).
- Długość historii per piksel (C.b, do `maxHistory`: Low 12, Medium 16, High 24 klatek): `α = max(1 / (długość + 1), 1 / maxHistory)` — świeżo odsłonięte dochodzą szybko.
- Ograniczenie historii do zakresu sąsiedztwa: średnia i odchylenie luminancji (Y L0) i chrominancji w 3×3 surowego wyniku; historia przycinana do `μ ± k·σ` (k zależne od długości historii), współczynniki L1 skalowane proporcjonalnie do przycięcia L0. Duża zmiana (zachód słońca, włączona lampa): przycięcie skraca efektywną długość historii (`długość *= stosunek przycięcia`) — szybsza reakcja bez osobnej reguły „dużej zmiany”, która przy GI na sondach wzmacniała migotanie (wnioski w `shadows-gi.md` §9).
- Cięcie kamery, zmiana mapy / instancji, zmiana rozdzielczości, włączenie SSGI: długość historii 0 w całym obrazie (pierwsza klatka = surowy wynik po filtrze przestrzennym, w nim fallback tam, gdzie historii koloru jeszcze nie ma — bez czarnej klatki).

### 5.2. Filtr przestrzenny (`SSGI Filter`)

Joint bilateral à-trous 3×3 (krok 1, potem 2 przy dwóch iteracjach): wagi z **płaszczyzny** (odległość próbki od płaszczyzny piksela: normalna + głębia, nie sama różnica głębi — podłoga pod ostrym kątem się nie rozpada), normalnej (`dot^8`) i luminancji (σ z wariancji akumulacji); siła (zasięg wagi luminancji) zależna od długości historii: mało historii → mocniej. 1 iteracja (Low, Medium) albo 2 (High); wybór separowalny / à-trous po pomiarze.

### 5.3. Upsampling

Wariant A (§3.6) w materiale, chyba że pomiar pokaże wyraźną przewagę B. Przezroczyste nie czytają SSGI.

### 5.4. Widoki debug

Scene view → tryb rysowania (jak widoki cieni): surowe SSGI, po akumulacji, po filtrze (światło pośrednie bez albedo), AO z maski, długość historii, odrzucone piksele.

## 6. Zastosowanie w oświetleniu (etap 4)

### 6.1. Jeden punkt wejścia

`me_lighting.slang`: `float3 meIndirectDiffuse(float3 positionWS, float3 normalWS)` — zwraca to, co mnoży `diffuseColor` (irradiancja / π):
- SSGI włączone (`meFrame.ssgi.x`) i materiał nieprzezroczysty: upsampling bilateralny 4 tekseli, ewaluacja SH dla `normalWS` (z normal mapą), × intensywność. **Bez mnożenia przez AO** (widoczność jest w SH),
- inaczej: `meAmbient(n) × AO` jak dziś.

`meShadeLit` używa tylko tej funkcji. Test: otwarta przestrzeń z SSGI ≈ bez SSGI (podwójne przyciemnienie byłoby widać od razu).

### 6.2. Odbicia lustrzane

Specular occlusion z widoczności SSGI (wzór Lagarde'a z AO i szorstkości) zamiast mnożenia przez GTAO. Opcjonalnie (pomiar we wnętrzu): dla bardzo szorstkich powierzchni, gdy SSR nie trafi, SH w kierunku odbicia zamiast nieba.

### 6.3. Kto korzysta

- Automatycznie, bez zmian w projektach: materiały Shader Graph z oświetleniem (master „Lit” → `meShadeLit`), domyślny materiał, teren (jest w prepassie), obiekty z alpha clip (prepass z clipem, §2.2).
- Nie korzystają (z definicji ekranowej): przezroczyste, powierzchnia wody, cząsteczki, mgła wolumetryczna, chmury, rozpraszanie w wodzie — `meAmbient` / `meAmbientAverage`.
- Węzeł Shader Graph / VFX Graph **„Indirect Light” / „Światło pośrednie”** (pozycja, normalna → kolor): punkt wejścia dla nieprzezroczystych; w przezroczystych zwraca fallback (opis węzła to mówi). Renderer features w C++: te same funkcje z biblioteki shaderów.

## 7. Kolejność w klatce

```
Shadows → Sky / Clouds / Fog (compute) → extensions record
→ Depth Prepass (+ alpha clip: depth only)          [MSAA: + Resolve (prepass), sample 0]
→ Camera Motion + Object Motion                      (only with SSGI here; otherwise after Opaque as today)
→ Depth Pyramid (2 dispatches)                       (SSR or SSGI)
→ Contact Shadows
→ GTAO (+ Blur)                                      (only without SSGI)
→ SSR                                                (history of the previous frame)
→ SSGI Trace → SSGI Temporal → SSGI Filter ×1–2      (history of the previous frame)
→ Opaque (materials: meIndirectDiffuse, SSR, contact shadows)
→ [MSAA: Far Depth + sky/clouds into the background + Resolve]   or   Sky + Clouds
→ Color History (+ mips)                             (SSR or SSGI; for the next frame)
→ extensions after sky (water) → Aerial Perspective → Fog Apply → Transparent / VFX
→ TAA → DoF / Motion Blur → Post
```

## 8. Formaty i pamięć (1920×1080, na cel renderowania)

| Zasób | Format | Rozdzielczość | Pamięć | Trwały |
|---|---|---|---|---|
| Piramida głębi (mip 0–6) | R32F | pełna + mipy | 11,1 MB | tak (własne widoki mipów); SSR lub SSGI |
| Historia koloru (mip 0–6) | RGBA16F | pełna + mipy | 22,1 MB (dziś 16,6 MB bez mipów) | tak; SSR lub SSGI |
| SSGI surowe A, B | RGBA16F | ½ (High / Medium) | 8,3 MB | z puli grafu |
| SSGI historia A, B, C × 2 | RGBA16F, RGBA16F, RGBA8 | ½ | 20,7 MB | tak |
| SSGI wynik A, B (po filtrze) | RGBA16F | ½ | 8,3 MB | tak (czytają materiały) |
| Wektory ruchu (bez TAA) | RG16F | pełna | 8,3 MB | z puli grafu |

High razem ≈ 70 MB (z czego 16,6 MB historia SSR była już dziś); Low (¼) ≈ 40 MB (piramida i historia koloru zostają w pełnej rozdzielczości).

## 9. Gdzie mieszka kod

**W `me.render.universal`, jako osobna klasa `ScreenSpaceGI`** (`src/ScreenSpaceGI.*`, `shaders/ssgi.slang`, `shaders/lib/me_ssgi.slang`) obok `ScreenEffects` (wspólna infrastruktura), nie w `ScreenEffects` i nie w osobnym pakiecie:
- osobna klasa, bo SSGI ma własny stan per cel (historia SH), własny układ zestawu (kilka wyjść storage na pass, §1) i jest wyłączalne bez śladu w klatce (zero passów, gdy wyłączone) — `ScreenEffects` zostaje przy infrastrukturze i dotychczasowych efektach;
- nie osobny pakiet / `RendererFeature`, bo (1) wynik czyta biblioteka shaderów (`me_lighting.slang`), z którą kompilują się materiały projektów — pakiet nie wstrzyknie kodu do `meShadeLit` bez rekompilacji materiałów, (2) potrzebuje wiązań zestawu 0 i pól `MEFrame`, (3) musi siedzieć w środku klatki (między prepassem i opaque, z wektorami ruchu przeniesionymi przed opaque), czego punkty wstrzykiwania `RendererFeature` (`BeforeOpaque` jest przed prepassem) nie dają. To ten sam powód, dla którego GI na sondach było w pakiecie renderera.
- Punkty rozszerzeń wystarczają dla **źródeł** światła: rozszerzenie, które rysuje w prepassie i opaque (teren), jest w SSGI automatycznie; przyszłe GI w świecie podłącza się w `meIndirectFallback`.

## 10. Poziomy renderera

| | Full | Compat (Vulkan 1.1+) | WebGPU |
|---|---|---|---|
| Piramida głębi, historia z mipami | pełne | pełne | pełne (widok samplowany mipa poprzedniego, storage tylko do zapisu) |
| SSGI | jak w ustawieniach | do ustalenia pomiarem w etapie 5 (plan: najwyżej Medium) | jak Compat |

Wszystko to compute z obrazami storage RGBA16F / R32F / RGBA8 (rdzeń WebGPU), najwyżej 4 obrazy storage i ≤ 12 tekstur samplowanych na pass (limity WebGPU: 4 / 16). Punkt wejścia w shaderach ten sam na każdym poziomie. Limity w `SceneRenderer::tierLimits`. Dziś Compat wyłącza GTAO i SSR (prepass był tam za drogi); SSGI na Compat ma prepass i tak (contact shadows już go tam włączają).

## 11. Zachowanie przy zmianach

| Zdarzenie | Co się dzieje |
|---|---|
| cięcie kamery (`SceneView::cut`), zmiana mapy / instancji | historia SH: długość 0 (bez czarnej klatki: surowy wynik + fallback); historia koloru zostaje, ale jest nieważna (§4.4 wykrywa niezgodną głębię) |
| zmiana rozdzielczości celu | tekstury tworzone od nowa, historia nieważna (jak cięcie) |
| włączenie / wyłączenie SSGI, zmiana poziomu jakości | jak cięcie; wyłączone SSGI zwalnia pamięć historii SH po kFramesInFlight klatkach |
| `renderOrigin` przeskoczył (kroki 1000 m) | historia w pozycjach względnych: wektory ruchu i `prevViewProj` są w przestrzeni renderowania tej klatki, więc reprojekcja działa bez zmian (jak TAA) |

## 12. Konfiguracja (etap 5)

| Gdzie | Co |
|---|---|
| Środowisko mapy (`EnvironmentSettings::ssgi`, volume'y, efekt „Screen Space GI”) | `enabled`, `intensity`, `radius` (m), `thickness` (m), `bounce` (0..1), `fallbackIntensity` (niebo / `AmbientLight` w niezasłoniętych kierunkach) |
| Poziomy jakości (`QualityLevel::ssgiQuality`) | 0 wyłączone, 1 Low, 2 Medium, 3 High (§4.1) |
| C# | pola volume'ów (jak inne efekty), `GraphicsSettings.QualityLevel`; nadpisanie gracza `GraphicsSettings.ScreenSpaceGI` (jak contact shadows) |

## 13. Otwarte sprawy

(uzupełniane w kolejnych etapach)

- **Wektory ruchu obiektów w próbkach SSGI / SSR.** Kolor próbki jest brany z historii przez `prevViewProj` (punkt statyczny); dla ruchomego obiektu w próbce kolor jest przesunięty o jego ruch z jednej klatki. Propozycja, jeśli będzie widać: odczyt wektora ruchu w uv próbki (jeden odczyt więcej na próbkę).
