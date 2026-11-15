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

Okno → **Projektant dźwięku** (albo podwójny klik na evencie). Po lewej eventy z `Audio/Events` z wyszukiwarką i przyciskiem *Nowy event*; można je stąd przeciągać na pole emitera. Po prawej otwarty event:

- **Transport**: *Graj* / *Stop* (Spacja) odtwarza to, co widać, *Zwolnij pętlę* pozwala eventowi wyjść z regionu pętli i się skończyć (jak `AudioInstance.Release`). Z *3D* ustawiasz kierunek i odległość źródła wokół siebie. *Przyciągaj* przesuwa instrumenty co 0,05 s (Shift = swobodnie).
- **Parametry**: suwaki parametrów eventu sterują podglądem na żywo. Koło zębate: nazwa, zakres, wartość domyślna i *szybkość dochodzenia* (np. obroty silnika rosną płynnie, choć kod gry ustawia je skokowo). Obok suwaki parametrów globalnych.
- **Oś czasu**: ścieżki z instrumentami. Instrument przeciągasz, prawą krawędzią ustawiasz długość, podwójny klik albo upuszczenie pliku dźwiękowego dodaje nowy, prawy klik: *Duplikuj*, *Długość dźwięku*, *Usuń* (też klawisz Delete). Pomarańczowy pasek na linijce to **region pętli**: przeciągasz jego końce albo środek. Czerwona głowica pokazuje, gdzie gra podgląd.
- **Instrument**: dźwięki z playlistą (*Losowo* z wagami i bez powtórki z rzędu, *Tasowanie*, *Po kolei*), początek, długość (0 = długość dźwięku), pętla, głośność i wysokość z losowaniem, wejście i wyciszenie, **prawdopodobieństwo** i **warunek** (gra tylko, gdy parametr jest w zakresie w chwili, gdy dojdzie do niego głowica).
- **Ścieżka**: nazwa, głośność, wyciszenie i **automatyka**: krzywe głośności (dB) lub wysokości (półtony) względem parametru. Klik dodaje punkt, przeciąganie go przesuwa, prawy klik usuwa. Pionowa linia pokazuje bieżącą wartość parametru.
- **Event**: makra całego eventu, czyli głośność i wysokość z losowaniem, *Strumień* (muzyka, długie ambienty), szyna, 3D (min / maks. odległość, krzywa spadku, *Mieszanie przestrzenne*, **HRTF**, pochłanianie przez powietrze, okluzja), głosy (maks. instancji, co gdy pełno, odstęp), wejście i wyciszenie przy zatrzymaniu.

Każda zmiana zapisuje się od razu. Prosty event (jedna ścieżka, jeden instrument od 0 s) da się też edytować w inspektorze, bez otwierania okna.

### Jak to gra

Instrumenty startują z dokładnością do próbki, gdy dojdzie do nich głowica. Z regionem pętli głowica wraca z jego końca na początek, dopóki event nie zostanie zwolniony albo zatrzymany. Instrument, który wystaje poza koniec regionu, jest tam ucinany (krótkie wyciszenie) i gra od nowa w następnym przejściu. Po zwolnieniu bieżące przejście gra do końca, a głowica idzie dalej, więc po regionie można postawić „ogon” (np. wybrzmienie silnika). Event bez regionu pętli i bez zapętlonych instrumentów kończy się sam, gdy wszystko dogra.

Przykład silnika samochodu: ścieżka *Idle* z zapętlonym dźwiękiem i automatyką głośności, która spada wraz z parametrem `Rpm`, ścieżka *High* z automatyką rosnącą, obie z automatyką wysokości; kod gry ustawia `Rpm`, a szybkość dochodzenia wygładza zmiany.

## Parametry

- **Lokalne** należą do eventu. Kod gry ustawia je na grającej instancji: `instance.SetParameter("Rpm", 3500)`, albo przy starcie: `Audio.Start(ev, car, 1f, 1f, ("Rpm", 800f))`. Dla emiterów serwer ustawia je komponentem [AudioParameters](api:AudioParameters) (`Audio.SetParameter(encja, "Rpm", 3500)`), który się replikuje. Do 8 parametrów na encję.
- **Globalne** są w `audio.project.json` (Project Settings → Audio → *Parametry globalne*) i każdy event może ich użyć w automatyce i warunkach, np. `TimeOfDay`, `Danger`. Ustawia je `Audio.SetGlobalParameter("Danger", 1)` na kliencie.

## Mikser i snapshoty

Okno → **Mikser audio**: stan silnika audio, głośności szyn z `Mixer.json` i **snapshoty**. Snapshot nakłada na mikser zmiany szyn (głośność w dB i filtr dolnoprzepustowy) z czasem wejścia i wyjścia, np. *Underwater* (wszystko ciszej i przytłumione) albo *Pause* (zostaje muzyka i UI). Przycisk ▶ przy snapshocie włącza go w edytorze, żeby było słychać, co robi. Kilka snapshotów naraz się sumuje. Kod gry: `Audio.StartSnapshot("Underwater")`, `Audio.StopSnapshot("Underwater")`.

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

Ściany, podłogi i przeszkody to encje z komponentem [AcousticGeometry](api:AcousticGeometry) (Entity → Audio → *Geometria akustyczna*): prostopadłościan z materiałem (beton, drewno, szkło, dywan...). Ze Steam Audio dźwięki za ścianą cichną i tracą wysokie tony (okluzja, transmisja przez materiał), a pomieszczenia dostają pogłos policzony z geometrii wokół słuchacza. Event może to wyłączyć (*Okluzja*, *Pogłos* w sekcji 3D). Szczegóły: [Steam Audio](../../../me.audio.steamaudio/Documentation~/pl/index.md).

## Tryb Play i kilku klientów

W trybie Play słychać tylko klienta pokazanego w widoku Game (przełącznik *Client N*). Podglądy z edytora słychać zawsze. Po wyjściu z trybu Play dźwięki klientów milkną.

## Ograniczenia tej wersji

- Pliki są dekodowane przy pierwszym odtworzeniu (krótka przerwa przy dużych plikach). Muzykę i długie ambienty oznacz jako *Strumień*.
- Automatyka steruje głośnością i wysokością ścieżek. Efekty na ścieżkach (filtry, pogłos) i instrumenty zagnieżdżone (event w evencie) to następny etap, podobnie jak banki w buildzie.
- Geometria akustyczna to prostopadłościany. Siatki modeli, bake'owane sondy i pathing to następny etap.
