# Dźwięk: Steam Audio

[Steam Audio](https://valvesoftware.github.io/steam-audio/) od Valve (Apache-2.0) jako spatializer pakietu `me.audio`, tak jak wtyczka spatializera w FMOD czy Unity. Każdy event z włączonym *Dźwięk 3D* przechodzi przez efekty Steam Audio:

| Efekt | Co robi | Ustawienie eventu |
|---|---|---|
| direct | tłumienie z odległością (krzywa eventu), pochłanianie przez powietrze (dalekie dźwięki tracą wysokie tony) | *Min / Maks. odległość*, *Spadek głośności*, *Pochłanianie przez powietrze* |
| binaural | HRTF: dźwięk słychać nad, pod i za sobą na słuchawkach | *HRTF (słuchawki)* |
| panning | panorama na głośniki stereo | *HRTF* wyłączone |

Mieszanie przestrzenne eventu (0..1) płynnie przechodzi od dźwięku w oryginale do pełnego 3D.

Bez tego pakietu (albo gdy Steam Audio nie wystartuje) `me.audio` używa wbudowanej panoramy: lewo/prawo i odległość, bez HRTF.

## Ustawienia

Project Settings → Audio (zapisane w `Audio/audio.project.json`, klucz `spatializer`):

- **HRTF (plik SOFA)**: `default` to HRTF wbudowany w Steam Audio. Można też podać plik `.sofa` w `Audio/` (np. `Acoustics/HRTF/Moj.sofa`), np. HRTF zmierzony dla konkretnej osoby.
- **Płynna interpolacja HRTF**: płynniejszy ruch szumiących dźwięków wokół głowy kosztem CPU.
- **Rozmiar bloku** (strona Audio): Steam Audio przetwarza dźwięk blokami. 512 próbek przy 48 kHz to ok. 11 ms opóźnienia.

## Biblioteka

Build pobiera SDK Steam Audio 4.8.1 (gotowe biblioteki, sprawdzane po SHA-256) i kopiuje `phonon.dll` / `libphonon.so` obok plików wykonywalnych. Build gry kopiuje ją do klienta. Serwer dedykowany jej nie ma.

## Następne etapy

Okluzja i transmisja przez geometrię sceny (komponent geometrii akustycznej z materiałami, `iplSimulatorRunDirect`), odbicia i pogłos (symulacja w osobnym wątku, pogłos liczony od słuchacza), pathing i bake'owane sondy.
