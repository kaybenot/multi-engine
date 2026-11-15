# Dźwięk: Steam Audio

[Steam Audio](https://valvesoftware.github.io/steam-audio/) od Valve (Apache-2.0) jako spatializer pakietu `me.audio`: część, która umieszcza dźwięki w przestrzeni 3D wokół słuchacza. Każdy event z włączonym *Dźwięk 3D* przechodzi przez efekty Steam Audio:

| Efekt | Co robi | Ustawienie eventu |
|---|---|---|
| direct | tłumienie z odległością (krzywa eventu), pochłanianie przez powietrze (dalekie dźwięki tracą wysokie tony), **okluzja i transmisja** przez ściany | *Min / Maks. odległość*, *Spadek głośności*, *Pochłanianie przez powietrze*, *Okluzja* |
| binaural | HRTF: dźwięk słychać nad, pod i za sobą na słuchawkach | *HRTF (słuchawki)* |
| panning | panorama na głośniki stereo | *HRTF* wyłączone |
| reflection (parametryczny) | **pogłos pomieszczenia**, w którym jest słuchacz | *Pogłos* |

Mieszanie przestrzenne eventu (0..1) płynnie przechodzi od dźwięku w oryginale do pełnego 3D.

Bez tego pakietu (albo gdy Steam Audio nie wystartuje) `me.audio` używa wbudowanej panoramy: lewo/prawo i odległość, bez HRTF, okluzji i pogłosu.

## Geometria akustyczna

Ściany, podłogi, sufity i przeszkody, na które trafia dźwięk, to encje z komponentem **AcousticGeometry** (Entity → Audio → *Geometria akustyczna*): prostopadłościan w miejscu encji (pozycja i obrót z Transform, środek przesunięty o *center*: o pół wysokości w górę dla ściany albo drzwi, których model stoi na swoim początku, jak bryły Modelera) o rozmiarze *size* razy skala, z **materiałem**: Generic, Brick, Concrete, Ceramic, Gravel, Carpet, Glass, Plaster, Wood, Metal, Rock (presety Steam Audio: ile pochłania, rozprasza i przepuszcza w trzech pasmach). Zaznaczona encja pokazuje swój prostopadłościan w widoku sceny. Komponent replikuje się, więc drzwi otwarte przez serwer otwierają się też dla dźwięku.

- **Okluzja i transmisja**: co klatkę, dla każdego grającego dźwięku 3D, symulacja bezpośrednia sprawdza, czy między dźwiękiem a słuchaczem są ściany. Zasłonięty dźwięk cichnie, a przez ścianę przechodzi tyle, ile przepuszcza materiał (beton prawie nic i głównie basy, metal i drewno więcej). Okluzja *objętościowa* traktuje źródło jak kulę o zadanym promieniu, więc dźwięk wychodzący zza rogu cichnie płynnie.
- **Pogłos**: osobny wątek kilka razy na sekundę puszcza promienie od słuchacza i liczy czasy pogłosu (RT60) w trzech pasmach. Każdy dźwięk 3D dostaje pogłos parametryczny o tych czasach, więc w betonowej hali brzmi inaczej niż w pokoju z dywanem, a na otwartej przestrzeni pogłosu nie ma. Dźwięk w pomieszczeniu żyje, dopóki wybrzmiewa jego pogłos.

Bez żadnej geometrii akustycznej (otwarta przestrzeń) nie ma ani okluzji, ani pogłosu. Słychać geometrię świata pokazanego w widoku Game. Stan widać w oknie Mikser audio (np. „6 boxes, reverb 0.79 / 0.79 / 0.82 s”).

## Ustawienia

Project Settings → Audio (zapisane w `Audio/audio.project.json`, klucz `spatializer`, zmiany działają po *Restart audio*):

- **HRTF (plik SOFA)**: `default` to HRTF wbudowany w Steam Audio. Można też podać plik `.sofa` w `Audio/` (np. `Acoustics/HRTF/Moj.sofa`), np. HRTF zmierzony dla konkretnej osoby.
- **Płynna interpolacja HRTF**: płynniejszy ruch szumiących dźwięków wokół głowy kosztem CPU.
- **Akustyka**: *Symuluj akustykę*, rodzaj okluzji (*Objętościowa* z promieniem źródła albo tańszy *Promień*), *Pogłos z geometrii*, *Poziom pogłosu*, liczba promieni i odbić, najdłuższy pogłos.
- **Rozmiar bloku** (strona Audio): Steam Audio przetwarza dźwięk blokami. 512 próbek przy 48 kHz to ok. 11 ms opóźnienia.

## Biblioteka

Build pobiera SDK Steam Audio 4.8.1 (gotowe biblioteki, sprawdzane po SHA-256) i kopiuje `phonon.dll` / `libphonon.so` obok plików wykonywalnych. Build gry kopiuje ją do klienta. Serwer dedykowany jej nie ma.

## Następne etapy

Geometria z siatek modeli (nie tylko prostopadłościany), bake'owane sondy (pogłos i ścieżki dźwięku liczone w edytorze), pathing (dźwięk obchodzący przeszkody przez drzwi), pogłos splotowy z mikserem ambisonicznym.
