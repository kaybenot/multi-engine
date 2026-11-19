# 1. Pierwsza scena

Utworzysz projekt, poznasz okna edytora i zbudujesz prostą planszę: podłogę, słońce i kamerę. Na koniec uruchomisz tryb gry.

## Nowy projekt

1. Uruchom edytor. Startuje od **huba projektów** (listy twoich gier).
2. Kliknij **Nowy projekt...**, wpisz nazwę `PierwszaGra` i wybierz folder (**Wybierz...**). Projekt to zwykły folder, najlepiej obok silnika, a nie w nim.
3. Zostaw zaznaczone **Utwórz repozytorium git**: gra ma własne repozytorium, osobne od silnika.
4. **Utwórz**. Edytor tworzy projekt z szablonu i go otwiera.

Pod polem nazwy widać **przestrzeń nazw C#** (`PierwszaGra`). Tej nazwy używają skrypty z kolejnych części.

## Okna edytora

| Okno | Do czego |
|---|---|
| **Scena** | widok 3D. PPM + WASD/QE: lot kamerą, LPM: zaznaczanie, W/E/R: przesuń / obróć / skaluj, F: pokaż zaznaczoną encję |
| **Gra** | to, co widzi gracz (zakładka obok Sceny) |
| **Hierarchia** | encje otwartej sceny |
| **Inspektor** | komponenty zaznaczonej encji (albo ustawienia zaznaczonego pliku) |
| **Projekt** | pliki projektu: `Assets/` (zawartość) i `Scripts/` (C#) |
| **Konsola** | logi i błędy |

Okna można przeciągać i łączyć w karty. **Okno → Przywróć układ okien** wraca do układu startowego.

Scena `Assets/Scenes/Main.scene` ma na starcie jedną encję: **Main Camera**. Zaznacz ją w Hierarchii. Inspektor pokaże jej komponenty:

- `Transform`: pozycja, obrót, skala. Ma go prawie każda encja.
- `Camera`: pole widzenia, zakres, kolor tła.
- `ClientOnly`: tej encji nie ma na serwerze. Każdy klient tworzy własną kopię kamery i steruje nią sam.

Tak wygląda każda rzecz w grze: encja i lista komponentów. Nie ma „typów obiektów”.

## Podłoga

1. **Encja → Obiekt 3D → Sześcian**. Pojawia się sześcian 1 m, stojący na ziemi przed kamerą widoku sceny.
2. W Inspektorze zmień nazwę na `Floor` (pole na górze albo F2 w Hierarchii).
3. W `Transform` ustaw **Pozycja** `0, -1, 0` i **Skala** `30, 1, 30`. Sześcian stoi podstawą na swojej pozycji, więc górna ściana jest teraz na wysokości 0.
4. W komponencie `Model` zmień **Kolor** (tint) na szary albo zielony.
5. **Dodaj komponent → Silnik → Collider**. Collider bez `RigidBody` to statyczna przeszkoda: po tej podłodze będzie można chodzić. Kliknij **Dopasuj do modelu**, żeby kształt kolizji pokrył sześcian.

Nowy `Model` (także z **Dodaj komponent**) ma od razu wbudowaną siatkę **Cube** i materiał **Default Lit**; obie wartości widać w inspektorze i można je zmienić w pickerze. Wyczyszczona siatka nie rysuje niczego, a wyczyszczony albo zepsuty materiał pokazuje fioletowo-czarną szachownicę błędu. Własne modele (FBX, glTF, OBJ) wystarczy przeciągnąć do okna Projekt, a potem z Projektu do Sceny.

## Światło

1. **Encja → Światło → Światło kierunkowe (słońce)**. Słońce świeci wzdłuż osi „do przodu” encji, więc kierunek zmienia się obrotem (narzędzie E w Scenie).
2. **Encja → Światło → Światło otoczenia (niebo)**: rozproszone światło, żeby strony w cieniu nie były czarne.
3. (Opcjonalnie) **Encja → Volume → Globalny volume (niebo, mgła, auto ekspozycja)**: niebo zamiast jednolitego tła i automatyczna ekspozycja.

## Kamera gracza

`Main Camera` to kamera gracza. Z szablonu stoi w punkcie `0, 6, 12` i patrzy lekko w dół (**Pitch** około −23°), czyli na środek planszy. Zakładka **Gra** pokazuje, co widzi, także poza trybem gry. Jeśli chcesz inny kadr, zmień jej `Transform` w Inspektorze albo przesuń ją gizmem w Scenie (W: przesuwanie, E: obrót). Kąty w Inspektorze są w stopniach.

## Zapisz i uruchom

1. **Ctrl+S** zapisuje scenę.
2. **F5** (albo **> Graj** na górnym pasku) uruchamia tryb gry: serwer i klienta w jednym procesie. Okno Gra pokazuje obraz klienta.
3. Pasek Hierarchii ma teraz listę światów: serwer i każdy klient. Przełącz ją na klienta i z powrotem na serwer: na serwerze nie ma kamery (bo jest `ClientOnly`), a u klienta jest. Hierarchia, Inspektor i Scena pokazują zawsze wybrany świat.
4. **F5** jeszcze raz zatrzymuje grę. Wszystko, co zmieniłeś w trakcie gry, znika, a scena wraca do stanu sprzed uruchomienia.

> Tryb gry nie zapisuje sceny na dysk. Uruchamia to, co jest w edytorze, także niezapisane zmiany.

## Co dalej

Plansza stoi, ale nic się na niej nie dzieje. W [następnej części](first-script.md) napiszesz pierwszy komponent i system w C#.
