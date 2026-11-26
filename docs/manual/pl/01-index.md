# Wprowadzenie

> **Pierwszy raz w silniku?** Zacznij od [tutoriali](start.md): w pięciu krótkich częściach powstaje mała gra sieciowa, od pustego projektu do builda.

Dokumentacja Multi Engine składa się z tych części:

- **[Tutoriale](start.md)**: pierwsza gra krok po kroku. Najlepszy początek.
- **Podręcznik** (ta sekcja): jak pisać grę. Zacznij od [Skryptów C#](scripting.md), potem [Wejście i kamery](input-and-cameras.md) (akcje wejścia, kamery jako encje, widoki Scena i Gra), [Edytor kodu](code-editor.md), [Zapis danych](data.md) (baza danych, ustawienia graczy), [Gry jedno- i wieloosobowe](single-and-multiplayer.md) (serwer lokalny, menu startowe, pauza, zapis gry w slotach), [Od kliknięcia do punktu w świecie](click-to-world.md) (kursor → promień z kamery → punkt na navmeshu → cel jednostki) i [Edytor](editor.md) (foldery w hierarchii, pola assetów z typem, układ plików projektu, motywy, rozszerzenia edytora w C#) oraz [Obsługiwany sprzęt i poziomy grafiki](graphics-hardware.md) (Vulkan i WebGPU, poziomy Full i Compat, jak testować) i [Cienie i oświetlenie globalne](shadows-and-gi.md) (kaskady, cienie kontaktowe, oświetlenie z sond, koszt, typowe problemy) oraz [szukanie problemów z wydajnością i renderowaniem](performance.md) (statystyki i nakładka w grze, Profiler, Frame Debugger, czytelne passy własnych funkcji renderera) i [Co widzi źródło, cel i widz](source-target-watcher.md) (szybkie interakcje przez sieć: kto co widział i kiedy, kto sędziuje).
- **[Pakiety](../index.html#packages)**: silnik to mały rdzeń i pakiety (sieć, fizyka, renderowanie, baza danych, narzędzia edytora...). Każdy pakiet ma własne strony: co robi, czego potrzebuje, przykład użycia, przykłady do zaimportowania i jego API. [Jak działają pakiety](packages.md), w tym dodawanie własnych do skompilowanego silnika.
- **[Dokumentacja API](../api/index.html)**: każdy typ i każda składowa API C# silnika, z opisami, parametrami i przykładami. Jest generowana z komentarzy `///` w kodzie silnika przy każdym budowaniu (`build.bat`), więc zawsze odpowiada wersji, której używasz.
- **[Asystenci AI (MCP)](ai-assistants.md)**: Claude, Cursor albo VS Code podłączone do edytora pracują na scenie, skryptach i trybie gry przez narzędzia edytora i pakietów. [Praca z asystentem AI w tle](ai-in-background.md): edytor bez okna, fokusu i dźwięku, gdy Ty robisz coś innego.
- **[Reguły analizatora](rules.md)**: błędy, które silnik wykrywa już w trakcie pisania kodu (ME001…ME109), z wyjaśnieniem, dlaczego to błąd.

Pełny przewodnik po silniku (budowanie, edytor, sieć, fizyka, pakiety) jest w [Przewodniku po silniku](engine.md), czyli w README repozytorium.

## Skąd brać pomoc w trakcie pisania

W edytorze kodu silnika (i w VS Code, Riderze albo Visual Studio):

| Chcesz | Zrób |
|---|---|
| zobaczyć, co robi funkcja | najedź na nazwę myszą: opis, parametry, przykład |
| otworzyć pełną stronę dokumentacji | **F1** na nazwie (typ silnika → ta dokumentacja, typ .NET → Microsoft Learn, słowo kluczowe C# → opis języka) |
| podpowiedzi | pisz albo **Ctrl+Spacja** |
| parametry wywołania | wpisz `(` albo **Ctrl+Shift+Spacja** |
| przejść do definicji | **F12** albo Ctrl+klik (działa też dla kodu silnika) |
| poprawić błąd | **Ctrl+.** na podkreśleniu (np. brakujące `using`) |

Na stronach dokumentacji **Ctrl+K** albo `/` otwiera wyszukiwarkę: wpisz fragment nazwy, np. `world get` albo `sync`.

## Jak czytać strony API

Strona typu zaczyna się od deklaracji (jak w kodzie), opisu i przykładów. Dla komponentów jest tabela **Replikacja**: które pola trafiają do klientów i jak. Potem tabele składowych (konstruktory, właściwości, pola, metody) i ich szczegóły: sygnatura, parametry, wartość zwracana, wyjątki, uwagi, przykłady. Link **źródło** otwiera plik silnika w miejscu deklaracji.

Typy z grupy *Wnętrze silnika* służą samemu silnikowi (most C++ ↔ C#, hot reload). Gra ich nie używa.
