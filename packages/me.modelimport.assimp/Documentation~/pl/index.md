# Import modeli (assimp)

Wprowadza modele 3D do projektu: pliki FBX, glTF / GLB, OBJ, DAE, 3DS, PLY i STL są czytane przez [assimp](https://github.com/assimp/assimp) i zamieniane na własny format silnika `.mesh` w `Library/Imported`. Silnik i gry wczytują tylko pliki `.mesh`, więc assimp istnieje wyłącznie w edytorze - build gry nie ma importera ani parsera modeli.

## Przykład użycia

1. Skopiuj `crate.fbx` do folderu `Assets` projektu (Eksplorator albo przeciągnięcie na panel Projekt). Edytor importuje go, gdy tylko zauważy plik.
2. Przeciągnij model z panelu Projekt do widoku sceny: powstanie encja z komponentem **Model**, który go używa.
3. Zaznacz plik modelu, żeby zobaczyć ustawienia importu w Inspektorze: **Skala**, **Zamień jednostki na metry** (FBX z Mixamo czy Mayi jest w centymetrach), **Obrót Y** (postacie z Mixamo i glTF patrzą w +Z, przód w silniku to -Z: 180°), dla modeli z animacją **Ruch korzenia**, oraz **Reimport**. **Użyj tych ustawień dla każdego modelu w tym folderze** kopiuje je np. do wszystkich animacji pobranych po jednej w pliku. Ustawienia są w pliku `.meta` obok modelu, więc trafiają do kontroli wersji razem z nim.

   **Pomiń węzły** (`excludeNodes` w `.meta`, narzędzie MCP `model_import`): siatki węzłów o tych nazwach (z `*` i `?`) i ich dzieci nie trafiają do modelu. Paczki postaci często trzymają w jednym pliku każdy wariant broni, tarczy albo hełmu, przypięty do dłoni: zostaw samo ciało i przypnij wybrany przedmiot przez `Attachment` z kością. `model_import` zwraca listę `meshNodes` (węzły z siatkami, pominięte z dopiskiem `(excluded)`).

W C# model to [AssetRef](api:AssetRef): wstaw go do własnego komponentu, wybierz plik w Inspektorze i używaj przy tworzeniu encji:

```csharp
// Scripts/Shared/Spawner.cs
[Component]
public partial struct Spawner : IComponent
{
    public AssetRef Mesh;     // wybierz crate.fbx w Inspektorze
    public float Every;       // sekundy
    public float Timer;
}

// Scripts/Server/SpawnerSystem.cs
public sealed class SpawnerSystem : ServerSystem
{
    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Spawner>())
        {
            ref var s = ref World.Get<Spawner>(e);
            if ((s.Timer -= dt) > 0) continue;
            s.Timer = s.Every;
            var crate = World.Create();
            World.Add(crate, new Transform { Position = World.Get<Transform>(e).Position });
            World.Add(crate, new Model { Mesh = s.Mesh });
        }
    }
}
```

Dla całych obiektów (model + collider + twoje komponenty) zrób raczej **prefab** i twórz go przez [World.Instantiate](api:World.Instantiate).

## Uwagi

- **Materiały i tekstury.** Model z teksturami (osadzonymi w FBX, jak z Mixamo, albo leżącymi obok pliku) dostaje folder `<model> Materials` z wyciągniętymi teksturami i plikiem `.mat` dla każdego materiału z pliku: kolor bazowy z teksturą, normal mapa, metaliczność, gładkość. Materiały korzystają z shader graphu `Assets/Shaders/Standard Lit.shadergraph` (tworzony przy pierwszym takim imporcie; możesz go edytować). Każdy materiał rysuje swoją część siatki. Istniejące pliki `.mat` nie są nadpisywane przy ponownym imporcie, więc możesz je zmieniać. `Model.Material` ustawiony na encji zastępuje materiały całego modelu.
- Modele bez tekstur zachowują kolory materiałów wypalone w wierzchołki i rysują się materiałem domyślnym.
- Modele ze szkieletem albo animacją są opisane w pakiecie [Animacja](package:me.animation).
- Przekonwertowany `.mesh` jest budowany ponownie, gdy zmieni się plik źródłowy, jego `.meta` albo wersja importera. `Library/` nigdy nie trafia do repozytorium: świeży klon importuje wszystko przy pierwszym otwarciu.
- Importer to importer zasobów `EditorPackage` (`importsFile` / `importAssets`): inny pakiet może w ten sam sposób dodać kolejne formaty.
