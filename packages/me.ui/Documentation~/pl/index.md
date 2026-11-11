# UI

Interfejs gry: menu, HUD-y, ekwipunki, okna dialogowe, tabliczki z nazwami nad postaciami. Nie jest to podejście „przeglądarkowe” jak UI Toolkit w Unity (HTML/CSS z kaskadą). Elementy wiesza się na **kotwicach** jak RectTransform, a tam, gdzie trzeba ułożyć coś obok siebie, używa się prostych **kontenerów** (wiersz, kolumna, siatka, zawijanie). Style to **klasy bez kaskady selektorów** i nazwane **kolory (tokeny)**. Z grą UI łączy się przez **EventBus** silnika i **bindingi** do komponentów.

| Gdzie | Co się dzieje |
|---|---|
| edytor | okno **Kreator UI** (Okno → UI → Kreator UI): hierarchia, płótno w dowolnej rozdzielczości (presety albo przeciąganie rogu ramki), przesuwanie i zmiana rozmiaru myszą, znaczniki kotwic, inspektor wszystkiego; podgląd dokumentu w inspektorze; UI widać w oknie Gra także poza trybem gry |
| klient | `UiSystem` w każdym świecie klienta: przed kodem gry bierze kliknięcia, pisanie i nawigację (gra ich już nie widzi), po kodzie gry liczy bindingi i reakcje; rysowanie nad sceną |
| serwer | nic: UI jest tylko po stronie klienta, jak kamera. Encje z UI mają `ClientOnly` |

## Pliki

| Plik | Co to jest |
|---|---|
| `Assets/UI/*.meui` | **dokument UI**: drzewo elementów z układem, stylem, treścią, bindingami, zdarzeniami i reakcjami; także szablon (wiersz listy, karta przedmiotu) |
| `Assets/UI/*.meuss` | **arkusz stylów**: tokeny kolorów i klasy wspólne dla wielu dokumentów (motyw gry) |
| `Assets/Fonts/*.ttf`, `*.otf` | czcionki (właściwość stylu *Font*) |

To JSON z kluczami w stałej kolejności, zapisujący tylko to, co różni się od wartości domyślnych, więc dobrze wygląda w diffach gita. Tworzy się je z menu *Create* (okno Projekt): **UI Document**, **UI Style Sheet** (z gotowym motywem do przerobienia). Dwuklik otwiera kreator UI.

## Elementy

`Panel` (pudełko: tło, ramka, cień, dzieci), `Text`, `Image` (rozciągnięty, *Fit*, *Fill* albo **9-slice**), `Button`, `Toggle`, `Slider`, `ProgressBar`, `InputField` (jedna linia, hasło, limit znaków, Tab przechodzi dalej), `ScrollView` (kółko myszy, pasek przewijania), `Dropdown`, `Template` (inny dokument wstawiony jako widżet) i `Spacer` (puste miejsce w wierszach i kolumnach).

Każdy element ma **nazwę**: po niej znajdują go kod, akcje i bindingi (`#Volume.value`). Nazwy powinny być unikalne w dokumencie, a kreator UI ostrzega o powtórzeniach.

## Układ i zmiana rozmiaru

- **Kotwice** (*Kotwica min / maks*) mówią, gdzie element wisi na rodzicu (0–1 jego wnętrza). Gdy min = max na danej osi, element ma stały rozmiar i *Pozycję* od punktu kotwicy (*Punkt obrotu* to punkt elementu, który tam siedzi). Gdy min ≠ max, element się rozciąga, a *Margines* odsuwa go od krawędzi. W inspektorze jest siatka 4 × 4 presetów jak w Unity (Shift ustawia też pozycję).
- **Kontenery** układają dzieci: *Wiersz*, *Kolumna* (z *Odstępem*, *Wyrównaniem* w poprzek i *Rozłożeniem* wzdłuż), *Siatka* (kolumny, stałe albo dopasowane komórki), *Zawijanie* (do następnej linii). Dziecko może mieć *Rośnij* (udział w wolnym miejscu), *Własne wyrównanie* albo *Ignoruj układ* (wraca na kotwice).
- **Auto** dopasowuje szerokość albo wysokość do zawartości: tekstu (z zawijaniem), obrazka, dzieci. *Min. / Maks. rozmiar* i *Proporcje* (np. 1 = kwadrat) ograniczają rozmiar.
- **Skalowanie** (Dokument → *Skalowanie*): dokument projektuje się w rozdzielczości referencyjnej (domyślnie 1920 × 1080), a na innym ekranie wszystko skaluje się jak w Canvas Scaler z Unity (*Dopasowanie*: 0 = za szerokością, 1 = za wysokością, 0,5 = średnia logarytmiczna). Tryb *Stały rozmiar* trzyma stały rozmiar w punktach.

Najprościej sprawdzić to w kreatorze UI: przeciągnij róg ramki płótna albo wybierz preset (4K, 21:9, telefon, pion). Układ przelicza się od razu.

## Style

Element pokazuje pierwszą znalezioną wartość każdej właściwości w kolejności: **styl własny** (inline), jego **klasy** (późniejsza wygrywa; klasy dokumentu wygrywają z klasami arkuszy), klasa nazwana jak **typ** (`Button` stylizuje wszystkie przyciski), styl wbudowany typu.

Właściwości: tło, kolor i grubość ramki, zaokrąglenie, przezroczystość (dziedziczona przez dzieci), kolor tekstu, czcionka, rozmiar, wyrównanie poziome i pionowe, zawijanie, obrazek z trybem i ramką 9-slice, odcień obrazka, kolor wypełnienia (suwaki, paski, przełączniki), kolor uchwytu, cień (kolor, rozmiar, przesunięcie) i **czas przejścia** (kolory płynnie przechodzą przy zmianie stanu).

**Stany** nakładają się na styl: *hover*, *pressed*, *focused*, *disabled*, *selected* (zaznaczony przełącznik, otwarta lista). Kolor może być **tokenem** (`$accent`): zmiana tokenu w arkuszu zmienia motyw całej gry.

## Połączenie z grą (ECS)

**Gra → UI: bindingi.** Wyrażenia liczone co klatkę:

```
Tekst:      HP {Health.current} / {Health.max}         ({x:%} procent, {x:1} jedno miejsce po przecinku, {x:t} czas m:ss)
Wartość:    Health.current / Health.max                (suwak, pasek postępu, lista)
Widoczny:   $inventoryOpen
Aktywny:    $gold >= 100
Klasa gdy:  danger  ←  Health.current < 20
```

`Komponent.pole` czyta komponent **encji źródłowej** dokumentu: samego dokumentu, gracza lokalnego (flaga *Bindingi gracza lokalnego*) albo dowolnej encji (`UiDocument.source`, `Ui.Open(..., source: e)`). Komponent można podać krótko (`Health` zamiast `Game.Health`), a wielkość liter pól nie ma znaczenia. `Transform.position.y` czyta oś wektora. `$nazwa` to zmienna dokumentu (`Ui.SetVar`, akcja *Ustaw zmienną*), `#Element.value | checked | text | visible` to inny element. Działają operatory `+ - * / %`, porównania, `&& || !`, `?:` i funkcje `min max clamp round floor ceil abs lerp upper lower len`.

**UI → gra: zdarzenia na EventBus.** Każde kliknięcie przycisku, zmiana przełącznika, suwaka, listy albo pola tekstowego, Enter w polu i anulowanie (Escape / East na padzie) to zdarzenie świata klienta. Obsługuje się je jak każde inne zdarzenie:

```csharp
[Handler]
void OnClick(in UiClicked e)
{
    if (e.Element == UiDocuments.MainMenu.Play) StartMatch();
    if (e.Element == UiDocuments.Shop.Buy) Buy(e.Tag);       // Tag: Ui.SetTag na wierszu listy
}

[Handler] void OnVolume(in UiValueChanged e) { if (e.Element == UiDocuments.Settings.Volume) SetVolume(e.Value); }
[Handler] void OnChat(in UiSubmitted e) => Net.Send(new Say(Ui.GetText(e.Document, e.Element)));
```

Do tego **akcje** ustawiane w kreatorze UI (sekcja *Zdarzenia*): *Wyślij zdarzenie* wysyła dowolne zdarzenie gry (np. `Game.StartMatch`) z polami (`$value`, `$tag`, `$document`, `$source`, `=wyrażenie`), *Pokaż*, *Ukryj*, *Pokaż / ukryj*, *Dodaj*, *Usuń*, *Przełącz klasę*, *Mignij klasą*, *Ustaw tekst*, *Ustaw zmienną*, *Ustaw fokus*, *Zamknij dokument*. Wiele menu nie potrzebuje więc ani linijki kodu.

**Reakcje** (sekcja *Reakcje*) działają w drugą stronę: „gdy przyjdzie `Game.DamageTaken` z `Entity = $source`, mrugnij klasą `hit`”. Pola zdarzenia są dostępne w akcjach jako `{event.Amount}`.

**Wejście.** UI dostaje wejście przed kodem gry. Kliknięcie w przycisk nie strzela w grze, pisanie w polu tekstowym nie rusza postacią, a dokument z flagą *Modalny* (menu pauzy) zabiera grze całe wejście. `Ui.PointerOverUi` i `Ui.Typing` mówią, co się dzieje. W dokumencie z włączoną **nawigacją** pad i strzałki przesuwają fokus między kontrolkami (najbliższa w danym kierunku albo wskazana w sekcji *Nawigacja*), Enter / South naciska, Escape / East anuluje. Suwaki reagują na lewo / prawo, a listy na górę / dół.

## Kod gry

Generator tworzy klasę **`UiDocuments`**: dla każdego `.meui` klasę z polem `Asset` i stałymi wszystkich nazwanych elementów (w Game.Client, odświeżaną przy budowaniu skryptów). Zmiana nazwy elementu daje błąd kompilacji, a nie cichy błąd.

```csharp
public sealed class HudSystem : ClientSystem
{
    EntityId _hud;

    public override void OnStart() =>
        _hud = Ui.Open(UiDocuments.Hud.Asset, flags: UiFlags.SourcePlayer | UiFlags.PassThrough);

    void ShowInventory(Item[] items)
    {
        Ui.ClearChildren(_hud, UiDocuments.Hud.Items);
        foreach (var item in items)
        {
            UiId row = Ui.Instantiate(_hud, UiDocuments.ItemRow.Asset, UiDocuments.Hud.Items);
            Ui.SetText(_hud, Ui.Find(_hud, row, "Name"), item.Name);
            Ui.SetImage(_hud, Ui.Find(_hud, row, "Icon"), item.Icon);
            Ui.SetTag(_hud, row, item.Id);
        }
    }
}
```

Pozostałe: `Ui.Close`, `Show` / `Hide` / `IsShown` (cały dokument), `SetVisible`, `SetEnabled`, `SetValue` / `GetValue`, `SetChecked`, `AddClass` / `RemoveClass` / `ToggleClass` / `Flash`, `Focus`, `SetOptions` (listy rozwijane), `SetVar`, `Destroy`, `Children`, `GetRect`, `Ui.Attach(encja, dokument)` (tabliczka w świecie 3D na encji).

## Dokumenty w świecie 3D

Flaga *W świecie 3D* rysuje dokument nad encją (`worldOffset`, domyślnie 2 m w górę): tabliczki z imionami, paski życia przeciwników, napisy nad NPC. Rozmiar zależy od odległości (`worldScale`: metry na jednostkę dokumentu) albo jest stały (*Stały rozmiar*). Dalej niż `maxDistance` dokument jest ukryty. Bindingi czytają komponenty tej encji, więc jeden plik `NamePlate.meui` z `{Name.text}` i `{Health.current}` obsłuży wszystkich przeciwników.

## Kreator UI

- **Pasek narzędzi**: zapis (Ctrl+S; zapisany plik od razu przeładowuje się wszędzie, także w trwającym trybie gry), cofnij / ponów (Ctrl+Z / Ctrl+Y), rozdzielczość (presety, własna), *Dopasuj* / *100%*, **Wypróbuj** (podgląd reaguje na kliknięcia, pisanie i kółko jak w grze, ale bez zdarzeń), obrysy elementów, *Dodaj do sceny* (encja z `UiDocument` i `ClientOnly`), *Dokument* (ustawienia całego dokumentu).
- **Hierarchia**: dodawanie (przycisk *Dodaj* albo prawy klik), przeciąganie zmienia kolejność i rodzica, prawy klik: duplikuj (Ctrl+D), owiń w grupę, przesuń, kopiuj / wklej jako JSON, usuń (Delete).
- **Płótno**: klik zaznacza, przeciąganie przesuwa (Ctrl: co 8 jednostek, strzałki: o 1, Shift o 10), uchwyty zmieniają rozmiar (przy rozciągnięciu marginesy), żółte trójkąty pokazują kotwice. Kółko myszy przybliża, środkowy przycisk przesuwa widok, róg ramki zmienia rozdzielczość.
- **Inspektor**: *Zawartość*, *Układ* (presety kotwic), *Styl* (zakładki stanów; zaznaczone właściwości są elementu, reszta pokazuje wartość dziedziczoną), *Bindingi* (z podświetleniem błędów składni), *Zdarzenia*, *Reakcje*, *Nawigacja*. W ustawieniach dokumentu: skalowanie, arkusze stylów, tokeny, klasy, zmienne, nawigacja i akcje anulowania.
- Arkusz `.meuss` otwiera się w tym samym oknie: tokeny i klasy z podglądem na przykładowych kontrolkach.

Komponent `UiDocument` w inspektorze ma flagi jako pola wyboru (*Niewidoczny*, *W świecie 3D*, *Stały rozmiar*, *Bindingi gracza lokalnego*, *Mysz przechodzi*, *Modalny*) i przycisk *Otwórz w kreatorze UI*. Menu Encja → UI tworzy ekran albo tabliczkę w świecie.

## Asystenci AI

Narzędzia MCP: `ui_document` (odczyt i zapis `.meui` / `.meuss` w całości, z opisem formatu, normalizacją i listą problemów, np. błędów bindingów) oraz `ui_status` (dokumenty widoczne w oknie Gra: drzewo elementów z prostokątami, tekstami, wartościami, fokusem i najechaniem).

## Rysowanie

UI rysuje się listami rysowania Dear ImGui nad obrazem sceny. Są tam zaokrąglone prostokąty, ramki, miękkie cienie, obrazki i tekst w dowolnej czcionce. ImGui 1.92+ wypieka glify w potrzebnym rozmiarze, więc tekst jest ostry przy każdej skali. Ta sama ścieżka działa w kliencie gry, w oknie Gra edytora i w kreatorze UI, więc podgląd wygląda tak samo jak gra.

## Przykład

Menedżer pakietów → UI → Przykłady → **Main Menu and HUD**: menu główne z nawigacją padem i panelem ustawień (przełącznik, suwak z etykietą na bindingu, lista, pole tekstowe), HUD z paskiem życia na bindingu do komponentu i reakcją na zdarzenie obrażeń, wspólny arkusz stylów oraz system C#, który to otwiera. Po imporcie zbuduj skrypty (Ctrl+R) i uruchom grę (F5).
