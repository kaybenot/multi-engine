# Kontrola wersji (git)

Git w edytorze: zobacz, co się zmieniło, zrób commit, przejrzyj historię, przełączaj i scalaj gałęzie, wysyłaj i pobieraj zmiany oraz opublikuj nowy projekt na GitHubie - bez wychodzenia z edytora. Używa `git` zainstalowanego na komputerze, więc repozytorium jest zwyczajne: działa na nim też wiersz poleceń, GitHub Desktop czy IDE, a logowanie przechodzi przez pomocnika git (Git Credential Manager za pierwszym razem otwiera przeglądarkę).

Nowe projekty dostają `.gitignore`, który pomija `Library/`, `Saved/` i wyniki budowania, oraz `.gitattributes` dla końców linii i plików binarnych.

## Przykład użycia

1. Okno → **Version control** (Ctrl+0). W projekcie bez gita: **Create git repository**.
2. **Changes** pokazuje zmienione, nowe i usunięte pliki (panel Projekt też je oznacza). Opisz, co się zmieniło i dlaczego, zostaw zaznaczone pliki, które chcesz, **Commit** - albo **Commit and push**.
3. **Remote**: ustaw adres pustego repozytorium (GitHub, GitLab, własny serwer) albo **Publish to GitHub**: nazwa, *Private*, gotowe.
4. Praca z innymi: **Fetch**, żeby zobaczyć nowości, **Pull**, żeby je zastosować (tylko fast-forward: gdy obie strony coś zmieniły, scal na gałęzi), **Push**, żeby wysłać swoje commity.
5. **Branches**: utwórz i przełącz (niezacommitowane zmiany idą z tobą, jeśli nie ma konfliktu), scal inną gałąź z bieżącą. Konflikty rozwiązujesz w edytorze kodu, potem commit.
6. **History**: graf commitów; prawy przycisk na commicie kopiuje jego hash.

Pasek stanu pokazuje gałąź i to, czy jest coś do commitowania albo wysłania.

## Uwagi

- Sceny są zapisywane przy commicie, więc commit zawsze zawiera to, co widzisz.
- Commituj `Assets/`, `Scripts/`, `ProjectSettings/`, `Packages/` i plik projektu; nigdy `Library/` (edytor go odbudowuje) ani `Saved/` (dane lokalne: baza trybu Play, prefs).
- Duże pliki binarne (tekstury, modele) najlepiej trzymać w Git LFS, ustawianym z wiersza poleceń gita.
