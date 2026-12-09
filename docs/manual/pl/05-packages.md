# Pakiety

Multi Engine to mały **rdzeń** i **pakiety**. Rdzeń zna tylko światy, encje i komponenty, zdarzenia, zasoby, sceny, ustawienia projektu oraz to, jak znaleźć, załadować i przełączać pakiety; cała reszta - sieć, fizyka, renderowanie, skrypty C#, baza danych, narzędzia edytora - to pakiety. Każdy pakiet ma w tej dokumentacji własną stronę (zob. [stronę główną](../index.html#packages)): czego potrzebuje, przykład użycia, przykłady do zaimportowania i jego API.

## Włączanie i wyłączanie pakietów

Ustawienia projektu → **Pakiety** pokazuje pakiety silnika, każdy z przełącznikiem; Narzędzia → **Menedżer pakietów** pokazuje te same pakiety ze szczegółami, zależnościami, dokumentacją i przykładami, a także pakiety zainstalowane w projekcie.

Pakiet deklaruje w `package.json`, czego potrzebuje, np. Fizyka potrzebuje Netcode. Włączenie pakietu włącza to, czego potrzebuje; pakiet, którego potrzebuje inny, zostaje włączony (Package Manager mówi dlaczego). Zakresy wersji są sprawdzane przy otwieraniu projektu.

Każdy pakiet mówi też, **gdzie działa**: na serwerze gry, w kliencie gry i/lub w edytorze. Build gry zawiera tylko pakiety danej strony: serwer dedykowany nie ma renderera, klient nie ma bazy danych, a pakiety tylko dla edytora (Shader Graph, import modeli, modeler, kontrola wersji) nie trafiają do żadnego buildu.

## Pakiety projektu

Projekt może mieć własne pakiety w `Packages/<id>/`: zainstalowane z gita, folderu albo rejestru (Package Manager → **+ Dodaj**) albo po prostu folder, który zrobisz sam. Opisuje je ten sam `package.json`:

```text
Packages/com.mystudio.inventory/
  package.json                 id, wersja, zależności, gdzie działa
  Scripts/Shared|Server|Client C# kompilowany razem z grą
  Native/CMakeLists.txt        C++ budowany przez edytor z SDK silnika (opcjonalnie)
  Plugins/windows-x64/         gotowe biblioteki natywne (opcjonalnie, zamiast Native/)
  Plugins/Managed/             gotowe assembly C# wymienione w "managed" (opcjonalnie)
  Documentation~/en|pl/        strony tego pakietu (najpierw index.md)
  Samples~/<Przykład>/         przykłady do zaimportowania (Menedżer pakietów → Przykłady → Importuj)
```

```json
{
  "id": "com.mystudio.inventory",
  "displayName": "Inventory",
  "version": "1.2.0",
  "engine": "0.4.0",
  "category": "Gameplay",
  "description": "Items, stacks and containers, replicated to their owners.",
  "dependencies": { "me.netcode": "^0.4.0", "me.database": "^0.4.0" },
  "contexts": ["server", "client", "editor"],
  "native": ["runtime"],
  "managed": ["MyStudio.Inventory"],
  "samples": [ { "displayName": "Chest", "description": "A chest players can open.", "path": "Samples~/Chest" } ]
}
```

Zakresy wersji: `^1.2.0` (ta sama wersja główna), `~1.2.0` (ta sama pomniejsza), `>=1.0.0`, `=1.2.3`, `*`.

## Dodawanie do skompilowanego silnika, bez jego źródeł

Tak - po to są pakiety. Silnik otrzymany w postaci skompilowanej (edytor, pliki wykonywalne i **SDK**: nagłówki, biblioteki importu i pliki CMake) przyjmuje nowe pakiety bez przebudowy:

- **Tylko C#**: skrypty w `Packages/<id>/Scripts/...` (kompilują się z grą) albo gotowe assembly w `Plugins/Managed/`, wpisane w `"managed"`. Nic więcej nie trzeba.
- **C++**: napisz `Native/CMakeLists.txt` z `find_package(MultiEngine)` i `me_add_package(...)`. Edytor sam go zbuduje (Package Manager → **Budowanie**, a sam przy otwarciu projektu ze zmienionymi źródłami) do `Library/PackageBuilds/<id>` i załaduje `<id>.dll` / `<id>.editor.dll`. Pakiet zbudowany pierwszy raz jest ładowany od razu; taki, którego biblioteka jest już w użyciu, buduje się obok niej i ładuje przy następnym starcie edytora (załadowanej biblioteki nie da się podmienić). **Narzędzia → Narzędzia budowania** pokazują, czy na tym komputerze są kompilator, CMake i SDK silnika, budują zmienione pakiety, a w kopii ze źródłami przebudowują też sam silnik i restartują edytor (asystenci AI: `build_environment`, `packages_build`, `engine_rebuild`). Możesz też zbudować go sam i dostarczyć tylko biblioteki w `Plugins/windows-x64/` - wtedy użytkownik nie potrzebuje nawet kompilatora.

```cmake
# Packages/com.mystudio.inventory/Native/CMakeLists.txt
cmake_minimum_required(VERSION 3.20)
project(Inventory CXX)
find_package(MultiEngine REQUIRED)       # SDK silnika
me_add_package(
    TARGET inventory
    SOURCES src/InventoryPackage.cpp
    RUNTIME_FACTORY createInventoryPackage)   # czyta ../package.json: nazwa, zależności, punkt wejścia
```

Biblioteka runtime udostępnia jeden obiekt dziedziczący po `me::Package` (komponenty, ustawienia) i może dziedziczyć po interfejsach innych pakietów, np. `me::NetcodeHooks`, żeby dowiadywać się o światach serwera i klienta. Biblioteka edytora (`EDITOR_FACTORY`) dziedziczy po `me::editor::EditorPackage`: menu, okna, widżety inspektora, rysowanie w widoku sceny, strony ustawień, importery zasobów. Silnik sprawdza wersję ABI pakietu przy ładowaniu biblioteki, więc pakiet zbudowany dla innej wersji silnika zostaje odrzucony z czytelnym komunikatem zamiast wysypać program.

Pakiety buduje się tym samym kompilatorem co silnik (na Windowsie: Visual Studio 2022 albo jego Build Tools) i w tej samej konfiguracji (Debug / Release).

## Dokumentacja i przykłady pakietu

Napisz `Documentation~/en/index.md` (i `pl/index.md`): tytuł, do czego służy pakiet i sekcję **Przykład użycia** z kodem. Kolejne pliki `.md` stają się kolejnymi stronami; typy API linkuj jako `[Tekst](api:NazwaTypu)`, inne pakiety jako `[Tekst](package:me.physics)`. Strona dokumentacji sama dokłada fakty o pakiecie (zależności, gdzie działa, biblioteki), jego przykłady i API C#.

Przykład to folder w `Samples~` wymieniony w `"samples"`. Import kopiuje go do `Assets/Samples/<pakiet>/<przykład>`, gdzie użytkownik może go zmieniać; C# z jego folderów `Scripts/Shared|Server|Client` kompiluje się z grą.

## Narzędzia dla asystentów AI

Część edytorowa pakietu może dodać narzędzia, których używają asystenci AI podłączeni do edytora przez MCP (`EditorPackage::registerTools`). C# pakietu i gry robi to atrybutem `[EditorTool]`. Opis i przykłady: [Asystenci AI (MCP)](ai-assistants.md).
