# Zacznij tutaj

Te tutoriale prowadzą od pustego projektu do małej gry sieciowej: kilku graczy biega po planszy, zbiera monety, a serwer pilnuje zasad i zapisuje wynik w bazie danych. Każda część zajmuje 10–20 minut i kończy się czymś, co da się uruchomić. Najlepiej przejść je po kolei.

| Część | Czego się nauczysz |
|---|---|
| [1. Pierwsza scena](first-scene.md) | hub projektów, okna edytora, encje i komponenty, światło i kamera, tryb gry (F5) |
| [2. Pierwszy skrypt](first-script.md) | komponent i system serwera w C#, hot reload, co trafia do klientów (`[Sync]`) |
| [3. Postać gracza](player.md) | prefab, pojawianie się gracza, sterowanie z predykcją, kamera za postacią, dwóch klientów naraz |
| [4. Monety](coins.md) | wiadomości RPC w obie strony, sprawdzanie na serwerze, zdarzenia, pola widoczne tylko dla właściciela |
| [5. Zapis i build](saving-and-build.md) | baza danych bez SQL, okno Baza danych, gotowy serwer i klient poza edytorem |
| [6. Gra jednoosobowa](singleplayer.md) | serwer lokalny, menu główne (`Session`), pauza, zapis w slotach, powrót do gry wieloosobowej |
| [7. Pierwszy NPC chodzący po navmeshu](first-npc.md) | navmesh (bake), agent `NavAgent`, `Navigation.SetDestination`, debug agentów w trybie gry |
| [8. Własna nakładka wydajności w grze](performance-overlay.md) | `Performance` (FPS, czas klatki, ping, własne metryki), `DebugHud`, `Chart` w dokumencie UI, gotowa nakładka, `--benchmark` |
| [9. Pierwsza własna animacja](first-animation.md) | klip z kluczami w edytorze, ścieżki pól i kości, eventy klipu, ten sam ruch u wszystkich klientów bez ruchu w sieci |
| [10. Szybkie interakcje w sieci](fast-interactions.md) | akcje z oknami (`.action`), wejścia z czasem, interakcja oceniana tak, jak widział ją cel, predykcja wyniku, zatrzymanie elastyczne |

## Zanim zaczniesz

- Silnik jest zbudowany (`build.bat`) albo masz rozpakowaną paczkę z `MultiEngine.bat`. Edytor uruchamiasz przez `build.bat editor` albo `MultiEngine.bat`.
- Znasz podstawy C# (klasy, struktury, pętle). Nie musisz mieć doświadczenia z silnikami gier ani z programowaniem sieciowym.
- Edytor może być po polsku albo po angielsku (Edycja → Ustawienia → Język). Tutoriale podają nazwy po polsku, a angielskie w nawiasie tam, gdzie łatwo się pomylić.

## Trzy rzeczy, które warto wiedzieć od razu

**1. Encje, komponenty, systemy (ECS).** Nie ma klas obiektów gry z własną metodą aktualizacji. **Encja** to sam numer. **Komponent** to paczka danych przypięta do encji (pozycja, model, HP). **System** to kod, który co klatkę przechodzi po encjach z danymi komponentami i coś z nimi robi. Przeciwnik to więc encja z komponentami `Transform`, `Model` i np. `Health`, a jego zachowanie to system, który czyta `Health`.

**2. Serwer decyduje, klient pokazuje.** Każda gra jest sieciowa, nawet gdy gra jedna osoba: klient gry jednoosobowej uruchamia serwer we własnym procesie (serwer lokalny) i rozmawia z nim przez pamięć. Serwer liczy całą logikę i wysyła klientom to, co widzą. Klient zbiera wejście gracza, rysuje i odtwarza efekty. Tryb gry w edytorze (F5) uruchamia serwer i klientów w jednym procesie, więc od pierwszej minuty widzisz grę tak, jak zobaczą ją gracze.

**3. Trzy foldery skryptów.** To, gdzie leży plik, decyduje, kto go dostaje:

| Folder | Co tam piszesz | Kto to dostaje |
|---|---|---|
| `Scripts/Shared` | komponenty, wiadomości, zdarzenia | serwer i klient |
| `Scripts/Server` | logika gry (`ServerSystem`) | tylko serwer |
| `Scripts/Client` | sterowanie, kamera, efekty (`ClientSystem`) | tylko klient |

Kod serwera nigdy nie trafia do graczy, więc nie da się go podejrzeć ani zmienić po stronie klienta.

## Gdy coś nie działa

- **Konsola** (Ctrl+Shift+C) pokazuje błędy kompilacji i wyjątki z kodu gry. Dwuklik na błędzie otwiera plik w tej linii.
- W edytorze kodu najedź myszą na nazwę, żeby zobaczyć opis, albo naciśnij **F1**, żeby otworzyć jej stronę w dokumentacji.
- Edytor podkreśla kod, który się kompiluje, ale nie zadziała w grze (reguły [ME1xx](rules.md)), i mówi dlaczego.
- Pełny opis każdej części silnika jest w [Podręczniku](scripting.md) i na stronach pakietów.
