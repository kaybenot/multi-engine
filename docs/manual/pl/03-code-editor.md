# Edytor kodu

Edytor silnika ma wbudowany edytor kodu C#. Otwiera pliki `.cs` po dwukliku w panelu Projekt, z konsoli (dwuklik na błędzie) i po utworzeniu skryptu. Jest szybki i wystarcza do większości pracy nad grą. Do dużych zmian możesz w każdej chwili otworzyć plik w VS Code (przycisk na pasku edytora albo Edycja → Ustawienia → Edytor kodu), a podpowiedzi i analizator działają tam tak samo.

## Co potrafi

- **Podpowiedzi** całego projektu: typy i metody silnika, twoje komponenty i systemy (także z innych projektów: kod z `Game.Shared` widać w `Game.Server` od razu, bez kompilacji), słowa kluczowe, nadpisywanie metod (`override` + spacja), szablony silnika (`component`, `serversystem`, `handler`, `query`, …).
- **Opis pod kursorem myszy**: sygnatura, opis z dokumentacji, parametry, wartość zwracana, przykład i to, czym dana rzecz jest dla silnika (komponent i które pola są replikowane, wiadomość i jej kierunek, system i gdzie działa).
- **Podpowiedź parametrów** przy wywołaniach, `new` i atrybutach, z opisem bieżącego parametru.
- **Błędy na żywo**: kompilator C#, reguły silnika ([reguły analizatora](rules.md)) i analizatory .NET. Czerwone podkreślenie to błąd, żółte ostrzeżenie, niebieskie kropki to wskazówka. Najedź na podkreślenie, żeby zobaczyć komunikat; F8 przechodzi do następnego problemu.
- **Szybkie poprawki** (Ctrl+.): dodanie brakującego `using`, poprawa literówki w nazwie, `partial` dla komponentu.
- **Nawigacja**: przejście do definicji (także do źródeł silnika), znajdowanie użyć, zmiana nazwy w całym projekcie, podświetlenie wszystkich wystąpień nazwy pod kursorem.
- **Formatowanie** dokumentu według `.editorconfig` projektu.

## Skróty

| Skrót | Działanie |
|---|---|
| Ctrl+S / Ctrl+Shift+S | zapisz / zapisz wszystkie |
| Ctrl+Z / Ctrl+Y (Ctrl+Shift+Z) | cofnij / ponów |
| Ctrl+X / Ctrl+C / Ctrl+V | wytnij / kopiuj / wklej (bez zaznaczenia: cała linia) |
| Ctrl+A | zaznacz wszystko |
| Ctrl+D | duplikuj linię (albo zaznaczenie) |
| Shift+strzałki, Ctrl+Shift+strzałki | zaznaczanie znakami / słowami |
| dwuklik / trzyklik | zaznacz słowo / linię |
| Alt+↑ / Alt+↓ | przenieś linię |
| Ctrl+Shift+K | usuń linię |
| Ctrl+/ | zakomentuj / odkomentuj |
| Tab / Shift+Tab | wcięcie / cofnij wcięcie (także zaznaczenia) |
| Ctrl+F / Ctrl+H | szukaj / zamień (F3, Shift+F3: następny, poprzedni) |
| Ctrl+G | idź do linii |
| Ctrl+Spacja | podpowiedzi |
| Ctrl+Shift+Spacja | podpowiedź parametrów |
| F12 / Ctrl+klik | przejdź do definicji |
| Shift+F12 | znajdź wszystkie użycia |
| F2 | zmień nazwę (w całym projekcie) |
| Ctrl+. | szybkie poprawki |
| F1 | dokumentacja nazwy pod kursorem |
| F8 / Shift+F8 | następny / poprzedni problem |
| Ctrl+Shift+F | sformatuj dokument |
| Ctrl+W | zamknij kartę |
| Ctrl+Tab | następna karta |
| Ctrl+kółko myszy | powiększ / pomniejsz tekst |

## Jak to działa

Podpowiedzi i analizę robi **serwer językowy silnika** (`bin/tools/Engine.Tools.dll lsp`). Edytor uruchamia go w tle przy otwarciu projektu, więc gdy otwierasz pierwszy plik, projekt jest już wczytany. Serwer używa Roslyna, czyli tego samego kompilatora, który buduje skrypty (z zainstalowanego .NET SDK), i wczytuje projekty `Game.*` dokładnie tak, jak widzi je `dotnet build`: z pakietami NuGet, ustawieniami i plikami `.editorconfig`. Stan serwera widać na pasku edytora kodu.

Serwer mówi standardowym protokołem LSP, więc można go podłączyć do innych edytorów (Neovim, Helix, Sublime): polecenie `dotnet <silnik>/bin/tools/Engine.Tools.dll lsp`, katalog główny to folder projektu gry.

**VS Code, Rider, Visual Studio** korzystają z własnych serwerów C#, ale reguły silnika działają w nich tak samo, bo są analizatorem dołączonym do każdego projektu gry (`Engine.Generators.dll`). Opisy w podpowiedziach też, bo silnik ma plik dokumentacji `Engine.Managed.xml`.

## Linter w wierszu poleceń

Te same błędy i ostrzeżenia, które pokazuje edytor, dla całego projektu (np. w CI):

```text
dotnet <silnik>/bin/tools/Engine.Tools.dll lint D:\Gry\MojaGra
dotnet <silnik>/bin/tools/Engine.Tools.dll lint D:\Gry\MojaGra --warnaserror
```

Kod wyjścia 1 oznacza błędy (albo ostrzeżenia z `--warnaserror`).

## Ustawienia reguł

Ważność dowolnej reguły (silnika, kompilatora, .NET) zmienisz w pliku `.editorconfig` w folderze projektu albo `Scripts/`:

```text
[*.cs]
dotnet_diagnostic.ME107.severity = none       # pola w systemach są u nas celowe
dotnet_diagnostic.CA1822.severity = none
```
