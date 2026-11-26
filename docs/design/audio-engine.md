# Silnik dźwięku: głosy, pamięć podręczna, sterowanie, mikser

Dokument projektowy i dziennik prac etapów 1a–1c planu z audytu architektury (listopad 2026). Strony pakietów: `me.audio` (silnik, mikser, API C#) i `me.audio.steamaudio` (spatializer).

Format eventów (`.audioevent`), interfejs `Spatializer` i API gry zostały zachowane; wszystkie nowe pola plików mają wartości domyślne, więc stare projekty czytają się bez zmian.

## 1. Co było nie tak (sprawdzone w kodzie)

| # | Problem | Rozwiązanie |
|---|---|---|
| A1 | Dekodowanie pliku na wątku gry przy każdym one-shocie po przerwie, bez pamięci podręcznej. | `SoundCache`: dekodowanie w tle (od etapu 4: zadania `Background` wspólnego `JobSystem`), budżet pamięci, preload (§3). |
| A2 | `maxVoices` liczyło instancje; po przekroczeniu nowy dźwięk nie startował. Brak priorytetów i odcinania po słyszalności. | Głosy rzeczywiste i wirtualne, ranking po słyszalności i priorytecie (§2). |
| A3 | Oś czasu, parametry i automatyka krokowane raz na klatkę gry. | Wątek sterujący z własnym taktem 5 ms (§4). |
| A4 | `AudioEngine::update()` wołane przez każdy świat klienta i przez edytor. | `update()` robi tylko to, co zależy od klatki gry (pozycje dla spatializera), i jest odporne na wielokrotne wywołanie (§4). |
| A5 | Mikser płaski, jedyny efekt to filtr snapshotów. | Drzewo szyn, efekty, wysyłki, sidechain, limiter na Master, mierniki, mute / solo (§5). |
| A6 | Steam Audio: efekt pogłosu na każdy głos, wejście stereo dla plików mono, brak limitu HRTF, geometria tylko z prostopadłościanów. | Wspólny pogłos, graf mono, `maxSpatialVoices`, geometria z siatek kolizji i terenu (§7). |
| A7 | Brak pauzy, seek, wyboru urządzenia i obsługi jego utraty. | §6. |
| A8 | Serwerowe `Audio.PlayOneShot` z własną listą graczy. | `ServerNet.SendAround` / `MapInstance::sendRpcAround` w netcode (§8). |
| A9 | One-shot ustawiony przez `Audio.Play(entity, event)` odtwarzał się ponownie każdemu, kto zobaczył encję później. | `AudioEmitter::playedAt` stemplowane przez serwer (§8). |
| A10 | `removeWorld` nie czyściło playlist, cooldownów ani słuchaczy. | Czyści wszystko, co silnik trzymał dla świata; jest test. |
| A11 | `last_write_time` co 0,5 s także w zbudowanej grze; build kopiował `Audio/` 1:1. | Sprawdzanie plików tylko z `setHotReload(true)` (edytor); kompresja w buildzie (§9). |
| — | **Znalezione przy okazji:** pojedyncza „zabłąkana” próbka (trzask) przy starcie dźwięku po przerwie w tej samej instancji. | Resampler grupy instancji trzymał ostatnią próbkę poprzedniego dźwięku i wypuszczał ją po podpięciu następnego. Grupy nie resamplują już wcale (`MA_SOUND_FLAG_NO_PITCH`), wysokość instancji jest nakładana na głosy. Test sprawdza ciszę z dokładnością do 1e-9. |

## 2. Instancje i głosy

**Instancja** to logika grającego eventu: oś czasu, parametry, automatyka, warunki. **Głos** to instrument, który oś czasu uruchomiła; pamięta ramkę silnika, w której wypada jego pierwsza próbka. Głos jest *rzeczywisty*, gdy ma `ma_sound` (a jego instancja grupę w grafie); wtedy jest miksowany.

Uczynienie głosu rzeczywistym w dowolnej późniejszej chwili (`realizeVoice`) przewija dźwięk o czas, który minął. Dzięki temu jeden mechanizm obsługuje: głosy wirtualne, pauzę, dźwięki, których plik dochodzi z opóźnieniem, `seek()` i start od pozycji.

- **Ranking** co takt: słyszalność = głośność × tłumienie odległości (`AudioEventDesc::gainAt`), klucz = słyszalność × 10^((priorytet − 50) / 25). Priorytet eventu 0..100, 50 = neutralny, 25 punktów = 20 dB.
- **Budżet** `maxVoices` (audio.project.json) liczy miksowane głosy, nie instancje. Najbardziej słyszalne instancje mieszczące się w budżecie są rzeczywiste, reszta wirtualna. To, co gra, ma 25% premii wobec nowego (histereza).
- **Próg** `virtualBelowDb` (domyślnie −60 dB): instancja słyszana ciszej jest wirtualna niezależnie od budżetu.
- **One-shot, którego nikt by nie usłyszał, nie startuje** (`play()` zwraca 0): poza zasięgiem albo cichszy niż wszystko, co wypełnia budżet. Pętla poza zasięgiem startuje jako wirtualna i niczego nie dekoduje.
- **Zasięg**: nowe pole eventu `cullDistance` (0 = automatycznie: `maxDistance` dla Linear, 1,5 × `maxDistance` dla Inverse, nigdy dla None). Rolloff Inverse nadal trzyma poziom do `maxDistance`, potem wygasa do zera na odcinku do `cullDistance`. `distanceGain()` jest bez zmian.
- **Twardy limit**: budżet jest sprawdzany także w chwili tworzenia `ma_sound` (`makeRoom`), więc liczba głosów nigdy go nie przekracza, również między taktami.
- **Budżet HRTF** `maxSpatialVoices` (domyślnie 32): tyle najbardziej słyszalnych instancji 3D idzie przez spatializer, pozostałe przez wbudowany panner.

`AudioStats::voices` to głosy miksowane, `maxVoices` to ich budżet (dawne `sounds` / „instancje” miały nazwy odwrotne do znaczenia).

## 3. Pamięć podręczna dźwięków (`SoundCache`)

- Każdy niestrumieniowany plik jest dekodowany raz (float 32, kanały pliku, częstotliwość silnika) i trzymany. Głos odtwarza go przez `ma_audio_buffer_ref`, bez kopii.
- Dekodują zadania w tle (początkowo własny wątek ładujący, od etapu 4 zadania `Background` puli `JobSystem`, kilka dźwięków naraz); `get()` zwraca null, dopóki dźwięku nie ma, a głos czeka (`waiting`) i startuje z przesunięciem. Tryb synchroniczny jest dla testów i miksowania offline (`Loading::Sync`; `Auto` = asynchronicznie z urządzeniem, synchronicznie bez).
- Budżet `cacheMb` (domyślnie 256): ponad nim wypadają dźwięki najdawniej grane, których nic nie gra i nic nie przypięło. Długość dźwięku zostaje znana po wyrzuceniu próbek (głosy wirtualne jej potrzebują).
- **Polityka eventu:** `"load": "preload"` (dekodowany przy starcie silnika), `"onDemand"` (przy pierwszym odtworzeniu, w tle), `"stream"` jak dotąd. `"late": "skip"` porzuca one-shot, który doszedł za późno (ponad 50 ms), `"offset"` (domyślnie) gra go od miejsca, w którym byłby.
- API: `AudioEngine::preload / unload / loaded`, C#: `Audio.Preload / Unload / IsLoaded`.
- Strumienie otwiera wątek zadań miniaudio (`MA_SOUND_FLAG_ASYNC`), nie wątek wołający.
- Wątek sterujący nie dotyka bazy assetów: ścieżki plików eventu są rozwiązywane w `play()` na wątku wołającym.

## 4. Sterowanie niezależne od klatki gry

- Stan silnika chroni jedna blokada rekurencyjna. **Wątek sterujący** co 5 ms robi takt: oś czasu z wyprzedzeniem 100 ms, parametry, automatyka, snapshoty, wybór głosów, wyniki z wątku ładującego. Wątek tylko *próbuje* wziąć blokadę, więc długie wywołanie z gry opóźnia takt, ale nie blokuje wątku ani jego zatrzymania.
- Wątek audio (callback urządzenia) nigdy nie bierze blokady.
- Zegarem silnika są zmiksowane ramki, nie zegar ścienny: fade'y, cooldowny i parametry nie zależą od tego, jak wypadają klatki gry.
- `update()` (raz na klatkę, z dowolnego wątku) przekazuje spatializerowi pozycje, geometrię i słuchacza. Bez wątku sterującego (`noDevice`) robi też takt.
- **Odstępstwo od planu:** plan mówił o kolejce komend bez blokad i migawce stanu. Zrobiona jest blokada, bo zachowuje synchroniczne wyniki API (`play()` zwraca 0 przy cooldownie, `playing()` jest prawdziwe od razu), a sekcje krytyczne są krótkie: odkąd nic nie dekoduje ani nie otwiera plików pod blokadą, `play()` to kilka wywołań miniaudio. Kryterium etapu (rytm przy klatce 500 ms) jest spełnione.

## 5. Mikser

`Mixer.json` w wersji 3; wersja 2 czyta się bez zmian.

- **Drzewo szyn:** `"parent"` (puste = Master). `MixerDesc::sanitize()` pilnuje, żeby rodzice tworzyli drzewo, a wysyłki i sidechainy nie zamykały pętli.
- **Efekty** (`"effects"`, w kolejności, po tłumiku): `lowpass`, `highpass`, `peak`, `lowShelf`, `highShelf`, `compressor` (z opcjonalnym `sidechain`: szyna, której poziom nim steruje), `limiter`, `reverb`, `delay`.
- **Wysyłki** (`"sends"`): kopia wyjścia szyny do innej szyny z poziomem w dB.
- **Limiter na Master** domyślnie włączony (`"limiter": true`, `"limiterCeilingDb": -0.3`). Bez wyprzedzenia, więc nie dodaje opóźnienia; sygnał pod progiem przechodzi nietknięty.
- **Mierniki** peak i RMS na każdej szynie, liczone w wątku miksu, plus flaga przesterowania i redukcja wzmocnienia kompresorów: `AudioEngine::busInfos()`.
- **Mute / solo / pauza** szyn: `setBusMute`, `setBusSolo`, `setBusPaused`.
- **Graf:** grupa szyny (tłumik) → węzeł `BusStrip` (efekty, filtr snapshotów, miernik) → grupa rodzica; szyna z wysyłkami albo kluczująca cudzy kompresor idzie przez splitter. Zmiana wartości działa w miejscu; zmiana kształtu (szyny, typy efektów, wysyłki) przebudowuje graf, a grające instancje wracają w następnym takcie tam, gdzie byłyby.
- `setMixerOverride()` pozwala edytorowi słuchać miksera, który nie jest jeszcze zapisany.

## 6. Pauza, seek, urządzenia

- `pause(id)`, `setBusPaused(bus)`, `setOwnerPaused(owner)`, `setPaused()` (całość). Wstrzymana instancja stoi w miejscu i wraca dokładnie tam. `AudioSystem` wstrzymuje dźwięki świata, gdy serwer jest wstrzymany.
- `seek(id, seconds)` i `PlayParams::startTime`: gra to, co brzmiałoby w danym miejscu osi czasu, od właściwego miejsca dźwięku.
- `devices()`, `setDevice(name)`, `audio.project.json: "device"`. Zmiana urządzenia nie zatrzymuje tego, co gra.
- **Brak lub utrata urządzenia:** silnik działa dalej po cichu (wątek sterujący miksuje „w nic” w czasie rzeczywistym, więc `playing()` i osie czasu zachowują się normalnie) i co 3 s sprawdza, czy urządzenie się pojawiło.

## 7. Spatializacja (Steam Audio)

- **Wspólny pogłos:** jeden `iplReflectionEffect` na proces zamiast jednego na głos. Głosy dosyłają swój sygnał do wspólnego bufora, a silnik miksuje wynik raz na blok przez `Spatializer::processReverb()`, do szyny `Reverb`, jeśli taka jest w mikserze, inaczej do Master. Ogon pogłosu trwa po zakończeniu dźwięku i jego głosu.
- **Graf mono:** instancja 3D, której wszystkie dźwięki są mono, ma grupę i głos spatializera o jednym kanale.
- **Geometria z siatek:** `AcousticGeometry` ma pole `shape`: `Box` (jak dotąd), `Mesh` (siatka kolizji modelu, `Library/Imported/<id>.col`) i `Terrain` (pole wysokości terenu, `.hcol`, przerzedzone do 96 próbek na bok). `Spatializer::setGeometry(boxes, meshes)`; Steam Audio przebudowuje tylko te siatki, których `revision` się zmieniło.

### Pomiar: czas bloku miksu

Release, MSVC, `steamaudio_bench`, zamknięty betonowy pokój 12 × 5 × 12 m, pętle mono wokół słuchacza, blok 512 próbek (10,67 ms dźwięku), 600 bloków.

| Dźwięki 3D | Przed (commit `a0757dc`) | Po, domyślnie (32 HRTF + reszta panner) | Po, wszystkie przez HRTF |
|---|---|---|---|
| 64 | 4,08 ms (38% czasu rzeczywistego) | 0,82 ms (7,7%) | 1,01 ms (9,4%) |
| 256 | 17,30 ms (162%: wątek audio nie nadąża) | 2,47 ms (23%) | nie mierzono |

„Przed” to drzewo sprzed zmian zbudowane z tym samym plikiem benchmarku.

## 8. Sieć

- `MapInstance::sendRpcAround(position, radius, ...)` i C# `ServerNet.SendAround`: wiadomość do graczy, których viewer jest w promieniu (na płaszczyźnie, jak zarządzanie zainteresowaniem; promień ≤ 0 = promień zainteresowania mapy). `Audio.PlayOneShot` na serwerze używa tego zamiast własnej listy graczy. Tabela wywołań C# ↔ C++ ma wersję 23.
- `AudioEmitter::playedAt`: czas serwera, w którym emiter został ostatnio odtworzony. Stempluje go serwerowy `AudioEmitterClock` (gdy emiter się pojawia i gdy zmienia się `sequence`). Klient, który dostaje encję później: pętlę gra, one-shot gra od miejsca, w którym byłby (jeśli jeszcze trwa), a zakończonego nie gra. `playedAt == 0` (lokalna encja klienta) gra od początku.

## 9. Build gry

- Pakiety edytora biorą udział w buildzie przez `EditorPackage::buildContent` (ABI pakietów 10). `GameBuild` nie wie już nic o folderze `Audio/`: kopiuje go `me.audio`.
- Dźwięki `.wav` (PCM) i `.flac` są zapisywane jako IMA ADPCM w częstotliwości projektu: ok. 1/4 rozmiaru 16-bitowego PCM, a gra nie resampluje przy ładowaniu. Zmierzony stosunek sygnału do szumu dla tonu 440 Hz: 46 dB.
- Bez zmian zostają: pliki już skompresowane (ogg, mp3), dźwięki eventów strumieniowanych, eventów zapętlonych (zakodowany dźwięk może być dłuższy o maksymalnie 7 próbek, więc pętla nie byłaby bezszwowa) i eventów z `"lossless": true`. Wyłącznik: `audio.project.json: "compressInBuilds": false`.
- **Odstępstwo od planu:** plan mówił o Vorbis / Opus i bankach na mapę. Koder Vorbis lub Opus to nowa zależność (libvorbis / libopus); ADPCM dekoduje miniaudio, które już jest, więc kompresja nie dodaje żadnej biblioteki. Kontenery banków nie są zrobione: mają sens razem z formatem paczek `AssetManager` (etap 4 planu).

## 10. Testy

`audio_tests` (256 sprawdzeń) i `steamaudio_tests` (45), bez karty dźwiękowej.

| Kryterium z planu | Test | Wynik |
|---|---|---|
| 500 one-shotów na sekundę bez dekodowania w klatce gry | `testVoices` | 0 plików zdekodowanych przez wątek wołający, 2 w tle |
| Budżet głosów nigdy nie przekroczony | `testVoices` | najwyżej 16 z 16 |
| Najgłośniejsze zawsze grają | `testVoices` | żadna instancja wirtualna nie jest głośniejsza od rzeczywistej o więcej niż premia histerezy |
| Pętla trzyma rytm przy klatce 500 ms | `testTiming` | odstępy 12000 ± 2 ramki przez 1,5 s bez `update()` |
| Mierniki dostępne z API | `testMixer` | peak 0,488 dla tonu o amplitudzie 16000 / 32768 |

`testTiming` miksuje w czasie rzeczywistym na własnym wątku; jeśli ten wątek zatnie się na ponad 80 ms (zajęta maszyna), test się pomija i to wypisuje.

## 11. GUI (etap 2)

Wspólne widgety w bibliotece edytora (`editor/include/me/editor/`), do użycia przez każdy pakiet:

| Nagłówek | Co daje |
|---|---|
| `Colors.h` | `ui::color(Role)` i `ui::seriesColor(n)`: kolory według znaczenia (głowica, pętla, zaznaczenie, miernik, fala), liczone z motywu. Nowy kod dźwięku nie ma ani jednego `IM_COL32`. |
| `Timeline.h` | `TimelineView`: czas ↔ piksele, zoom w miejscu kursora (Ctrl + kółko), przesuwanie (środkowy przycisk), linijka, siatka, głowica, przyciąganie do siatki i krawędzi, pasek przewijania; `BoxSelect`. |
| `CurveEditor.h` | `ui::curveEditor` (krzywa z punktów), `ui::levelMeter` (RMS, szczyt, lampka przesterowania, redukcja), `ui::fader` (tłumik w dB ze skalą konsolety). |

Okna pakietu `me.audio`:

- **Audio Mixer** (`AudioMixerWindow`): paski kanałów, efekty, wysyłki, drzewo szyn, mute / solo, mierniki na żywo, tryb snapshotów na tych samych tłumikach z odsłuchem. Dokument przez `AssetDocument` (Ctrl+S, cofanie); edycja jest słyszalna przed zapisem (`setMixerOverride`).
- **Audio Designer** (`AudioDesigner`): fale na klipach (`WaveformCache`: szczyty liczone na wątku roboczym i trzymane w `Library/AudioPeaks/`), głowica ustawiana w linijce i przewijanie w trakcie odtwarzania (`seek`), zaznaczanie wielu klipów i ramką, kopiuj / wklej / duplikuj, przenoszenie między ścieżkami, uchwyty fade'ów, solo ścieżek w podglądzie, automatyka w pasie pod ścieżką, podgląd 3D z góry, odsłuch i znaczniki błędów w przeglądarce, „Znajdź użycia”.
- **Inspektor eventu** edytuje dokument Designera (`AudioDesigner::drawInspector`): jedna ścieżka zapisu pliku.
- **Audio Profiler** (`AudioProfilerWindow`): wykresy czasu bloku miksu, głosów i pamięci, poziomy szyn w czasie, tabela grających eventów, nakładka w widoku sceny.

Odstępstwa od planu: profiler jest oknem pakietu `me.audio`, nie zakładką `me.profiler` (ten nie zależy od dźwięku, a profiler nie ma jeszcze API rozszerzeń dla pakietów). Oś czasu animacji, akcji i profilera nie korzysta jeszcze z `TimelineView` (etap 6 planu).

Sprawdzone w działającym edytorze (tryb tła, narzędzia MCP `editor_screenshot` / `editor_ui_action`): wszystkie trzy okna rysują się i reagują; autotest `--self-test undo` potwierdza cofanie w mikserze.

## 12. Czego nie ma

- Kolejki komend bez blokad (§4) i banków (§9).
- Mierników na ścieżkach eventu: miernik jest na szynach.
- Uchwytu `AudioWorld` zamiast `Owner = const void*`: wskaźnik został, ale `removeWorld` czyści cały stan świata.
- Asynchronicznego czytania siatek kolizji dla geometrii akustycznej: plik `.col` / `.hcol` jest czytany na wątku gry przy pierwszym pojawieniu się encji (do przeniesienia na `AssetManager`).
- Instancjonowanych siatek w Steam Audio: poruszona siatka jest budowana od nowa.
