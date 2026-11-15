# Modeler (graybox)

Szybkie układanie poziomów z prostych brył i modelowanie 3D bez wychodzenia z edytora. Kształty rysuje się prosto w widoku sceny z przyciąganiem do siatki i do narożników innych brył. Potem edytuje się ich punkty, krawędzie i ściany: wyciąganie, wstawianie, fazowanie, cięcie pętlą, nóż, mostki, operacje boolowskie, lustro i malowanie. Modeler potrafi też zrobić edytowalną kopię zaimportowanego modelu.

Pakiet działa tylko w edytorze. Gra dostaje zwykłe siatki `.mesh` i siatki kolizji `.col`, więc modeler nigdy nie trafia do buildu.

## Pliki

| Plik | Co to jest |
|---|---|
| `Assets/Models/Graybox/<scena>/<nazwa>.polymesh` | Źródło: punkty i ściany o dowolnej liczbie narożników. Każda ściana ma kolor, materiał, sposób mapowania UV i grupę wygładzania. To JSON z jedną ścianą w wierszu, więc dobrze wygląda w diffach gita. |
| `Library/Imported/<id>.mesh` | Trójkąty dla renderera, kompilowane przez modeler po każdej zmianie. |
| `Library/Imported/<id>.col` | Trójkąty dla kolizji `Mesh` (pakiet [Fizyka](package:me.physics)). Dostaje je też serwer dedykowany. |

Plik `.polymesh` to model (`AssetType::Model`) jak każdy inny: komponent `Model`, prefaby, miniatury i przeciąganie z panelu Projekt działają bez zmian. Kilka obiektów może używać jednego pliku. Wtedy zmieniają się razem, a przycisk *Własna kopia* daje obiektowi osobny plik. Przy wejściu w edycję modeler robi to sam.

## Okno Modeler i widok sceny

Okno **Modeler** (Okno → Modeler) za pierwszym razem dokuje się obok Inspektora. Na górze są tryby, które ma też pasek widoku sceny:

| Tryb | Co robi | Klawisz |
|---|---|---|
| **Obiekt** | rysowanie kształtów, przesuwanie obiektów gizmem edytora | Tab: wyjście z edycji |
| **Wierzchołek** | zaznaczanie i przesuwanie punktów | 1 |
| **Krawędź** | krawędzie; Alt+klik albo dwuklik zaznacza pętlę, Ctrl+Alt+klik pierścień | 2 |
| **Ściana** | ściany; dwuklik zaznacza cały kawałek, Alt+klik pętlę ścian | 3 |

Tab na zaznaczonym obiekcie graybox przechodzi do edycji ścian. Na zaimportowanym modelu Tab otwiera okno tworzenia edytowalnej kopii.

Nad widokiem sceny modeler pokazuje swoje panele:

- **narzędzia** po lewej (w trybie obiektu: kształty, cięcie otworu, miarka, malowanie; w trybie edycji: zaznaczanie, nóż, cięcie pętlą, malowanie),
- **operacje na zaznaczeniu** u góry (zależą od trybu),
- **ostatnią operację** w lewym dolnym rogu. Jej wartości (odległość, szerokość, liczbę cięć) można zmienić już po wykonaniu, a całość to jeden krok cofania,
- **podpowiedź**, co zrobić dalej, na dole.

## Rysowanie kształtów

| Kształt | Jak rysować | Klawisz |
|---|---|---|
| Prostopadłościan | przeciągnij podstawę, ustaw wysokość ruchem myszy, kliknij | B |
| Walec, Stożek, Rura | kliknij środek, przeciągnij promień, ustaw wysokość | C (walec) |
| Kula, Torus | kliknij środek, przeciągnij promień | |
| Schody, Rampa | przeciągnij od dołu schodów do góry, ustaw wysokość | T (schody) |
| Łuk, Ściana z otworem | przeciągnij wzdłuż ściany (dłuższy bok to jej długość), ustaw wysokość | |
| Płaszczyzna | przeciągnij prostokąt (podłoga bez grubości) | |
| Rysuj kształt | klikaj narożniki rzutu, zamknij kliknięciem w pierwszy (albo Enter), ustaw wysokość | N |

- Pojedyncze kliknięcie zamiast przeciągania tworzy kształt o rozmiarze z okna Modeler (sekcja *Narzędzie*).
- Kształty stawia się na podłodze (y = 0) albo na górze innych brył. Krok siatki i krok wysokości ustawia się w sekcji *Siatka i przyciąganie*. Ctrl odwraca przyciąganie, a *Przyciągaj do narożników* zaczepia punkty o rogi innych brył.
- Nowy obiekt dostaje kolor z palety i kolizję `Mesh`, więc postać chodzi po nim tak, jak wygląda: po schodach, rampach i łukach. Kolizję można wyłączyć w sekcji *Nowe obiekty*.
- Nowy obiekt dostaje też komponent `Static`: to geometria poziomu, której serwer nie replikuje (każdy proces wczytuje ją ze sceny). Bryłę, która ma się ruszać (drzwi, platforma z `RigidBody` Kinematic), zostaw bez niego (Inspektor → usuń `Static`).
- Dopóki geometria nie jest edytowana ręcznie, obiekt pozostaje kształtem. Jego wymiary, stopnie, boki, otwór czy grubość zmienia się w sekcji *Zaznaczony obiekt*, a ściany zachowują swoje kolory.

**Cięcie otworu.** Przeciągnij prostokąt na ścianie bryły, a powstanie przelotowy otwór (drzwi, okno, tunel).

**Miarka (U).** Kliknij dwa punkty (narożniki są przyciągane). Pokazuje odległość i różnice w x, y i z.

**Malowanie (G).** Kliknięcie maluje ścianę kolorem z palety, Shift+klik maluje cały obiekt.

## Edycja punktów, krawędzi i ścian

- **Zaznaczanie.** Klik, Shift+klik (dodaj albo usuń), Ctrl+klik (usuń), przeciągnięcie prostokąta. Ctrl+A zaznacza wszystko, Ctrl+plus i Ctrl+minus powiększają i zmniejszają zaznaczenie. *Prześwietlenie (X-ray)* pokazuje i pozwala zaznaczać także elementy z tyłu.
- **Gizmo.** W przesuwa, E obraca, R skaluje (wokół środka zaznaczenia, z krokiem siatki). **Shift+przeciągnięcie** gizma wyciąga ściany albo otwarte krawędzie i od razu je przesuwa.
- **Operacje ze śledzeniem myszy.** Ctrl+E wyciąga, I wstawia, B fazuje: wartość zmienia się razem z ruchem myszy, kliknięcie zatwierdza, a Esc anuluje.

| Tryb | Operacje |
|---|---|
| Ściana | Wyciągnij, Wstaw, Fazuj, Podziel, Trianguluj, Scal, Odwróć, Odłącz (od reszty siatki albo do nowego obiektu), Usuń |
| Krawędź | Wyciągnij (otwarte krawędzie), Fazuj, Połącz (J), Mostek między dwiema otwartymi krawędziami, Rozpuść, Wypełnij dziurę (F), Usuń |
| Wierzchołek | Połącz (J), Zespawaj, Ściągnij do jednego punktu, Wypełnij dziurę, Usuń |

Narzędzia **Nóż (K)** (punkt na jednej krawędzi, potem na drugiej krawędzi tej samej ściany) i **Cięcie pętlą (L)** (nowa pętla w poprzek pierścienia czworokątów, pozycję i liczbę cięć zmienia się w panelu ostatniej operacji) działają na klikniętych krawędziach.

**Kolor i UV.** Ściany dostają kolory z palety graybox (*Podłoga*, *Ściana*, *Konstrukcja*, *Interaktywne*, *Ścieżka*, *Zagrożenie*, ...). UV są domyślnie w metrach świata (*Świat*), więc tekstura nigdy się nie rozciąga. Inne tryby to *Płaska* (w płaszczyźnie ściany) i *Ręczna* (UV zaimportowanego modelu). Można też ustawić rozmiar kafla i obrót. *Gładkie cieniowanie* łączy normalne zaznaczonych ścian, co przydaje się przy okrągłych częściach.

**Cofanie.** Każda operacja to jeden krok Ctrl+Z / Ctrl+Y, wspólny z resztą sceny. Cofnięcie przywraca też plik `.polymesh`.

## Kilka obiektów

Przy dwóch lub więcej zaznaczonych bryłach w oknie Modeler pojawia się sekcja *Kilka obiektów*. Wynik zostaje w obiekcie zaznaczonym jako ostatni (tym w Inspektorze), a pozostałe są usuwane.

| Operacja | Wynik |
|---|---|
| Suma | jedna bryła ze wszystkich |
| Odejmij | pozostałe bryły są wycięte z ostatniej (drzwi, okna, tunele) |
| Część wspólna | tylko to, co bryły mają wspólne |
| Połącz w jeden obiekt | jedna siatka bez cięcia (mniej obiektów do narysowania) |

Operacje boolowskie działają na zamkniętych siatkach, takich jak kształty modelera.

## Zaimportowane modele

Model z pliku (FBX, glTF, OBJ, ...) jest tylko do odczytu. Przycisk **Edytuj kopię w modelerze...** (Inspektor modelu, komponent `Model`, okno Modeler albo Tab) tworzy obok modelu plik `<nazwa> (editable).polymesh`. Przy tym:

- punkty rozcięte przez importer na szwach UV i normalnych są ponownie łączone,
- sąsiednie trójkąty jednej płaszczyzny stają się czworokątami i wielokątami, więc da się je wygodnie edytować,
- UV, kolory i materiały części zostają.

Okno pokazuje wcześniej, ile ścian powstanie, i ostrzega o dziurach oraz o krawędziach należących do więcej niż dwóch ścian. Obiekt w scenie przełącza się na kopię, a oryginalny plik zostaje bez zmian. Modeli ze szkieletem nie da się tak edytować, bo ich punkty podążają za kośćmi.

## Eksport

*Eksportuj OBJ* zapisuje `Exports/<nazwa>.obj` w folderze projektu (poza `Assets`, żeby nie zaimportował się drugi raz). To wielokąty z UV i grupami według kolorów, gotowe do dopracowania w Blenderze. Gotowy model wraca do `Assets` jako zwykły FBX albo glTF i zastępuje bryłę w komponencie `Model`.

## Asystenci AI (MCP)

| Narzędzie | Co robi |
|---|---|
| `modeler_create_shape` | tworzy kształt (rodzaj, rozmiar, pozycja, obrót, kolor, stopnie, otwór, ...) z kolizją |
| `modeler_describe` | zwraca ściany siatki: indeks, środek, normalną, kolor |
| `modeler_edit` | wykonuje operację na ścianach wskazanych indeksami albo kierunkiem (`facesFacing: [0,1,0]` to góry): extrude, inset, bevel, subdivide, triangulate, flip, merge, delete, paint, mirror, fill_holes, smooth/flat |
| `modeler_select` | przełącza widok sceny na edycję punktów, krawędzi albo ścian obiektu z zaznaczonymi wskazanymi ścianami (żeby pokazać je użytkownikowi) |
| `modeler_boolean` | union, subtract, intersect, combine |
| `modeler_convert_model` | tworzy edytowalną kopię zaimportowanego modelu |
| `modeler_export_obj` | eksportuje OBJ |

Przykład: „postaw platformę 12 × 0,5 × 8 m, schody 3 m w górę na jej krawędzi i wytnij przejście 2 × 2,5 m w ścianie”. Asystent zrobi to kilkoma wywołaniami, a każde z nich to jeden krok cofania.
