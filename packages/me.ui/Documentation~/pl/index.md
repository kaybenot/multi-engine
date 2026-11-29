# UI

Interfejs gry: menu, HUD-y, ekwipunki, okna dialogowe, tabliczki z nazwami nad postaciami. Nie układa stron jak przeglądarka (HTML/CSS z kaskadą). Elementy wiesza się na **kotwicach** w rodzicu, a tam, gdzie trzeba ułożyć coś obok siebie, używa się prostych **kontenerów** (wiersz, kolumna, siatka, zawijanie). Style to **klasy bez kaskady selektorów** i nazwane **kolory (tokeny)**. Z grą UI łączy się przez **EventBus** silnika i **bindingi** do komponentów.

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

`Panel` (pudełko: tło, ramka, cień, dzieci), `Text`, `Image` (rozciągnięty, *Fit*, *Fill* albo **9-slice**), `Button`, `Toggle`, `Slider`, `ProgressBar`, `InputField` (jedna linia, hasło, limit znaków, Tab przechodzi dalej), `ScrollView` (kółko myszy, pasek przewijania), `Dropdown`, `Template` (inny dokument wstawiony jako widżet), `Spacer` (puste miejsce w wierszach i kolumnach) i `Chart` (wartości w czasie, zob. *Wykresy*).

Każdy element ma **nazwę**: po niej znajdują go kod, akcje i bindingi (`#Volume.value`). Nazwy powinny być unikalne w dokumencie, a kreator UI ostrzega o powtórzeniach.

Klawisze w `InputField`:

| Klawisze | Działanie |
|---|---|
| ← / →, Home / End | ruch kursora (przy zaznaczeniu ← / → przechodzą na jego brzeg) |
| Shift + ← / → / Home / End | zaznaczanie |
| Ctrl + ← / → | skok o słowo (z Shift: zaznaczanie słowami) |
| Backspace / Delete | usuwa znak albo zaznaczenie |
| Ctrl + Backspace / Delete | usuwa słowo |
| Ctrl + A | zaznacza wszystko |
| Ctrl + C / X / V | kopiuj / wytnij / wklej (schowek systemowy; końce linii i tabulatory wklejają się jako spacje) |
| Enter / Escape / Tab | zatwierdzenie / wyjście z pola / następna kontrolka |

Wpisanie albo wklejenie tekstu zastępuje zaznaczenie, a `maxLength` liczy zaznaczenie jako wolne miejsce. Pola hasła nie da się skopiować ani wyciąć, a Ctrl + ← / → przechodzą na jego początek / koniec. AltGr (Ctrl + Alt, np. polskie ą, ę) wpisuje znaki i nigdy nie jest skrótem.

## Układ i zmiana rozmiaru

- **Kotwice** (*Kotwica min / maks*) mówią, gdzie element wisi na rodzicu (0–1 jego wnętrza). Gdy min = max na danej osi, element ma stały rozmiar i *Pozycję* od punktu kotwicy (*Punkt obrotu* to punkt elementu, który tam siedzi). Gdy min ≠ max, element się rozciąga, a *Margines* odsuwa go od krawędzi. W inspektorze jest siatka 4 × 4 presetów (lewo / środek / prawo / rozciągnij × góra / środek / dół / rozciągnij; Shift ustawia też pozycję).
- **Kontenery** układają dzieci: *Wiersz*, *Kolumna* (z *Odstępem*, *Wyrównaniem* w poprzek i *Rozłożeniem* wzdłuż), *Siatka* (kolumny, stałe albo dopasowane komórki), *Zawijanie* (do następnej linii). Dziecko może mieć *Rośnij* (udział w wolnym miejscu), *Własne wyrównanie* albo *Ignoruj układ* (wraca na kotwice).
- **Auto** dopasowuje szerokość albo wysokość do zawartości: tekstu (z zawijaniem), obrazka, dzieci. *Min. / Maks. rozmiar* i *Proporcje* (np. 1 = kwadrat) ograniczają rozmiar.
- **Skalowanie** (Dokument → *Skalowanie*): dokument projektuje się w rozdzielczości referencyjnej (domyślnie 1920 × 1080), a na innym ekranie wszystko się skaluje (*Dopasowanie*: 0 = za szerokością, 1 = za wysokością, 0,5 = średnia logarytmiczna). Tryb *Stały rozmiar* trzyma stały rozmiar w punktach.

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

### Wskaźnik: podpowiedzi, przeciąganie, menu kontekstowe

Każdy element, który przyjmuje wskaźnik (kontrolka, panel z tłem, obraz; nie taki z *Ignore pointer*), zgłasza, co wskaźnik z nim robi, jako zdarzenia obsługiwane w kodzie gry tak jak `UiClicked`:

| Zdarzenie | Kiedy | Pola |
|---|---|---|
| `UiPointerEntered` / `UiPointerExited` | wskaźnik wszedł nad element / zszedł z niego | `Document`, `Element`, `Tag` |
| `UiPointerPressed` | przycisk myszy został wciśnięty na elemencie | + `Button` (`UiPointerButton.Left` / `Right` / `Middle`), `X`, `Y` (jednostki dokumentu) |
| `UiPointerReleased` | przycisk został puszczony nad dokumentem (`Over`: na `Element`) albo po wciśnięciu na nim (`Began`: na `PressedElement`, `PressedTag`), gdziekolwiek jest wtedy wskaźnik | + `Button`, `X`, `Y` |

`Tag` to `Ui.SetTag` elementu albo najbliższego przodka, więc dane slotu przychodzą razem ze zdarzeniem. Kod sam ustawia elementy przez `Ui.SetPosition` i `Ui.SetSize` (elementy kładzione kotwicami: kontener rodzica *None* albo *Ignore layout*); `Ui.TryGetPointer` daje wskaźnik w jednostkach dokumentu, a `Ui.ElementAt` element w punkcie.

```csharp
// ekwipunek ze slotami: przeciągnij przedmiot ze slotu na slot, upuść poza oknem, żeby go wyrzucić
[Handler]
void OnPress(in UiPointerPressed e)
{
    if (e.Document != _bag || e.Button != UiPointerButton.Left) return;
    Ui.SetImage(_bag, UiDocuments.Bag.Drag, IconOf(slot: e.Tag));   // "Drag": kotwica i pivot w lewym górnym rogu, ignoruje wskaźnik
    Ui.SetVisible(_bag, UiDocuments.Bag.Drag, true);
}

public override void OnTick(float dt)
{
    if (Ui.TryGetPointer(_bag, out float x, out float y)) Ui.SetPosition(_bag, UiDocuments.Bag.Drag, x - 32, y - 32);
}

[Handler]
void OnRelease(in UiPointerReleased e)
{
    if (e.Document != _bag || e.Button != UiPointerButton.Left || !e.Began) return;
    Ui.SetVisible(_bag, UiDocuments.Bag.Drag, false);
    if (e.Over) Net.Send(new MoveItem((int)e.PressedTag, (int)e.Tag));
    else Net.Send(new DropItem((int)e.PressedTag));
}
```

Kliknięcie nadal przychodzi jako `UiClicked` (wciśnięcie i puszczenie na tym samym przycisku). Prawy i środkowy przycisk dają tylko te zdarzenia; nad UI gra nie widzi też ich wciśnięć.

## Wykresy

Element `Chart` rysuje wartości w czasie: **Linia**, **Obszar**, **Słupki** (słupek na wartość, np. czas każdej klatki), **Słupki skumulowane** (części całości: CPU i czekanie), **Histogram** (jak często wypadają wartości z każdego przedziału) i **Mini wykres** (mała linia bez osi, obok tekstu). Ma kotwice, kontenery i klasy jak każdy element i zmienia rozmiar razem z rodzicem.

- **Serie** (do 8): nazwa (legenda, kod) i **źródło**: nazwa statystyki lub metryki wydajności (`Frame time`, `FPS`, `CPU main thread`, `Ping`, `C# heap` albo metryka zarejestrowana przez pakiet lub grę, zob. `Performance` w podręczniku skryptów). Seria ze źródłem wypełnia się sama co klatkę, bez kodu; Kreator UI podpowiada nazwy. Bez źródła wypełnia ją kod.
- **Zakres**: *Automatyczny* (widoczne wartości), *Stały* (Min .. Max), *Automatyczny, co najmniej* (automatyczny, ale górna granica co najmniej Max: wykres czasu klatki, który zawsze pokazuje 33,3 ms).
- **Progi**: przerywane linie przy wartościach (16,7 ms = 60 FPS, 33,3 ms = 30 FPS) z podpisami; z **Kolorem według progów** słupki i linie przyjmują kolor najwyższego przekroczonego progu.
- **Okno** (ile wartości widać; najnowsza po prawej, starsze przesuwają się w lewo), *Przedziały* (histogram), *Siatka*, *Podpisy osi*, *Legenda* (nazwy i najnowsze wartości), *Wartość pod kursorem*, *Jednostka*, *Grubość linii*.
- **Styl**: tło elementu, `borderColor` (siatka), `color` i `fontSize` (podpisy), `fillColor` (pierwsza seria). Tokeny kolorów `chart1` .. `chart6` (paleta serii) i `chartGood` / `chartWarn` / `chartBad` (według progów) tworzą motyw w `.meuss`; seria i próg mogą mieć własny kolor albo token.

W Kreatorze UI wykres pokazuje przykładowe wartości w seriach wypełnianych przez kod, a w seriach ze źródłem statystyki samego edytora.

Z kodu (bez alokacji przy aktualizacji co klatkę):

```csharp
var chart = Ui.Chart(_hud, UiDocuments.Hud.Economy);
var gold = chart.Series("Gold");             // seria z dokumentu albo nowa
gold.Push(player.Gold);                      // najnowsza wartość
chart.Series("Prices").SetData(prices);      // cała tablica (ReadOnlySpan<float>)
chart.SetWindow(600);                        // ile wartości widać
```

Wykresy rysują się razem z resztą UI w tej samej liście rysowania (linie, czworokąty, tekst czcionką UI): bez własnej tekstury ani passa, na każdym poziomie renderera i każdym API graficznym.

## Nakładka debug

`DebugHud` rysuje teksty, wartości, metryki i wykresy w rogu widoku gry bez dokumentu, do szybkich sprawdzeń. Wywołuj co klatkę z systemu klienta:

```csharp
DebugHud.Value("Enemies", enemies.Count);
DebugHud.Metric(ai);                                    // AI 1.2 ms  avg 1.1  p99 2.4
DebugHud.Graph("Frame", Stat.FrameTime, ChartKind.Bars, max: 33.3f, warn: 16.7f, bad: 33.3f);
DebugHud.Graph("Ping", Stat.Ping);
DebugHud.SetCorner(HudCorner.TopRight);
```

W edytorze jest zawsze. W buildzie gry tylko z **Ustawienia projektu → Player → Nakładka debug w buildach** albo gdy klient startuje z `--debug-hud`; inaczej jej wywołania nic nie robią (`DebugHud.Available`).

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

**Performance Overlay**: nakładka wydajności do skopiowania i przerobienia. Skrót (akcja wejścia `Debug/PerformanceOverlay`, gracz może ją przypisać po swojemu; bez niej F2) przełącza *wyłączona → FPS → kompaktowa → pełna*, Shift + skrót przenosi ją do następnego rogu. Pełny widok ma słupki czasu klatki kolorowane progami, rozbicie klatki (CPU i czekanie skumulowane), ping, pamięć i ostatnie skoki z przyczynami. Wykresy są powiązane ze statystykami w `PerformancePanel.meui`; `PerformanceOverlaySystem.cs` tylko przełącza poziomy i rogi i wpisuje linie tekstu. Poradnik *Własna nakładka wydajności w grze* buduje mniejszą krok po kroku.
