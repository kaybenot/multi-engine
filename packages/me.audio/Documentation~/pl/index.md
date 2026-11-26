# Dźwięk

Dźwięk w grze projektowany w edytorze i trzymany jako projekt dźwiękowy wewnątrz projektu gry. Wszystko, co dotyczy dźwięku, leży w osobnym folderze projektu **`Audio/`**, obok `Assets/` i `Scripts/`. Kod gry nie odtwarza plików, tylko **eventy dźwiękowe** (`.audioevent`). Event to mała oś czasu: ścieżki z instrumentami, parametry sterowane z kodu gry, automatyka, warunki i region pętli, a wokół tego głośność, wysokość, losowość, odległość 3D i limity głosów.

| Gdzie | Co się dzieje |
|---|---|
| edytor | folder `Audio/`, okno **Projektant dźwięku** (Audio Designer: eventy jako osie czasu), inspektor eventu z podglądem (też w 3D), okno **Mikser audio** (szyny i snapshoty), Project Settings → Audio, okręgi zasięgu emitera w widoku sceny |
| serwer | nie gra niczego. Ustawia komponenty [AudioEmitter](api:AudioEmitter) i [AudioParameters](api:AudioParameters), które replikują się jak każdy komponent, i wysyła jednorazowe dźwięki do graczy w zasięgu ([Audio.PlayOneShot](api:Audio.PlayOneShot)) |
| klient | gra eventy emiterów, te z [Audio.PlayOneShot](api:Audio.PlayOneShot) / [Audio.Start](api:Audio.Start) i te przysłane przez serwer, słyszy przez [AudioListener](api:AudioListener) (albo kamerę) |
| wątek audio | miniaudio dekoduje i miksuje z dokładnością do próbki, a dźwięki 3D przechodzą przez spatializer: Steam Audio (pakiet `me.audio.steamaudio`) albo wbudowaną panoramę |

## Folder Audio/

Edytor tworzy go przy pierwszym otwarciu projektu z tym pakietem:

```
Audio/
  audio.project.json   częstotliwość, rozmiar bloku, limit głosów, parametry globalne, ustawienia spatializera (Project Settings → Audio)
  Mixer.json           szyny (Master + Music, SFX, Ambience, UI) i snapshoty (okno Mikser audio)
  Sources/             pliki dźwiękowe: wav, ogg, flac, mp3 (dowolne podfoldery)
  Events/              eventy dźwiękowe *.audioevent (podfoldery = grupy w C#)
```

Dźwięki poza `Audio/` (np. w `Assets/`) są w złym miejscu. Pokazuje to Tools → Check Project Layout, a przeciągnięte do edytora pliki dźwiękowe same trafiają do `Audio/Sources`. Pliki mają `.meta` z id assetu jak wszystko inne, więc zmiana nazwy czy przeniesienie nie psują referencji. Build gry kopiuje `Audio/` tylko do klienta.

## Projektant dźwięku (Audio Designer)

Okno → **Projektant dźwięku** (albo podwójny klik na evencie). Po lewej eventy z `Audio/Events` z wyszukiwarką i przyciskiem *Nowy event*. Przycisk ▶ przy evencie odtwarza go jednym kliknięciem, trójkąt ostrzegawczy oznacza problem (brak pliku dźwięku, szyna, której nie ma w mikserze), a prawy klik → *Znajdź użycia* pokazuje sceny i prefaby, które go używają. Eventy można stąd przeciągać na pole emitera. Po prawej otwarty event:

- **Transport**: *Graj* / *Stop* (Spacja) odtwarza to, co widać, **od głowicy**. Klik albo przeciągnięcie w linijce przestawia głowicę; w trakcie odtwarzania dźwięk przewija się razem z nią. *Zwolnij pętlę* pozwala eventowi wyjść z regionu pętli i się skończyć (jak `AudioInstance.Release`). Przycisk *3D* otwiera podgląd z góry: przeciągasz źródło wokół słuchacza, a okręgi pokazują pełną głośność i zasięg eventu.
- **Parametry**: suwaki parametrów eventu sterują podglądem na żywo. Koło zębate: nazwa, zakres, wartość domyślna i *szybkość dochodzenia* (np. obroty silnika rosną płynnie, choć kod gry ustawia je skokowo). Obok suwaki parametrów globalnych.
- **Oś czasu**: ścieżki z klipami (instrumentami). Klip pokazuje **kształt fali** swojego dźwięku. Przeciągasz go, żeby go przesunąć (także na inną ścieżkę), prawą krawędzią ustawiasz długość, a uchwytami w górnych rogach **wejście i wyciszenie**. Przeciągnięcie po pustym miejscu zaznacza ramką, Ctrl / Shift + klik dodaje do zaznaczenia. Ctrl+C / Ctrl+V / Ctrl+D: kopiuj, wklej przy głowicy, duplikuj; Delete usuwa. Klipy przyciągają się do siatki, do krawędzi innych klipów i do głowicy (Shift: swobodnie). Podwójny klik albo upuszczenie pliku dźwiękowego dodaje klip. Pomarańczowy pasek na linijce to **region pętli**: przeciągasz jego końce albo środek.
- **Widok**: Ctrl + kółko przybliża w miejscu kursora, środkowy przycisk myszy przesuwa, *Dopasuj* (F) pokazuje cały event.
- **Nagłówek ścieżki**: *M* wycisza (zapisywane z eventem), *S* to solo (tylko do odsłuchu), pole głośności, a *A* rozwija **automatykę** w pasie pod ścieżką: krzywe głośności (dB) lub wysokości (półtony) względem parametru. Klik dodaje punkt, przeciąganie go przesuwa, prawy klik usuwa. Pionowa linia pokazuje bieżącą wartość parametru.
- **Klip**: dźwięki z playlistą (*Losowo* z wagami i bez powtórki z rzędu, *Tasowanie*, *Po kolei*), początek, długość (0 = długość dźwięku), pętla, głośność i wysokość z losowaniem, **prawdopodobieństwo** i **warunek** (gra tylko, gdy parametr jest w zakresie w chwili, gdy dojdzie do niego głowica).
- **Event**: makra całego eventu, czyli głośność i wysokość z losowaniem, *Strumień* (muzyka, długie ambienty), *Wczytaj z góry*, szyna, 3D (min / maks. odległość, **zasięg**, krzywa spadku, *Mieszanie przestrzenne*, **HRTF**, pochłanianie przez powietrze, okluzja), głosy (**priorytet**, maks. instancji, co gdy pełno, odstęp), wejście i wyciszenie przy zatrzymaniu.

Zmiany zostają w oknie do zapisania (**Ctrl+S**); działa cofanie i ponawianie, tytuł okna pokazuje gwiazdkę przy niezapisanych zmianach, a przed ich utratą edytor pyta. Inspektor eventu pokazuje podgląd, podsumowanie i makra i edytuje **ten sam dokument** co Projektant: event jest zapisywany z jednego miejsca.

### Jak to gra

Instrumenty startują z dokładnością do próbki, gdy dojdzie do nich głowica. Z regionem pętli głowica wraca z jego końca na początek, dopóki event nie zostanie zwolniony albo zatrzymany. Instrument, który wystaje poza koniec regionu, jest tam ucinany (krótkie wyciszenie) i gra od nowa w następnym przejściu. Po zwolnieniu bieżące przejście gra do końca, a głowica idzie dalej, więc po regionie można postawić „ogon” (np. wybrzmienie silnika). Event bez regionu pętli i bez zapętlonych instrumentów kończy się sam, gdy wszystko dogra.

Przykład silnika samochodu: ścieżka *Idle* z zapętlonym dźwiękiem i automatyką głośności, która spada wraz z parametrem `Rpm`, ścieżka *High* z automatyką rosnącą, obie z automatyką wysokości; kod gry ustawia `Rpm`, a szybkość dochodzenia wygładza zmiany.

## Parametry

- **Lokalne** należą do eventu. Kod gry ustawia je na grającej instancji: `instance.SetParameter("Rpm", 3500)`, albo przy starcie: `Audio.Start(ev, car, 1f, 1f, ("Rpm", 800f))`. Dla emiterów serwer ustawia je komponentem [AudioParameters](api:AudioParameters) (`Audio.SetParameter(encja, "Rpm", 3500)`), który się replikuje. Do 8 parametrów na encję.
- **Globalne** są w `audio.project.json` (Project Settings → Audio → *Parametry globalne*) i każdy event może ich użyć w automatyce i warunkach, np. `TimeOfDay`, `Danger`. Ustawia je `Audio.SetGlobalParameter("Danger", 1)` na kliencie.

## Mikser i snapshoty

Okno → **Mikser audio**: `Mixer.json` jako konsoleta. Każda szyna ma pasek kanału: nazwę, szynę, do której gra, **efekty** (filtry, pasma EQ, kompresor, limiter, pogłos, delay), **wysyłki** do innych szyn, *M* (wyciszenie) i *S* (solo, tylko do odsłuchu), **miernik** (słupek RMS, kreska szczytu, lampka przesterowania, redukcja kompresora) i **tłumik** w dB. Master jest ostatni i ma domyślnie włączony **limiter**, więc wiele głośnych dźwięków naraz nie przesterowuje.

- **Drzewo szyn**: szyna może grać do innej szyny (np. *Footsteps* do *SFX*); tłumik rodzica działa na wszystko pod nim.
- **Ducking**: kompresor na szynie *Music* z polem *Sterowany przez* = *Dialogue* ścisza muzykę, gdy ktoś mówi.
- **Wspólny pogłos**: szyna z efektem *Pogłos* (Miks = 1) i wysyłki do niej z innych szyn. Szyna o nazwie `Reverb` dostaje też pogłos pomieszczenia ze Steam Audio.
- **Snapshoty**: w pasku narzędzi wybierasz snapshot i te same tłumiki pokazują to, co snapshot dodaje każdej szynie (0 dB = nie rusza jej), a pod nazwą ustawiasz filtr dolnoprzepustowy. *Odsłuch* włącza snapshot z wybraną intensywnością, żeby było słychać, co edytujesz. Przykłady: *Underwater* (wszystko ciszej i przytłumione), *Pause* (zostaje muzyka i UI). Kod gry: `Audio.StartSnapshot("Underwater")`, `Audio.StopSnapshot("Underwater")`.

To, co widać, słychać od razu, także przed zapisaniem; **Ctrl+S** zapisuje `Mixer.json`, działa cofanie. Kod gry: `Audio.SetBusVolume`, `Audio.SetBusMute`, `Audio.SetBusPaused`.

## Głosy, pamięć i pauza

- **Głosy.** Projekt ma budżet miksowanych głosów (Project Settings → Audio → *Maks. głosów*). Gdy chce grać więcej dźwięków, silnik miksuje te słyszane najgłośniej (głośność × tłumienie odległości), ważone **priorytetem** eventu (0–100; dialogi i muzyka wysoko, kroki nisko). Pozostałe stają się **wirtualne**: ich czas płynie, nic nie jest miksowane, a gdy zwolni się miejsce albo podejdziesz bliżej, wracają we właściwym miejscu. One-shot, którego nikt by nie usłyszał (poza *zasięgiem* albo cichszy niż wszystko, co gra), nie startuje wcale.
- **Pamięć.** Pliki są dekodowane w tle i trzymane w pamięci podręcznej z budżetem (*Zdekodowane dźwięki (MB)*). Event z *Wczytaj z góry* jest dekodowany przy starcie silnika; pozostałe przy pierwszym odtworzeniu, bez zatrzymywania gry (dźwięk startuje chwilę później, od miejsca, w którym by był, albo wcale przy *Pomiń, gdy spóźniony*). Z kodu: `Audio.Preload(AudioEvents.Boss.Roar)`, `Audio.Unload`, `Audio.IsLoaded`.
- **Pauza i przewijanie.** `instance.Pause()` / `Resume()`, `instance.Seek(sekundy)`, `Audio.SetBusPaused("SFX", true)`. Gdy serwer jest wstrzymany, dźwięki świata stoją i wracają w tym samym miejscu.
- **Urządzenia.** `Audio.Devices`, `Audio.SetDevice(nazwa)`, `Audio.Device`. Bez urządzenia (albo po jego odłączeniu) silnik działa dalej po cichu i sam wraca do grania, gdy urządzenie się pojawi.

## Profiler dźwięku

Okno → **Profiler dźwięku**: czas wątku audio na blok (czerwona linia to długość bloku), liczba miksowanych i wirtualnych głosów, pamięć zdekodowanych dźwięków, poziomy szyn w czasie i tabela grających eventów (stan, na ile dB jest słyszany, odległość, priorytet, głosy, szyna, pozycja na osi czasu). *Pokaż w scenie* rysuje w widokach Scene i Game każdy grający dźwięk 3D z jego zasięgiem.

## Kod gry

Generator tworzy klasę **`AudioEvents`** ze stałymi wszystkich eventów z `Audio/Events` (podfoldery to klasy zagnieżdżone), więc nie trzeba trzymać referencji w komponentach:

```csharp
// Scripts/Client/FootstepSystem.cs: klient gra dźwięki sam (nic nie leci przez sieć)
Audio.PlayOneShot(AudioEvents.Player.Footstep, World.Get<Transform>(player).Position);
Audio.PlayOneShot(AudioEvents.UI.Click);                       // bez pozycji: 2D
var engine = Audio.Start(AudioEvents.Car.Engine, carEntity);    // podąża za encją
engine.SetParameter("Rpm", rpm);                                // co klatkę: automatyka i warunki
engine.Release();                                               // wyjdzie z regionu pętli i wybrzmi
engine.Stop();                                                  // albo od razu, z wyciszeniem eventu

// Scripts/Server/WeaponSystem.cs: serwer wysyła jednorazowy dźwięk graczom w promieniu 60 m
Audio.PlayOneShot(AudioEvents.Weapons.Explosion, position);

// Scripts/Server/DoorSystem.cs: emiter na encji, każdy klient w zasięgu go zagra
Audio.Play(door, AudioEvents.Doors.Open);
Audio.SetParameter(generator, "Load", 0.8f);                    // AudioParameters, replikowane
Audio.Stop(door);

// klient: menu opcji, stan gry
Audio.SetBusVolume("Music", 0.5f);
Audio.SetGlobalParameter("Danger", 1f);
Audio.StartSnapshot("Pause");
```

Eventy jako pola komponentów dalej działają (`[AssetType(AssetKind.AudioEvent)] public AssetRef Footstep;`) i można je przeciągać w inspektorze.

Emitery w scenie: Entity → Audio → **Audio Emitter**. *Graj na starcie* odtwarza event, gdy klient dostaje encję: ambienty, ogniska, maszyny. *Dograj po zniszczeniu* pozwala dźwiękom dograć do końca, gdy encja znika (zapętlony event zostaje zwolniony). Domyślnie wtedy się wyciszają. Słuchacz to encja z **AudioListener** (najwyższy priorytet). Bez niej słychać z kamery, która rysuje.

Pliki są w JSON, więc dobrze wyglądają w diffach gita, a narzędzia MCP `audio_event` (też ścieżki, instrumenty, parametry, automatyka) i `audio_status` pozwalają asystentowi AI je tworzyć, zmieniać i sprawdzać.

## Akustyka

Ściany, podłogi i przeszkody to encje z komponentem [AcousticGeometry](api:AcousticGeometry) (Entity → Audio → *Geometria akustyczna*) z materiałem (beton, drewno, szkło, dywan...). Kształt to prostopadłościan, **siatka kolizji modelu** (`Shape = Mesh`: budynki, skały) albo **teren** encji (`Shape = Terrain`). Ze Steam Audio dźwięki za ścianą cichną i tracą wysokie tony (okluzja, transmisja przez materiał), a pomieszczenia dostają pogłos policzony z geometrii wokół słuchacza. Event może to wyłączyć (*Okluzja*, *Pogłos* w sekcji 3D). Szczegóły: [Steam Audio](../../../me.audio.steamaudio/Documentation~/pl/index.md).

## Tryb Play i kilku klientów

W trybie Play słychać tylko klienta pokazanego w widoku Game (przełącznik *Client N*). Podglądy z edytora słychać zawsze. Po wyjściu z trybu Play dźwięki klientów milkną.

## Ograniczenia tej wersji

- Automatyka steruje głośnością i wysokością ścieżek. Efekty są na szynach miksera, nie na ścieżkach eventu; instrumenty zagnieżdżone (event w evencie) to następny etap.
- Mierniki są na szynach, nie na ścieżkach eventu.
- Build gry zapisuje dźwięki `.wav` i `.flac` jako ADPCM (ok. 1/4 rozmiaru; Project Settings → Audio → *Kompresuj dźwięki w buildach gry*). Eventy strumieniowane, zapętlone i oznaczone *Bezstratnie w buildach* zachowują swoje pliki. Banków (jeden plik na mapę) jeszcze nie ma.
- Bake'owane sondy akustyczne i pathing to następny etap.
