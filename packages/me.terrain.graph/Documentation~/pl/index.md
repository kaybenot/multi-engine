# Graf terenu

Tereny generowane grafami node'ów: szum, kształty, matematyka, filtry i erozja połączone w pliku `.terraingraph`. Graf tworzy wysokości **generated** terenu i nazwane **maski** (gdzie płynie woda, gdzie leżą osady, gdzie jest stromo), z których korzystają reguły materiału terenu. Rzeźbienie, malowanie, dziury i Terrain Volumes zostają na wierzchu przy każdym ponownym generowaniu (zobacz paczkę Terrain: *Od grafu do gotowego terenu*).

Paczka działa tylko w edytorze i jest opcjonalna: wyłącz ją (Package Manager), a tereny zachowają wysokości i maski z ostatniego generowania; gra nigdy jej nie zawiera.

## Praca z grafem

1. Create → **Terrain Graph** w panelu Project (nowy graf: szum fBm podłączony do Height Output). Podwójne kliknięcie go otwiera.
2. Zbuduj graf. Każdy node pokazuje miniaturę wyniku; zaznaczony node jest większy w **Widoku 2D** (wysokości z cieniowaniem rzeźby, maski w szarości). Podglądy liczą się w osobnym wątku, w niskiej rozdzielczości, chwilę po ostatniej zmianie, i tylko dla zmienionego node'a i tego, co za nim.
3. Wybierz teren, dla którego liczą się podglądy (pasek narzędzi: zaznaczony teren, inny teren albo 1 km wokół początku układu bez terenu). **Podgląd na żywo** pokazuje wynik na tym terenie w scenie, nic nie zapisując.
4. **Użyj na zaznaczonym terenie** ustawia graf jako generator zaznaczonego terenu (albo wybierz go w Settings → Generator terenu, z ziarnem i *Regenerate On Save*).
5. **Generuj** (w oknie albo w inspektorze terenu) tworzy teren w pełnej rozdzielczości: jeden krok cofania.
6. W materiale terenu daj warstwom regułę z **maską** (Rule → Mask: Flow, Deposition, ... - nazwy Mask Output z grafu).
7. Rzeźbij, maluj i stawiaj wolumeny jak zwykle: ponowne generowanie ich nie usuwa.

Płótno działa jak w Shader Graph: prawy przycisk albo Spacja dodaje node'a (upuszczenie linku na puste miejsce dodaje node'a od razu połączonego), przeciągnięcie z pinu łączy, Alt+klik na linku go usuwa, środkowy / prawy przycisk przesuwa widok, kółko przybliża, F kadruje, Ctrl+C / X / V / D, Delete, Ctrl+Z / Y, Ctrl+S zapisuje.

## Jak to się liczy

- **Przestrzeń świata.** Każdy node pracuje na siatce próbek w metrach świata (próbki terenu są jej częścią). Szum, kształty i gradienty biorą pozycje świata, więc tereny obok siebie z tym samym grafem i ziarnem mają te same wartości tam, gdzie się stykają. Długości w ustawieniach node'ów są w metrach.
- **Marginesy.** Node, który patrzy wokół siebie (Blur, Sharpen, Domain Warp, erozja, Slope Limit, Flow Accumulation, Distance, Slope / Curvature Mask), dostaje wejścia z większego obszaru, niż zwraca: node'y przed nim liczą się poza krawędzią terenu tak daleko, jak trzeba. Dlatego sąsiedzi łączą się bez szwów nawet po erozji. Erozja hydrauliczna działa w nakładających się blokach wyrównanych do świata, płynnie zmieszanych: każdy teren liczy te same bloki.
- **Determinizm.** Ten sam graf i ziarno dają te same wysokości bit w bit przy dowolnej liczbie wątków (wiersze dzielą się między wątki, każda wartość liczy się tak samo). Szum używa tylko arytmetyki.
- **Zakresy.** Każdy node zna zakres swoich wartości z node'ów przed nim (nie z terenu), więc Normalize i miniatury nie zależą od położenia terenu.
- **Cache.** Wyniki zostają przy node'ach: po zmianie liczy się tylko zmieniony node i to, co od niego zależy (pasek narzędzi pokazuje ile).
- **Wysokości** z Height Output to metry świata (y); teren dostaje je pomniejszone o swoje y. **Maski** mają wartości 0..1, próbkowane w tekselach malowania terenu.
- W v1 wszystko liczy CPU; ewaluator jest zbudowany tak, żeby node'y mogły później dostać wersję na GPU (compute).

## Node'y

**Wejścia**

| Node | Co daje |
|---|---|
| Seed | ziarno generatora terenu jako liczbę |
| Constant | jedną wartość wszędzie |
| World Position / UV | X i Z w metrach świata; U i V 0..1 w poprzek tego terenu (na następnym zaczynają się od nowa: nie są ciągłe) |
| Terrain Size | metry na bok generowanego terenu |
| Existing Heightmap | plik mapy wysokości z projektu (.raw / .r16 / .png) rozciągnięty na teren: Min / Max Height, Flip X / Z |
| Current Generated | obecne wysokości generated terenu (dopracowanie zaimportowanej mapy) |
| Curve | krzywa edytowana w inspektorze, dla Curve Remap |

**Generatory** (wszystkie mają *Seed*: inny wzór przy tych samych ustawieniach)

| Node | Co tworzy |
|---|---|
| fBm Noise | fraktalny szum Perlin albo Simplex: łagodne wzgórza, góry. *Scale* (największe formy, m), *Octaves*, *Lacunarity*, *Gain*, *Amplitude*, *Base* |
| Ridged Noise | ostre grzbiety i gładkie doliny (drobniejsze grzbiety rosną tam, gdzie wyższe są wysoko): pasma górskie |
| Billow Noise | okrągłe, „puchate” garby: wydmy, pagórki |
| Voronoi / Cellular | komórki wokół rozrzuconych punktów: F1 (odległość do najbliższego: stożki, kratery), F2, F2 - F1 (ścianki komórek: pęknięcia, grzbiety); *Jitter* 0 = regularna siatka |
| Gradient | prosty spadek wzdłuż *Angle*: *Amplitude* metrów co *Length* metrów od środka |
| Shape | jedna forma terenu w pozycji świata: Cone, Dome, Plateau (miękka krawędź *Edge*), Ridge Line (wzdłuż *Angle*, *Length*) |
| Domain Warp | przesuwa wejście na boki szumem (*Strength* m, *Scale* m): proste formy wyginają się naturalnie |

**Matematyka**

| Node | Wynik |
|---|---|
| Add, Subtract, Multiply, Divide | A + B, A - B, A × B, A / B (0 tam, gdzie B jest 0) |
| Min, Max | mniejsze / większe z A i B |
| Abs, Invert | \|In\|; 1 - In (maski) albo -In (wysokości) |
| Power | In ^ Exponent z zachowaniem znaku: > 1 spłaszcza niziny i wyostrza szczyty |
| Clamp | In między Min a Max (to wejścia: mogą się zmieniać) |
| Remap | In Min..In Max na Out Min..Out Max (liniowo, bez obcinania) |
| Curve Remap | In Min..In Max przez krzywą (wejście Curve albo własną) na Out Min..Out Max: profil wzgórz, płaskie dna dolin |
| Blend | A tam, gdzie Mask = 0, B tam, gdzie 1 |
| Select / Threshold | A powyżej *Threshold*, B poniżej, zmiękczone o *Softness*; bez zmian: maska 1 powyżej, 0 poniżej |

**Filtry**

| Node | Co robi |
|---|---|
| Blur | średnia wokół każdej próbki (*Radius* m) |
| Sharpen | różnica do rozmytego wejścia dodana ponownie (*Radius*, *Amount*) |
| Terrace | stopnie co *Step* metrów (*Sharpness* 0 miękkie, 1 ściany) |
| Slope Limit | nic bardziej stromego niż *Max Slope*: zbyt strome miejsca osiadają (*Iterations*: jak daleko) |
| Clamp Height | wysokości między Min a Max metrów |
| Normalize | możliwy zakres wejścia (znany z grafu) na Out Min..Out Max |

**Erozja** (ten sam kod co w pędzlach Erosion i Thermal terenu)

| Node | Wyjścia |
|---|---|
| Hydraulic Erosion | **Height** (po erozji), **Flow** (gdzie płynęła woda), **Deposition** (gdzie zostały osady), **Wetness**. *Drops* na próbkę, *Lifetime* (jak daleko płynie kropla; to też margines), *Erosion*, *Deposition*, *Capacity*, *Evaporation*, *Inertia*, *Flow Scale* / *Deposit Scale* (co daje maski 0,5 / 1) |
| Thermal Erosion | **Height**, **Debris** (piarg u stóp zboczy). *Talus* (najbardziej strome stabilne nachylenie), *Iterations*, *Debris Scale* |

**Maski** (0..1)

| Node | 1 tam, gdzie |
|---|---|
| Height Mask | wejście jest między Min a Max metrów (z przejściem *Falloff*) |
| Slope Mask | nachylenie jest między Min a Max stopni |
| Curvature Mask | krzywizna (-1 grzbiety, 0 płasko albo równo, 1 żleby, na promieniu *Radius*) jest między Min a Max |
| Flow Accumulation | zbiera się woda: każda próbka oddaje wodę najniższemu sąsiadowi *Iterations* razy (*Scale*: zlewnia dająca 0,5); strumienie i rzeki |
| Distance | 0 tam, gdzie maska wejścia przekracza *Threshold*, rośnie do 1 przy *Max Distance* metrów: brzegi, wybrzeża |

**Wyjścia**

| Node | |
|---|---|
| Height Output | wygenerowane wysokości; dokładnie jeden na graf |
| Mask Output | nazwana maska, którą teren zachowuje (*Name*: tego używają reguły materiału); dowolnie wiele |

## Przykład

Package Manager → Terrain Graph → Samples → **Mountains with Valleys and Rivers**: graf (fBm + ridged, domain warp, erozja hydrauliczna i termiczna) z maskami Flow, Deposition i Slope oraz materiał terenu, który ich używa: trawa, osady tam, gdzie zostawiła je woda, mokre koryta tam, gdzie płynęła, skała na stromiznach, śnieg wysoko. Daj materiał terenowi, wybierz graf w Settings → Generator, Generuj.

## Asystent AI

Narzędzie `terrain_generate_from_graph` (encja terenu, plik grafu, opcjonalnie ziarno i *Regenerate On Save*) ustawia graf jako generator terenu i go generuje (jeden krok cofania).

## Własne node'y

Biblioteka node'ów jest otwarta: kod C++ dodaje typy node'ów przez `NodeLibrary::instance().add()` (`editor/GraphNodes.h`): wejścia, wyjścia, parametry, margines potrzebny wokół wyniku, zakres wartości i sposób liczenia (`EvalContext`: wejścia, wartości, siatka, wątki).
