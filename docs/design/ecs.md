# Magazyn encji (ECS): tablica rzadka, uchwyty komponentów, widoki

Dokument projektowy i pomiary etapu 7 planu z audytu architektury (listopad 2026). Kod: `core/include/me/world/World.h`, `ComponentRegistry.h`; benchmark: `tests/ecs_bench.cpp`; testy: `world storage` w `tests/engine_tests.cpp`.

## 1. Co było nie tak

| Problem | Skutek |
|---|---|
| Indeks puli komponentów (`encja → miejsce w puli`) i tabela encji to `std::unordered_map`. | Każde `get()`, `alive()`, `owner()` to haszowanie i skok po pamięci. |
| `registry.id<T>()` szukało w mapie po `std::type_index`. | `world.get<T>(e)` kosztowało ok. 55 ns, z czego samo `get` 14 ns. |
| `find(name)` / `idOf(name)` budowało `std::string` do wyszukania. | Alokacja przy każdym z ok. 114 wywołań `idOf("…")` w kodzie runtime, wielu co klatkę. |
| C++ nie miało zapytania po kilku komponentach (C# ma `World.Query<A, B>`). | Kod łączył pule ręcznie: `forEachWith(A)` + `get(B)`. |

## 2. Co się zmieniło

**Stronicowana tablica rzadka** (`detail::SparsePages`). Identyfikator encji jest indeksem: strona ma 1024 identyfikatory, strony istnieją tylko tam, gdzie są encje, a strona, z której zniknęła ostatnia encja, jest zwalniana (identyfikatory nie są używane ponownie, więc nie będzie już potrzebna). Dwa zakresy identyfikatorów (serwerowe od 1, lokalne klienta od `kFirstLocalEntity`) mają osobne tablice stron. `find()` to dwa odczyty tablicy, bez haszowania i bez alokacji.

- Pula komponentów: gęsta tablica danych i encji jak dotąd, a indeks `encja → miejsce` to `SparsePages<uint32_t>`.
- Tabela encji: rekordy zostają w mapie (jej kolejność to kolejność `forEachEntity`, która została bez zmian, bo zależy od niej istniejący kod), a `SparsePages<EntityRecord*>` znajduje rekord bez haszowania (`alive`, `owner`, `componentsOf`, `add`, `destroy`).
- `World` nie daje się już kopiować (nikt tego nie robił).

**Identyfikator komponentu po typie C++.** `registry.id<T>()` pyta raz na typ i bibliotekę o mały numer typu (`detail::nativeTypeSlot`, wspólny dla całego procesu), potem czyta tablicę. Wyszukiwanie po nazwie używa `std::string_view` bez tworzenia `std::string`.

**`ComponentHandle<T>`**: typ komponentu rozwiązany raz (po typie C++ albo po nazwie, także dla komponentów C#). `World::get(handle, e)`, `add`, `has`, `remove` nie szukają już typu.

**`World::view(a, b, …)`**: encje, które mają wszystkie podane komponenty, razem z danymi. Idzie po najmniejszej z pul i sprawdza pozostałe (odczyty tablicy):

```cpp
const ComponentHandle<Transform> transform(registry);   // raz, nie co klatkę
const ComponentHandle<Velocity> velocity(registry);
world.view(transform, velocity).each([&](EntityId e, Transform& t, Velocity& v) { t.position += v.value * dt; });
```

Podczas iteracji nie wolno dodawać ani usuwać tych komponentów ani niszczyć encji (tak samo jak przy `forEachWith`).

`kPackageAbiVersion` wzrosło do 11 (zmieniony układ `World` i `ComponentRegistry`): pakiety natywne zbudowane wcześniej trzeba zbudować ponownie.

## 3. Pomiary

`build/Release/bin/ecs_bench` (Release, MSVC, ta sama maszyna, najlepszy z 7 przebiegów). 100 000 encji: każda ma `Position`, połowa `Velocity`, co dziesiąta `Health`.

| Operacja | Przed | Po |
|---|---|---|
| `get(id, encja)`, kolejność losowa | 14,2 ns | 5,9 ns |
| `get(id, encja)`, kolejność tworzenia | 7,8 ns | 2,2 ns |
| `get<T>(encja)`, kolejność losowa | 54,7 ns | 8,3 ns |
| `get(uchwyt, encja)`, kolejność losowa | – | 5,9 ns |
| `get(id, encja)`, 90 % pudeł | 11,3 ns | 3,7 ns |
| `alive(encja)`, kolejność losowa | 8,4 ns | 2,1 ns |
| `forEachWith(Position)` (na encję) | 0,63 ns | 0,64 ns |
| `forEachWith(Velocity)` + `get(Position)` (na encję) | 10,1 ns | 2,5 ns |
| `view(Position, Velocity).each` (na encję) | – | 2,8 ns |
| `view(Position, Velocity, Health).each` (na encję, 10 000 trafień) | – | 5,1 ns |
| dodanie + usunięcie komponentu (na zmianę) | 60,7 ns | 19,0 ns |
| utworzenie encji z 2 komponentami / zniszczenie (na zmianę) | 420 ns | 194 ns |
| pamięć (`approximateBytes`) | 14,6 MB | 12,9 MB |

Uwagi do liczb:

- Wynik `get(id, encja)` w kolejności losowej zależy od tego, jak kompilator ułoży pętlę benchmarku: w kolejnych buildach tego samego kodu wychodziło od 3,4 do 5,9 ns. Tabela podaje wynik ostatniego buildu; rząd wielkości zysku (2,4–4×) jest stały.
- Iteracja po jednej puli (`forEachWith`) nie korzysta z indeksu, więc się nie zmieniła.
- `view` po dwóch komponentach kosztuje tyle, co ręczne `forEachWith` + `get`; daje czytelniejszy kod i wybór mniejszej puli, nie dodatkową szybkość.

## 4. Granice rozwiązania

- Tablica stron rośnie do największego identyfikatora w danym zakresie, który ma jeszcze żywą encję z danym komponentem (8 bajtów na 1024 identyfikatory). Serwer, który przez wiele dni tworzy encje, a starych z niskimi identyfikatorami nie niszczy, trzyma więc tablice stron proporcjonalne do liczby wydanych identyfikatorów (ok. 8 kB na milion identyfikatorów i pulę). Końcowe puste wpisy są obcinane.
- Encja o bardzo wysokim identyfikatorze nadanym ręcznie (`createWithId`) kosztuje całą tablicę stron do tego miejsca. Identyfikatory w silniku są nadawane po kolei, więc w praktyce się to nie zdarza.
- Kod runtime dalej woła `idOf("nazwa")` w ok. 114 miejscach; jest to teraz wyszukiwanie bez alokacji, ale zamiana na `ComponentHandle` w gorących ścieżkach (`WorldView.cpp`, `AnimationSystem.cpp`) nie została zrobiona. (Zrobione później: [architecture-audit.md](architecture-audit.md), 5.1.)
