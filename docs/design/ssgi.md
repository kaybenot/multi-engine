# Oświetlenie pośrednie w przestrzeni ekranu (SSGI)

Status: **etapy 0–6 zrobione, poprawki po atrium w MultiShowcase (§15)** (0: usunięcie GI na sondach, rozpoznanie, projekt; 1: wspólna infrastruktura ekranowa, §3.7; 2–3: śledzenie, odszumianie, §4.7; 4: zastosowanie w oświetleniu, §6.1; 5–6: ustawienia, poziomy, pomiary, §14). Otwarte sprawy: §13. Dotyczy: `me.render.universal` (efekty ekranowe, nowy moduł `ScreenSpaceGI`, biblioteka shaderów), `me.rendering` (ustawienia, środowisko), `me.shadergraph` / `me.vfx` (węzeł „Indirect Light”), edytora (widoki debug), C# (`Engine.Managed`). Pomiary: [ssgi-benchmark.md](ssgi-benchmark.md). Poprzednie podejście (GI na sondach, wycofane): [shadows-gi.md](shadows-gi.md) §4 i §9.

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

- **Liniowa głębia w widoku** (metry, dodatnia), R32F, mip 0 w pełnej rozdzielczości, mipy 1–7 (do 1/128). **Po etapie 2: teksel mipa k = głębia piksela (teksel · 2^k)**, nie minimum z 2×2 (§4.7: minimum odczytane w środku teksela dawało fałszywe zasłanianie powierzchni oglądanych pod ostrym kątem).
- (Pierwotny projekt, zmieniony w etapie 2:) Dlaczego tylko min: SSGI z maską widoczności traktuje próbkę jako przedni horyzont + stała grubość — najbliższa powierzchnia w obszarze daleko od piksela to zachowawcza (mocniej zasłaniająca) i stabilna wartość; SSR maszeruje liniowo z grubością i dla Hi-Z także potrzebowałby min. Max (tył obiektów) nie zastąpiłby stałej grubości (piramida nie zna grubości obiektów), więc go nie ma.
- Liniowa głębia przyspiesza śledzenie: odległość próbki bez mnożenia przez macierz odwrotną (pozycja w widoku = kierunek piksela × głębia).
- Budowa: compute po prepassie (przy MSAA po rozwiązaniu próbki 0), raz na klatkę: wywołanie 1 liczy mip 0–3 (grupa 8×8 wątków, każdy 2×2 piksele, redukcja w pamięci grupy), wywołanie 2 mipy 4–6 z mipa 3. **Dwa wywołania na każdym poziomie**: WebGPU pozwala na 4 tekstury storage na etap, a jedno wywołanie na wszystkie mipy na Full nie daje zysku wartego osobnej ścieżki (pass ~0,03 ms — sprawdzić pomiarem).
- Tekstura własna (`ScreenEffects`) z widokami per mip, importowana do grafu (wzorzec z `Sky.cpp`).

### 3.2. Historia koloru z mipmapami

- RGBA16F, pełna rozdzielczość, mipy do ~1/64. **rgb** = kolor HDR (przed mgłą, §2.1, przemnożony przez ekspozycję klatki — `historyExposure`, przeliczany przy odczycie), **a** = liniowa głębia tej klatki (z piramidy) — po to, żeby SSGI wykrył dziury w historii (§4.4) bez osobnej tekstury głębi poprzedniej klatki.
- Tworzenie: pass compute zamiast kopii (`copyTexture` nie dopisze głębi): mip 0 z koloru i piramidy, potem mipy: kolor box 2×2 (prefiltr), głębia w alfie — ta sama co w piramidzie (piksel teksel · 2^k), w tym samym passie (dwa wywołania jak przy piramidzie). Mipy tylko przy SSGI (SSR bez SSGI: sam mip 0 jak dziś, chyba że pomiar pokaże zysk z rozmytych odbić — etap 1).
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
- **Rozmyte odbicia SSR z mipów** — zrobione w §18. Opis sprzed zmiany: nie zrobione: SSR ma dziś jeden promień na piksel bez szorstkości (próg gładkości `minSmoothness`), więc mip zależny od szorstkości nie miałby czego rozmywać bez zmiany samego SSR (otwarte sprawy).
- **Układ passów ekranowych**: `ScreenEffects::screenSet` / `screenPipeline` — własny układ (UBO, 8 tekstur bez samplera, sampler liniowy i punktowy z mipami, 4 obrazy storage), pule zestawów per ramka; SSGI używa go jako zestawu 1 obok zestawu klatki (jak mgła).
- **Prepass z alpha clip**: potok z `psShadow` grafu, maska koloru 0 (`PipelineDesc::writeColor`), tylko gdy `prepassAlphaClip_` (SSGI albo `setPrepassAlphaClip` w testach); koszt w scenie leśnej z liśćmi z alpha clip +0,19 ms GPU (benchmark). Materiał testowy `shaders/defaultclip.slang` (domyślny z maską liścia) dla `render_bench --clip-leaves` i testów.
- Piramida: mipy 0–7 (do 1/128) w dwóch wywołaniach; liniowa głębia nieba = 65000 (mieści się w half floatach historii).
## 4. Śledzenie (etap 2): maska widoczności

Technika: horyzonty z maską widoczności (Therrien, Levesque, Gilet, „Screen Space Indirect Lighting with Visibility Bitmask”, 2023). Uzasadnienie wyboru (zadanie): koszt rzędu GTAO, mało szumu przy kilku kierunkach na piksel, a maska ze stałą grubością przepuszcza światło za cienkimi obiektami (słupy, pnie, postacie), które klasyczny horyzont (HBIL) zaciemnia w całości. Z tej samej maski wychodzi AO, więc przy włączonym SSGI **pass GTAO się nie wykonuje**.

### 4.1. Pass `SSGI Trace` (compute, niska rozdzielczość)

| Poziom | Rozdzielczość | Plasterki (kierunki) na piksel | Próbki na stronę plasterka | Iteracje filtra |
|---|---|---|---|---|
| Low | ¼ w każdej osi (1/16 pikseli) | 1 | 6 + 2 dalekie | 1 (historia 12 klatek) |
| Medium | ½ w każdej osi (1/4 pikseli) | 1 | 8 + 2 dalekie | 1 (historia 16 klatek) |
| High | ½ w każdej osi | 2 | 8 + 2 dalekie | 2 (historia 24 klatki) |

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

### 4.7. Co wyszło w etapie 2 (zmiany wobec projektu, po testach obrazem)

Pierwsza wersja śledzenia z §4.1 dawała dobry obraz na otwartej przestrzeni, ale w pokoju oglądanym od środka światło nieba wchodziło prawie tak, jak bez SSGI (podłoga zamkniętego pokoju 0,46 wobec 0,46 bez SSGI w teście `render_tests`). Zmiany, każda sprawdzona testem (`tests/ssgi_test.inl`, widoki debug):

- **Piramida głębi bez minimum.** Teksel mipa *k* to głębia jednego piksela pełnej rozdzielczości (lewy górny w bloku 2^k), a punkt próbki jest odtwarzany dokładnie w tym pikselu. Minimum odczytywane w środku teksela podnosiło punkty nad powierzchnię oglądaną pod ostrym kątem: płaska ziemia zasłaniała sama siebie (widoczność ~0,5 zamiast ~1). Historia koloru trzyma w alfie głębię tego samego piksela, a SSGI czyta ją z tego samego mipa i teksela (bez filtrowania), więc test dziury w historii porównuje to samo miejsce. **Teksel z uv liczony jako `piksel >> k`, nie `uv · floor(rozmiar / 2^k)`** — przy rozmiarach niebędących potęgą dwójki (360 px) drugie trafiało w inny teksel, historia wyglądała na nieważną i zasłaniacze dostawały niebo (główny przeciek w zamkniętym pokoju).
- **Dalekie próbki.** Po `steps` próbkach w promieniu dwie dalsze: w 2–3× promienia i **na krawędzi ekranu** (ostatnie, co ekran pokazuje w tym kierunku: ściana, sufit, niebo). Próbki dalsze niż promień (w pikselach albo w metrach) zasłaniają jak klasyczny horyzont — wszystko od siebie do płaszczyzny stycznej — bo daleko ekran pokazuje duże powierzchnie, a kilka próbek ze stałą grubością zostawiało między sobą szczeliny, przez które wchodziło niebo. Bliskie próbki zostają przy grubości (światło za cienkimi obiektami: test słupka −2…−10% jasności ściany za nim). Grubość rośnie z odległością od piksela (`max(grubość, 0,3 · odległość)`).
- **Kierunki, których ekran nie pokazuje.** W plasterku promienie między kierunkiem do kamery a kierunkiem do ostatniego widzianego punktu wychodzą z kadru *przed* tym, co ekran pokazuje (np. sufit nad kamerą). Nie są ani zasłonięte, ani otwarte: dostają **średnie światło tego, co znane** (otwarte niebo + światło zasłaniaczy z historii, ważone kątem bryłowym). W zamkniętym pokoju to ciemne ściany, na otwartej przestrzeni mieszanka nieba i oświetlonej ziemi (próba z „niebo × otwartość” przyciemniała ścianę w cieniu na otwartym terenie o 40%, bo jasna ziemia przed nią liczyła się jako „zasłonięte”). Do widoczności (AO) te kierunki wchodzą z otwartością znanej części.
- **Zasłaniacz bez ważnej historii** (dziura, brzeg ekranu) dostaje tę samą średnią i liczy się w niej jako ciemny — niebo w tym miejscu było drugim przeciekiem w pokoju. **Wyjątek: pierwsza klatka po cięciu** (brak jakiejkolwiek historii koloru): zasłaniacze dostają fallback, więc klatka wygląda jak bez SSGI, a potem SSGI dochodzi do swojego wyniku (w zamkniętym pokoju w ~20–40 klatek; bez tego wyjątku pierwsza klatka wnętrza była prawie czarna).
- **Wynik testów** (Full, 640×360): pokój z oknem — kąt podłogi 0,32 (niebo 0,46), przy plamie słońca 1,0, podłoga przy czerwonej ścianie r/g 2,05 (niebo 0,81); zamknięty pokój 0,04 (niebo 0,46); świecące pudełko oświetla podłogę obok (0,99 wobec 0,03 zgaszone), jasność po 60 i 120 klatkach ta sama; otwarta przestrzeń: ziemia 0,93 (niebo 0,89), ściana w cieniu 0,80 (0,66: odbicie od oświetlonej ziemi), słupek przed ścianą −9%; obrót kamery: największa zmiana między klatkami 0,004 (bez SSGI 0,004).
- **Mała, bardzo jasna emisja** (świecące pudełko 0,6 m w ciemnym pokoju) daje plamy i koliste smugi: kilka próbek na piksel trafia ją rzadko, a odszumianie rozmywa szum w niskich częstotliwościach. To ograniczenie metody ekranowej — małe źródła światła powinny mieć światło punktowe (podręcznik, otwarte sprawy).

## 5. Odszumianie i upsampling (etap 3)

### 5.1. Akumulacja czasowa (`SSGI Temporal`, niska rozdzielczość)

- Historia SH osobna od historii koloru: zestawy A / B / C w dwóch kopiach (ping-pong), trwałe per cel.
- Reprojekcja z wektorów ruchu (pełna rozdzielczość, w pikselu, który teksel niskiej rozdzielczości trzyma: lewy górny bloku — `meScreenBilinearLow`, §15), 4 teksele historii z wagami biliniowymi × `meHistoryWeight` (głębia z B.w, normalna z C). Suma wag ~0 → odrzucenie (długość historii 0).
- Długość historii per piksel (C.b, do `maxHistory`: Low 12, Medium 16, High 24 klatek): `α = max(1 / (długość + 1), 1 / maxHistory)` — świeżo odsłonięte dochodzą szybko.
- Anti-lag i wariancja: §16 (zastępuje szybką historię i history fix opisane niżej). ~~Ograniczenie historii do zakresu sąsiedztwa surowego wyniku~~ — wycofane po atrium (§15: pełzające plamy, przyciemnianie). Zamiast niego (do §16) **szybka historia** luminancji (C.a, 2 klatki, wejście: surowa luminancja uśredniona na płaszczyźnie piksela, 4 próbki z koła ~3 tekseli): gdy długa historia odbiega od szybkiej o więcej niż `k ·` szum szybkiej + 5%, długa jest liczona jako krótsza (bez przycinania). Młoda historia (< 8 klatek) dostaje zamiast własnej próbki szerokie zebranie surowych próbek z tej samej powierzchni (*history fix*). Historia jest przeliczana o zmianę przed-ekspozycji.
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

**Zrobione (etap 4):** `meIndirectDiffuseVisibility(positionWS, normalWS, out visibility)` (widoczność −1, gdy światło przyszło z nieba — wtedy wywołujący stosuje AO jak dotąd) i `meIndirectDiffuse(positionWS, normalWS)` (z AO w gałęzi nieba). Luminancja z liniowej ewaluacji L1 (`0,282 · L0 + ⅔ · 0,489 · L1·n`, obcięta do ≥ 0); dla równomiernego nieba nad półsferą daje dokładnie radiancję nieba, a test otwartej przestrzeni wypada 0,93 wobec 0,89 bez SSGI (ziemia) — rekonstrukcja nieliniowa (Hazel) nie była potrzebna. Chrominancja jako ułamek L0 luminancji. Specular occlusion: wzór Lagarde'a z widoczności SSGI; opcjonalne przyciemnienie światła bezpośredniego (`AmbientOcclusion.directLightingStrength`) też z niej. Węzeł Shader Graph i VFX Graph „Indirect Light” (`input.indirectlight`: Color, Visibility) i wejście silnika `ambient.indirect`.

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
| SSGI historia A, B, C × 2 | RGBA16F (C: normalna, długość historii, drugi moment luminancji — §16; było RGBA8) | ½ | 24,9 MB | tak |
| SSGI wynik A, B (po filtrze) | RGBA16F | ½ | 8,3 MB | tak (czytają materiały) |
| Wektory ruchu (bez TAA) | RG16F | pełna | 8,3 MB | z puli grafu |

High razem ≈ 74 MB (z czego 16,6 MB historia SSR była już dziś); Low (¼) ≈ 40 MB (piramida i historia koloru zostają w pełnej rozdzielczości).

## 9. Gdzie mieszka kod

**W `me.render.universal`, jako osobna klasa `ScreenSpaceGI`** (`src/ScreenSpaceGI.*`, `shaders/ssgi.slang`, `shaders/lib/me_ssgi.slang`) obok `ScreenEffects` (wspólna infrastruktura), nie w `ScreenEffects` i nie w osobnym pakiecie:
- osobna klasa, bo SSGI ma własny stan per cel (historia SH), własny układ zestawu (kilka wyjść storage na pass, §1) i jest wyłączalne bez śladu w klatce (zero passów, gdy wyłączone) — `ScreenEffects` zostaje przy infrastrukturze i dotychczasowych efektach;
- nie osobny pakiet / `RendererFeature`, bo (1) wynik czyta biblioteka shaderów (`me_lighting.slang`), z którą kompilują się materiały projektów — pakiet nie wstrzyknie kodu do `meShadeLit` bez rekompilacji materiałów, (2) potrzebuje wiązań zestawu 0 i pól `MEFrame`, (3) musi siedzieć w środku klatki (między prepassem i opaque, z wektorami ruchu przeniesionymi przed opaque), czego punkty wstrzykiwania `RendererFeature` (`BeforeOpaque` jest przed prepassem) nie dają. To ten sam powód, dla którego GI na sondach było w pakiecie renderera.
- Punkty rozszerzeń wystarczają dla **źródeł** światła: rozszerzenie, które rysuje w prepassie i opaque (teren), jest w SSGI automatycznie; przyszłe GI w świecie podłącza się w `meIndirectFallback`.

## 10. Poziomy renderera

| | Full | Compat (Vulkan 1.1+) | WebGPU |
|---|---|---|---|
| Piramida głębi, historia z mipami | pełne | pełne | pełne (widok samplowany mipa poprzedniego, storage tylko do zapisu) |
| SSGI | jak w ustawieniach | najwyżej Medium (`tierLimits`: `ssgiQuality ≤ 2`; pomiar w benchmarku) | jak Compat (poziom Compat; storage RGBA16F i RGBA8 w rdzeniu WebGPU, 3 obrazy storage na pass) |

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

- **Wektory ruchu obiektów w próbkach SSGI / SSR.** Kolor próbki jest brany z historii przez `prevViewProj` (punkt statyczny); dla ruchomego obiektu w próbce kolor jest przesunięty o jego ruch z jednej klatki. Propozycja, jeśli będzie widać: odczyt wektora ruchu w uv próbki (jeden odczyt więcej na próbkę).
- **Wariant B upsamplingu (osobny pass do pełnej rozdzielczości) nie był zmierzony.** Wariant A (odczyt w materiale: 4 teksele × 3 tekstury) kosztuje w passie opaque tyle, ile różnica czasu `Opaque` z SSGI i bez (benchmark); wariant B wymagałby 33 MB tekstur pełnej rozdzielczości i dawałby złe wartości na krawędziach MSAA i przy overdraw (§2.3, §3.6). Propozycja: zmierzyć, gdy powstanie scena z dużym overdraw nieprzezroczystych, w której odczyt w materiale byłby wielokrotny.
- **Pełne L1 RGB (12 wartości) nie było porównane** z wariantem luminancja L1 + chrominancja L0. Kolorowe odbicie (czerwona ściana → podłoga r/g 2,05) działa z L0 chrominancji; różnica byłaby widoczna tylko przy dwóch silnie różnokolorowych źródłach z różnych stron jednej powierzchni. Propozycja: dodatkowa tekstura RGBA16F (Co, Cg L1) za flagą jakości, porównanie obrazem.
- ~~**SH w kierunku odbicia dla szorstkich powierzchni**~~ — zrobione w §18 (dla wszystkich chropowatości, według widoczności). Opis sprzed zmiany: nie zrobione; dziś odbicia otoczenia to cubemapa nieba przyciemniona widocznością (specular occlusion). Propozycja: dla szorstkości > 0,6 mieszać niebo z `meSsgiIrradiance(sh, chroma, r)`.
- **Małe, bardzo jasne źródła światła na ekranie** (świecący obiekt 0,6 m w ciemnym pokoju): koliste smugi były w dużej części lukami w odległościach próbek (§15, pkt 1, poprawione); zostaje większy szum przy takich źródłach. Propozycja: próbkowanie ważone (więcej kierunków w stronę jasnych pikseli historii — np. lista najjaśniejszych tekseli mipa 5) albo ograniczenie luminancji pojedynczej próbki względem średniej sąsiedztwa przed akumulacją.
- **Kierunki, których ekran nie pokazuje**, dostają fallback × otwartość znanych kierunków (§16; wcześniej średnie światło tego, co ekran pokazuje, §4.7). To przybliżenie: kamera patrząca z ciemnego wnętrza na jasny wylot jaskini dostaje w głębi za dużo światła. Właściwe rozwiązanie: GI w przestrzeni świata podpięte w `meIndirectFallback` (np. radiance cascades) i używane także dla tych kierunków.
- **Rozmyte odbicia SSR z mipów historii** — nie zrobione (SSR ma jeden promień bez szorstkości, §3.7).
- ~~**Próg anti-lag (§5.1, §15).**~~ Zrobione w §16 (wariancja czasowa z drugiego momentu). Opis sprzed zmiany: Przy `k = 1` (szum szybkiej historii + 5%) różnica dwóch zaszumionych historii przekracza próg z samego szumu w części pikseli — długa historia jest wtedy krótsza niż mogłaby, a history fix pracuje częściej (koszt `SSGI Temporal` ~0,14–0,24 ms zamiast ~0,07 przed atrium). Próg z szumem obu historii × 2–3 usuwał fałszywe alarmy, ale pokój po przejściu obiektu dochodził do równowagi 3× wolniej (pętla odbić). Propozycja: wariancja czasowa per piksel (drugi moment w historii, osobny kanał) zamiast przestrzennej, wtedy próg może być ciasny i rzadko fałszywy.
- **Test GTAO w `render_tests`** (`lum(ao, contact) < lum(plain, contact) − 0.01`) nie przechodzi od co najmniej 16.11 (przed tym zadaniem, `build\val.log`): GTAO przy wysokim pudełku nie przyciemnia punktu kontaktu w scenie testowej. Nie badane w tym zadaniu (SSGI zastępuje GTAO, gdy jest włączone); propozycja: sprawdzić punkt testu (czy leży w cieniu słońca, gdzie ambient jest jedynym światłem) i promień GTAO.

## 14. Co wyszło w etapach 5–6

- **Ustawienia:** efekt środowiska `ssgi` (*Screen Space GI*: enabled, intensity, radius 3 m, thickness 0,5 m, bounce 1, fallbackIntensity 1), `QualityLevel::ssgiQuality` (domyślne poziomy: Low 1, Medium 2, High / Ultra 3), nadpisanie gracza `GraphicsSettings.ScreenSpaceGI` (C#, `withQualityOverrides` w kliencie i widoku gry edytora). Volume'y w C# zmieniają parametry tekstowo (`"ssgi.intensity"`) jak każdy efekt.
- **Poziomy renderera:** Compat i WebGPU najwyżej Medium (`tierLimits`), pomiar w benchmarku: same passy SSGI ~0,4–0,5 ms na obu; na Compat dochodzi prepass (którego tam bez SSGI nie ma). Wszystkie passy to compute z RGBA16F / RGBA8 / R32F, najwyżej 3 obrazy storage na pass — rdzeń WebGPU.
- **Budżety:** w etapie 6 spełnione na RTX 3070 (High +0,56…0,93 ms, Medium +0,40…0,53, Low +0,08…0,27, netto z GTAO); po poprawkach z §15 High +0,63…1,09, Medium +0,47…0,70, Low +0,12…0,31 — budżety Medium i High skorygowane do 0,7 i 1,1 ms (uzasadnienie: [ssgi-benchmark.md](ssgi-benchmark.md), „Poprawki po atrium”). Bez SSGI koszt klatki w szumie wobec stanu po usunięciu GI.
- **`MEFrame::reserved0`:** zawsze 0, na miejscu dawnego `gi0` — shadery skompilowane z biblioteką z czasu GI na sondach (np. efekty VFX skompilowane tego dnia) czytały tam flagę „GI włączone” i próbkowały sondy z tekstur SSGI (+0,31 ms w passie przezroczystych w scenie `vfx`).
- **Scena w MultiShowcase:** mapa Atrium (portal z Laboratorium) z cyklem dnia i przełącznikami SSGI wł. / wył. i jakości — dodana później; pokazała błędy opisane w §15. **Nie zrobione w tym zadaniu:** test trybu gry z dwoma klientami na różnych backendach (zrobione: `build.bat test` z autotestem edytora, `render_tests` / `webgpu_tests` na Full, Compat i WebGPU, `render_bench` na trzech backendach).

## 15. Poprawki po atrium (MultiShowcase)

Scena atrium w MultiShowcase (pokój z czerwoną i zieloną ścianą, okna, świetlik, cykl dnia, postać z kamerą z trzeciej osoby) pokazała to, czego testy obrazem nie łapały: **wiry i okręgi na podłodze, miganie przy chodzeniu, plamy „dymu”, smugi przy obracaniu kamery, ciemną aureolę na ścianie za postacią**. Testy z etapów 2–6 miały kamerę nieruchomą, równo oświetlone pokoje i nic, co się rusza. Błędy były w samym śledzeniu i w akumulacji, nie w scenie. Nowe testy (`testScreenSpaceGIStability` w `tests/ssgi_test.inl`, `render_tests --ssgi-only` puszcza same testy SSGI) odtwarzają warunki gry: TAA, automatyczną ekspozycję, pokój oświetlony małymi plamami słońca, przesuwające się obiekty (z wektorami ruchu i bez, jak animowana postać), kamerę krążącą po pokoju i samo atrium z kamerą gry.

**Przyczyny (od najważniejszej):**

1. **Luki w odległościach próbek → okręgi.** Bliskie próbki pokrywały ekran do promienia (≤ 128 px w 1080p przy połowie rozdzielczości), pierwsza daleka próbka leżała zawsze w 2–3 promieniach, druga przy krawędzi ekranu. Tego, co leżało między promieniem a 2 promieniami albo dalej niż 3, nie widział żaden punkt. Jasna plama słońca albo ciemny obiekt w dokładnie tej odległości od punktu podłogi dawał mu światło lub cień, bliżej i dalej nie — **pierścienie wokół każdej jasnej plamy i każdego obiektu**, przesuwające się i migające, gdy coś się rusza. Teraz pierwsza daleka próbka leży gdziekolwiek między promieniem a krawędzią ekranu (równomiernie w logarytmie odległości, co klatkę gdzie indziej); akumulacja uśrednia cały zakres.
2. **Daleka próbka jako horyzont → aureole i okręgi wokół obiektów.** Każda próbka dalej niż promień (w metrach) i każda daleka próbka zamykała całą półsferę poniżej siebie jak klasyczny horyzont, także gdy trafiła w postać stojącą kilka metrów przed ścianą (wielka ciemna plama na ścianie za postacią). Teraz horyzontem jest tylko daleka próbka, która trafiła w **dużą powierzchnię**: ekran obok niej (w poprzek kierunku, w odległości jednej trzeciej jej odległości) ma podobną głębię. Postać czy słup przesłania tylko tyle, ile wynika z grubości.
3. **Clamp historii do sąsiedztwa surowego wyniku → pełzające plamy.** Przy kilku próbkach na piksel zakres sąsiedztwa skacze od piksela do piksela; przycięta do niego historia (i skracana przy dużym przycięciu) robiła się „dymem”, który przy ruchu pełzał. Do tego clamp do zaszumionego, skośnego rozkładu (rzadkie jasne próbki z plam słońca) przyciemniał wynik. Teraz (§5.1) historii nic nie przycina: obok długiej historii luminancji jest **szybka historia** (2 klatki) uśrednionego przestrzennie surowego wyniku (4 próbki z małego koła na tej samej płaszczyźnie); gdy długa odbiega od szybkiej o więcej niż jej szum (+5%), długa jest liczona jako krótsza (szybciej przyjmuje nowe próbki). Młoda historia (odsłonięty fragment, po cięciu, po zmianie światła) pokazuje **szerokie zebranie** surowych próbek z tej samej powierzchni (8 próbek na kole o promieniu 2% wysokości, obrót losowy na kafel 4×4 tekseli — spójne odczyty), znikające do 8 klatek historii.
4. **Teksel niskiej rozdzielczości w złym miejscu → dryf i smugi.** Teksel `t` niskiej rozdzielczości trzyma piksel `t·2` (lewy górny bloku), a akumulacja i odczyt w materiale traktowały go jak środek bloku. Każda reprojekcja przesuwała historię o ćwierć teksela; przy lekko ruchomej kamerze z trzeciej osoby powtarzane co klatkę dawało smugi. `meScreenBilinearLow` (biblioteka `me_screen`) liczy wagi dla właściwych pozycji.
5. **Światło nieba w kierunkach za krawędzią ekranu.** Punkty przy górnej krawędzi (ściany pod sufitem) i podłoga przy dolnych rogach widziały w części kierunków tylko „nic” — dostawały niebo: niebieski pas przesuwający się z kamerą i niebieska mgiełka w rogach. Teraz za ostatnią widzianą powierzchnią (gdy nie było nią niebo) kierunki są nieznane i biorą średnie światło znanych; gdy prawie nic nie wiadomo — światło tego, co ekran pokazuje wokół (najgrubszy mip historii koloru, filtrowany), nie niebo.
6. **Pętla odbić a reakcja.** Odbite światło idzie przez obraz poprzedniej klatki, więc z długą historią (24 klatki) przy białych ścianach (wzmocnienie pętli ~0,7) pokój dochodził do nowego światła sekundami. Szybka historia (pkt 3) skraca to do ~30 klatek (zamknięcie okna: 27–30 klatek do 2/255 od wyniku końcowego, wcześniej ponad 60).
7. **Drobne:** historia SSGI jest w jednostkach przed-ekspozycji swojej klatki — teraz przeliczana przy zmianie ekspozycji; cel nierysowany dłużej niż 0,5 s (np. Game view edytora za inną kartą) liczy się jako cięcie kamery (historie TAA, ruchu i SSGI za stare do reprojekcji); Medium ma dwa przejścia filtra (jak High) — na Compat / WebGPU (najwyżej Medium) szum przy nieruchomej kamerze spadł z 0,37% do 0,12–0,17% pikseli zmieniających się o > 4/255 (Full 0,09%).

**Wyniki testów (Full, RTX 3070, stary kod → nowy):** zmiana obrazu 20 klatek po przejściu dwóch skrzyń 0,060 → 0,015; zamknięcie okna: > 60 → 27 klatek; szum przy nieruchomej kamerze 0,18% → 0,09% pikseli; struktura podłogi atrium (średnia 9×9 wobec 61×61) 0,017 → 0,010 (bez SSGI 0,002; reszta to drobne ziarno światła). Pokoje po zbiegnięciu są ciemniejsze niż w testach etapów 2–6 (róg pokoju z oknem 0,32 → 0,17, zamknięty pokój 0,044 → 0,008): stare liczby były mierzone po 40 klatkach, kiedy wynik jeszcze schodził z jasnej pierwszej klatki (bez szybkiej historii zamknięty pokój po 40 klatkach: 0,23).

## 16. Przebudowa śledzenia i odszumiania (szum w ciemnych miejscach, brud, czarne obszary w ruchu)

Po §15 SSGI dalej dawało **silny szum w ciemnych miejscach**, „brudny” obraz z **nieregularnymi plamami** i **czarne obszary przy ruchu kamerą**. Przyczyny były w podstawach algorytmu, nie w parametrach; kolejne heurystyki z §4.7 i §15 je maskowały. Zmiany (wszystkie w `shaders/ssgi.slang`, `me_lighting.slang`, `ScreenSpaceGI.cpp`):

1. **Czarne obszary w ruchu — walidacja historii na grubym mipie.** Test dziury w historii porównywał głębię próbki z alfą historii koloru *na tym samym mipie co próbka*, a alfa mipa to głębia jednego (lewego górnego) piksela bloku 2^k. Przy nieruchomej kamerze blok pokrywał się dokładnie z pikselem próbki (zgodność idealna), ale po ruchu kamery reprojekcja trafiała w inny piksel bloku i na nierównych i skośnych powierzchniach prawie każda daleka próbka wyglądała na „dziurę”. Dziury liczyły się jako **ciemne** w średnim znanym świetle (§4.7), więc w ruchu wszystko ciemniało, plamami zależnymi od siatki bloków. Teraz głębię historii czyta się zawsze z **mipa 0 w dokładnym pikselu** reprojekcji (ważna niezależnie od ruchu), a dziury dostają średnie światło ważnych zasłaniaczy (nie liczą się jako ciemne), przy braku takich — fallback w stronę normalnej × otwartość.
2. **Plamy pełzające z kamerą — punktowy odczyt grubego mipa światła.** Światło próbki było brane `Load` z mipa do 6 (blok 64×64 px) — skok wartości, gdy obraz przesuwa się o blok. Teraz `SampleLevel` (filtrowane, trilinearnie) z mipa `log2(odległość) − 4`.
3. **Szum w ciemnych miejscach — waga luminancji w filtrze względem wartości piksela.** Tolerancja luminancji w à-trous była proporcjonalna do luminancji środka, więc w ciemnych miejscach (tam, gdzie szum jest największy względem sygnału) była prawie zerowa i filtr nic nie wygładzał. Teraz, jak w SVGF, tolerancja to `4 · σ` luminancji: σ z **wariancji czasowej** (drugi moment luminancji w historii, kanał C.a) albo, przy młodej historii (< 4 klatki), z rozrzutu 9 próbek filtra.
4. **„Brud” i nieregularne kształty — anti-lag i history fix.** Szybka historia z 2 klatek i próg z szumu 4 próbek przestrzennych (§15 pkt 3) w ciemnych pomieszczeniach (rzadkie jasne próbki z plam słońca) uruchamiały anti-lag z samego szumu: długa historia była stale skracana do ~2 klatek, a młoda historia dostawała szerokie zebranie 8 próbek z koła obróconego **na kafel 4×4** — stąd plamy o kształcie kafli i kół. Teraz anti-lag porównuje historię ze średnią surowej luminancji z 3×3 próbek (co 2 teksele, na płaszczyźnie piksela), a próg to `3 · σ_czasowa / √wagi + 10%`: σ z historii zawiera rzadkie jasne próbki, więc ich brak w sąsiedztwie nie jest „zmianą światła”. Działa od 4 klatek historii. History fix usunięty — młodą historię wygładza filtr (wariancja przestrzenna, pkt 3).
5. **Szczeliny między próbkami — niebo przez ściany.** Przy stałej grubości kilka próbek na dużej powierzchni (ściana, sufit) zasłaniało tylko wąskie przedziały kątów, a niebo wchodziło szczelinami między nimi — losowo co klatkę, czyli szum. Heurystyka „daleka próbka na dużej powierzchni = horyzont” (§15 pkt 2) zamykała to tylko dla 2 próbek. Teraz: próbka leżąca **na tej samej powierzchni co poprzednia** (różnica głębi < grubość + 5% głębi) zasłania także wszystkie kąty między nimi (powierzchnia między nimi). Duże powierzchnie zamykają półsferę bez szczelin, cienkie obiekty przed tłem dalej przepuszczają światło za sobą. Dalekie próbki (2 na stronę) są rozłożone warstwowo w logarytmie odległości między promieniem a `max(2 × promień, ½ wysokości ekranu)` i traktowane jak bliskie (bez specjalnego horyzontu i bez sprawdzania sąsiadów: −2 odczyty głębi na próbkę).
6. **Kierunki poza kadrem.** Zamiast „średniego znanego światła” (zależnego od tego, czy ostatnia próbka na brzegu ekranu trafiła w niebo — przeskok przy małym ruchu kamery) kierunki, w których marsz wyszedł z ekranu przed swoim zasięgiem, biorą **fallback × otwartość** znanych kierunków. Wnętrze zostaje ciemne przy brzegach (otwartość ≈ 0), teren dostaje niebo, a wynik zmienia się płynnie.
7. **Ujemne SH → czarne punkty.** Luminancja L1 ewaluowana dla normalnej odwróconej od światła dawała wartości ujemne, obcinane do zera (krawędzie upsamplingu, normal mapy, zaszumione ciemne narożniki). `meSsgiIrradiance` skraca L1 do `0,866 · L0` — wtedy splot z kosinusem jest nieujemny dla każdej normalnej.
8. **Skorelowany szum.** Kąt plasterka i przesunięcie próbek brały szum IGN z dwóch przesunięć tego samego wzoru — to praktycznie ta sama liczba (IGN z przesunięciem to przesunięta kopia), więc kierunek i odległości zmieniały się razem i odciskały jeden wzór. Odległości mają teraz osobny szum (hash PCG).

Parametry: anti-lag `k = 3`, tolerancja luminancji filtra `4 σ`, zasięg dalekich próbek ½ wysokości ekranu (`ScreenSpaceGI.cpp`); Low ma teraz 2 kroki filtra (jak Medium i High). Kanał C.a historii: drugi moment luminancji zamiast szybkiej historii. Testy obrazem z §15 (`render_tests --ssgi-only`) i pomiary w `ssgi-benchmark.md` trzeba powtórzyć na tej wersji — liczby w §4.7 i §15 dotyczą poprzedniego kodu.

### 16.1. Ruchome obiekty (smuga za postacią)

Za idącą postacią na ziemi zostawała ciemna smuga (najlepiej widoczna w jej cieniu, gdzie ziemię oświetla tylko światło pośrednie). Postać zasłania część półsfery punktów ziemi wokół siebie, a ziemia się nie rusza, więc nic nie odrzucało jej historii: zasłonięcie z miejsc, gdzie postać była, wygasało przez całą długość historii (16–24 klatki). Anti-lag tego nie łapie, bo zmiana jest rzędu szumu.

- **Śledzenie** czyta wektor ruchu w pikselu każdej próbki, która zasłania nowe sektory. Gdy różni się od ruchu samej kamery (`meScreenPrevUv` punktu statycznego) o > 1 px, próbka leży na ruchomym obiekcie: światło bierze z miejsca, gdzie obiekt był w poprzedniej klatce (z wektora ruchu — wcześniej z miejsca punktu statycznego, czyli z tła za obiektem), bez testu dziury po głębi. Gdy ruchome obiekty zasłaniają > 1% półsfery, piksel jest oznaczony (ujemna głębia w surowym B).
- **Akumulacja:** oznaczony piksel ma historię najwyżej 4 klatki; po ostatnim oznaczeniu limit wraca do pełnej długości liniowo przez 8 klatek. Licznik klatek jest w C.b nad długością historii (`długość + 64 · klatki`, odczyt `meSsgiHistoryFrames`). Punkty, które postać przestała zasłaniać, odzyskują jasność w kilka klatek.
- Próg anti-lag: 5% (było 10%) poza 3 σ.
- Wektory ruchu obiektów powstają tylko dla encji, których transform się zmienił (siatki ze skinningiem rysowane z bieżącej pozy, ruch kończyn w miejscu nie daje wektorów). Postać animowana w miejscu nie jest więc „ruchoma” dla SSGI — jej machanie rękami wygasa jak dotąd, w długości historii.

### 16.2. Pojedyncze jasne piksele (słońce częściowo zakryte)

Gdy słońce jest częściowo zakryte, automatyczna ekspozycja rozjaśnia obraz, a nieliczne plamy słońca w historii koloru stają się bardzo jasnymi, rzadko trafianymi próbkami. Anti-lag (§16 pkt 4) liczył taką próbkę w średniej 3×3 sąsiadów jako zmianę światła: skracał im historie, więc jasna próbka była pokazywana prawie w całości — pojedyncze jasne piksele i plamki wokół nich.

- Średnia surowych próbek w anti-lag bierze każdą próbkę najwyżej do `średnia historii + 8 σ + 50%` (σ: odchylenie czasowe z drugiego momentu). Prawdziwa zmiana światła podnosi wszystkie próbki, więc dalej przekracza próg; jedna jasna próbka już nie.
- Gdy anti-lag nie widzi zmiany, sama surowa próbka piksela jest przycinana do tego samego progu (luminancja SH i chrominancja proporcjonalnie; drugi moment z przyciętej). Próg jest szeroki, bo rzadkie jasne próbki należą do prawdziwego rozkładu: zbyt ciasne przycinanie przyciemniało pokoje oświetlone plamami słońca (§15 pkt 3). Działa od 4 klatek historii; młodszą wygładza filtr.

## 17. SSR: marsz po ekranie (poprawka)

SSR (`screenfx.slang: csSSR`, pół rozdzielczości) dawało odbicia prawie tylko przy patrzeniu z góry. Dwa błędy:

1. **Odwrócony znak wygaszania.** Zaufanie było mnożone przez `saturate(-dot(v, r) · 4 + 1)`, co wygaszało promienie biegnące *od* kamery (każde odbicie podłogi oglądanej z boku), a zostawiało te *do* kamery (patrzenie z góry). Teraz wygaszane są promienie wracające w stronę kamery (`dot(v, r) < −0,17`, zero przy −0,5): pokazują to, co za kamerą, poza ekranem.
2. **Marsz.** 40 kroków było rozłożonych na cały promień w świecie (60 m), w większości poza ekranem, a trafienie wymagało, żeby sam krok wylądował do 0,4 m za powierzchnią — długie promienie przeskakiwały wszystko. Teraz promień jest przycinany do płaszczyzny bliskiej i do ekranu, kroki (8–48, mniej więcej co 4 px) leżą tylko na widocznym odcinku, trafienie to przejście promienia zza powierzchni (przed → za), dopracowane bisekcją (5 kroków) i przyjęte, gdy w tym miejscu promień jest za powierzchnią najwyżej o grubość (+2% głębi); inaczej przeszedł za obiektem i idzie dalej. Odrzucane są trafienia w tył powierzchni (normalna w kierunku promienia), wygaszanie przy brzegu ekranu liczone jest w punkcie trafienia, a zanik z odległością z przebytej drogi.

Ograniczenia w tej wersji: jeden promień lustrzany, bez rozmycia według chropowatości, materiał mieszał SSR z odbiciem nieba od gładkości `minSmoothness` (domyślnie 0,6; domyślny materiał ma 0,25, więc SSR go nie dotyczył) — zmienione w §18.

## 18. Odbicia otoczenia: SSGI w kierunku odbicia i SSR według chropowatości

Każda powierzchnia odbija otoczenie (Fresnel: ~4% na wprost dla niemetali, do 100% pod ostrym kątem), chropowatość tylko je rozmywa. Dotąd jedynym źródłem tego odbicia poza SSR było niebo (cubemapa), więc wnętrza odbijały niebo, przyciemnione widocznością SSGI, a SSR działało od gładkości 0,6 jako ostre lustro.

**1. Otoczenie z SSGI (`me_lighting.slang: meShadeLit`).** Przy włączonym SSGI materiał bierze harmoniki SSGI raz (`meSsgiSample`) i liczy z nich i światło rozproszone (jak dotąd), i światło otoczenia w kierunku odbicia `r`: `meSsgiReflection(sh, chroma, r, α)` — ewaluacja SH przez płat o współczynniku pasma 1 od 1 (lustro: sama radiancja) do 2/3 (płat kosinusowy) wraz z chropowatością α (`meSsgiEvaluate`, L1 skracane, żeby wynik był ≥ 0 w każdym kierunku). Odbicie otoczenia: `otoczenie_SSGI · (1 − widoczność) + niebo · specularOcclusion(N·V, widoczność, chropowatość)` — zamknięte otoczenie (pokój) odbija światło pokoju, otwarte (teren) ostrą cubemapę nieba. Dawne mnożenie odbić przez specular occlusion na końcu zniknęło (byłoby podwójne). Działa jak tania sonda odbić „na żywo” z tego, co na ekranie; bez szczegółów (L1).

**2. SSR według chropowatości.** Pass SSR nie zna chropowatości (prepass nie ma materiału), więc nie zapisuje już koloru, tylko **miejsce trafienia** w obrazie poprzedniej klatki (uv), **ślad stożka** (`odległość · ogniskowa_px / (głębia_odbiornika + odległość)`: tyle pikseli ma stożek o tangensie połówkowego kąta 1 w obrazie lustrzanym) i zaufanie. Materiał (`meReflectionsResolve`) bierze 4 teksele SSR wokół piksela i dla każdego czyta historię koloru (z mipami; **nowe wiązanie 24** zestawu klatki, `MEFrame::ssr.z` = stosunek ekspozycji, `.w` = ostatni mip) z mipa `log2(ślad · α)` (tangens stożka ≈ α GGX), ważąc biliniowo × zaufanie. Gładkie powierzchnie dostają ostre odbicie, chropowate rozmyte; przejście od `minSmoothness` (domyślnie teraz **0,2**, było 0,6) w przedziale 0,15.

- Historia koloru ma teraz mipy także przy samym SSR (wcześniej kopia mip 0; ~0,07 ms więcej w 1080p, `ssgi-benchmark.md`, etap 1), a piramida głębi jest budowana, gdy SSR albo SSGI jest włączone. SSR zaczyna działać od klatki, w której historia ma mipy.
- Stosunek ekspozycji jest zapamiętywany w passie SSR (`ScreenEffects::reflectionsExposureRatio`), bo dane klatki są wypełniane po nagraniu nowej historii.
- Pass Opaque czyta historię koloru w grafie (`reflectionHistoryTexture`), więc zapis nowej historii po nim czeka na odczyt.
- Ograniczenia: rozmycie z mipów to przybliżenie stożka (mipy uśredniają też przez krawędzie obiektów); promień jest jeden, w kierunku lustrzanym, więc chropowata powierzchnia, której promień lustrzany nie trafił, nie ma SSR (bierze warstwę 1). Sondy odbić (reflection probes) — osobne zadanie.

### 18.1. Rozciągnięte cienkie obiekty w odbiciach

Odbicie miecza ciągnęło się pod nim w pasy: trafienie było przyjmowane, gdy promień przechodził za obiektem najwyżej o grubość (0,4 m), więc promienie z podłogi mijające miecz od tyłu „trafiały” go. Teraz po bisekcji SSR sprawdza, czy między ostatnim punktem przed i pierwszym za buforem głębi głębia skacze (krawędź bliższego obiektu: punkt przed widzi coś dużo dalej). Na krawędzi trafienie wymaga, żeby promień dosięgnął głębi obiektu w ostatnim przedziale bisekcji (+ do 5 cm i 1% głębi); grubość działa tylko na jednej powierzchni bez skoku (zmiana głębi powierzchni z piksela na piksel pod ostrym kątem). Promień, który minął obiekt od tyłu, idzie dalej. Cienkie obiekty mogą mieć w odbiciu dziury tam, gdzie promień wchodzi w ich niewidoczną stronę — mniejsze zło niż smugi.

