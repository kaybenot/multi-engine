# Dźwięk

Dźwięk w grze zorganizowany jak projekt FMOD Studio, tylko wbudowany w silnik. Wszystko, co dotyczy dźwięku, leży w osobnym folderze projektu **`Audio/`**, obok `Assets/` i `Scripts/`. Kod gry nie odtwarza plików, tylko **eventy dźwiękowe** (`.audioevent`). Event mówi, które dźwięki grać i jak: losowanie, głośność, wysokość, pętla, odległość 3D i limity głosów.

| Gdzie | Co się dzieje |
|---|---|
| edytor | folder `Audio/`, inspektor eventu z podglądem (też w 3D), okno **Audio Mixer**, Project Settings → Audio, okręgi zasięgu emitera w widoku sceny |
| serwer | nie gra niczego. Ustawia komponent [AudioEmitter](api:AudioEmitter) ([Audio.Play](api:Audio.Play) / [Audio.Stop](api:Audio.Stop)), który replikuje się jak każdy komponent |
| klient | gra eventy emiterów i te z [Audio.PlayOneShot](api:Audio.PlayOneShot) / [Audio.Start](api:Audio.Start), słyszy przez [AudioListener](api:AudioListener) (albo kamerę) |
| wątek audio | miniaudio dekoduje i miksuje, a dźwięki 3D przechodzą przez spatializer: Steam Audio (pakiet `me.audio.steamaudio`) albo wbudowaną panoramę |

## Folder Audio/

Edytor tworzy go przy pierwszym otwarciu projektu z tym pakietem:

```
Audio/
  audio.project.json   częstotliwość, rozmiar bloku, limit głosów, ustawienia spatializera (Project Settings → Audio)
  Mixer.json           szyny: Master + Music, SFX, Ambience, UI (okno Audio Mixer)
  Sources/             pliki dźwiękowe: wav, ogg, flac, mp3 (dowolne podfoldery)
  Events/              eventy dźwiękowe *.audioevent
```

Dźwięki poza `Audio/` (np. w `Assets/`) są w złym miejscu. Pokazuje to Tools → Check Project Layout, a przeciągnięte do edytora pliki dźwiękowe same trafiają do `Audio/Sources`. Pliki mają `.meta` z id assetu jak wszystko inne, więc zmiana nazwy czy przeniesienie nie psują referencji. Build gry kopiuje `Audio/` tylko do klienta.

## Eventy dźwiękowe

Projekt → Create → **Audio Event** (albo prawy klik na dźwięku → *Create Audio Event*). Inspektor eventu:

- **Dźwięki** z playlistą: *Losowo* (z wagami i bez powtórki z rzędu), *Tasowanie* (każdy raz na rundę), *Po kolei*. Pliki można przeciągać na listę.
- **Głośność i wysokość**: dB i półtony, z losowaniem przy każdym odtworzeniu (kroki, strzały i uderzenia nie brzmią mechanicznie). Do tego *Pętla*, *Strumień* (muzyka, długie ambienty) i **szyna** z `Mixer.json`.
- **3D**: min / maks. odległość, krzywa spadku (*Odwrotna* realistyczna, *Liniowa* do zera, *Brak*), *Mieszanie przestrzenne* (0 = 2D), **HRTF** (binauralnie na słuchawki) albo zwykła panorama, pochłanianie przez powietrze. Wyłączone *Dźwięk 3D* = 2D (UI, muzyka).
- **Głosy**: maks. instancji (co zrobić, gdy pełno), odstęp między odtworzeniami, wejście i wyciszenie.
- **Podgląd**: przycisk Graj gra to, co właśnie edytujesz. Z zaznaczonym *3D* ustawiasz kierunek i odległość źródła wokół siebie. Zmiany słychać od razu, także w trybie Play.

Pliki są w JSON, więc dobrze wyglądają w diffach gita, a narzędzie MCP `audio_event` pozwala asystentowi AI tworzyć je i zmieniać.

## Przykład użycia

```csharp
// Scripts/Shared/Sounds.cs: eventy jako pola komponentu, przeciągane w inspektorze
[Component]
public partial struct Sounds : IComponent
{
    [AssetType(AssetKind.AudioEvent)] public AssetRef Footstep;
    [AssetType(AssetKind.AudioEvent)] public AssetRef DoorOpen;
    [AssetType(AssetKind.AudioEvent)] public AssetRef Click;
}

// Scripts/Client/FootstepSystem.cs: klient gra dźwięki sam (nic nie leci przez sieć)
Audio.PlayOneShot(sounds.Footstep, World.Get<Transform>(player).Position);
Audio.PlayOneShot(sounds.Click);                         // bez pozycji: 2D
var engine = Audio.Start(car.EngineLoop, carEntity);      // podąża za encją
engine.SetPitch(1f + speed / 40f);
engine.Stop();                                            // z wyciszeniem eventu

// Scripts/Server/DoorSystem.cs: serwer ustawia emiter, każdy klient w zasięgu go zagra
Audio.Play(door, sounds.DoorOpen);
Audio.Stop(door);

// menu opcji (klient)
Audio.SetBusVolume("Music", 0.5f);
```

Emitery w scenie: Entity → Audio → **Audio Emitter**. *Graj na starcie* odtwarza event, gdy klient dostaje encję: ambienty, ogniska, maszyny. *Dograj po zniszczeniu* pozwala dźwiękom dograć do końca, gdy encja znika. Domyślnie wtedy się wyciszają. Słuchacz to encja z **AudioListener** (najwyższy priorytet). Bez niej słychać z kamery, która rysuje.

## Tryb Play i kilku klientów

W trybie Play słychać tylko klienta pokazanego w widoku Game (przełącznik *Client N*). Podglądy z edytora słychać zawsze. Po wyjściu z trybu Play dźwięki klientów milkną.

## Ograniczenia tej wersji

- `Audio.PlayOneShot` na serwerze nic nie robi. Dźwięk wywołany przez serwer to `Audio.Play(encja)`. Gracz, który wejdzie w zasięg później, usłyszy emiter z *Graj na starcie* od początku, co jest dobre dla pętli, ale nie dla jednorazowych dźwięków. Jednorazowe dźwięki serwera przez RPC to następny etap.
- Pliki są dekodowane przy pierwszym odtworzeniu (krótka przerwa przy dużych plikach). Muzykę i długie ambienty oznacz jako *Strumień*.
- Następne etapy: timeline i parametry eventów (jak w FMOD), snapshoty, generowane stałe `AudioEvents` w C#, okluzja, odbicia i pogłos ze Steam Audio, banki w buildzie.
