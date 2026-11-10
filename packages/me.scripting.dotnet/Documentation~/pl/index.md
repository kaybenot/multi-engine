# Skrypty C# (.NET)

Wykonuje kod C# gry. Pakiet uruchamia środowisko .NET 8 wewnątrz procesów silnika (serwer, klient, edytor), ładuje trzy assembly gry - `Game.Shared`, `Game.Server`, `Game.Client` ze `Scripts/` - oraz assembly C# włączonych pakietów i łączy je ze światami natywnymi: komponenty żyją w pamięci C++, a C# czyta i zapisuje je w miejscu, systemy są wołane co tick, wiadomości i zdarzenia trafiają do metod `[Handler]`.

Jak pisać same skrypty, opisuje podręcznik: [Skrypty C#](scripting.md). Ta strona mówi, co robi pakiet i jak inne pakiety się do niego podłączają.

## Przykład użycia

Nie ma czego wywoływać - napisz system, a zacznie działać:

```csharp
// Scripts/Server/RegenSystem.cs
public sealed class RegenSystem : ServerSystem
{
    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Health>())
        {
            ref var h = ref World.Get<Health>(e);   // komponent w pamięci świata
            if (h.Current < h.Max) h.Current++;
        }
    }
}
```

Zapisanie pliku przebudowuje skrypty i **przeładowuje je na gorąco**: assembly gry są w kontekście, który da się zwolnić, więc są wyładowywane i ładowane ponownie bez restartu edytora; dane komponentów zostają w światach.

## C# w pakietach

Pakiet może dostarczyć C# na dwa sposoby:

| | Gdzie | Kompilowany | Dobre do |
|---|---|---|---|
| źródła | `Packages/<id>/Scripts/Shared\|Server\|Client/*.cs` | razem z grą, do `Game.*` | małych pakietów, kodu, który gra może czytać |
| assembly | `package.json` `"managed": ["MyStudio.Inventory"]`, DLL w `Plugins/Managed/` (pakiety projektu) albo obok `Engine.Managed.dll` (pakiety silnika) | wcześniej, przez autora pakietu | API dla kodu gry, zamkniętego kodu, współpracy z C++ |

Assembly włączonych pakietów ładują się raz, przed kodem gry, i zostają przy przeładowaniach. Ich komponenty, systemy i zdarzenia działają tak samo jak w grze. Skrypty gry widzą je same: edytor wpisuje je do `Library/Engine.props`.

Opcjonalna klasa dostaje od silnika hooki:

```csharp
[assembly: PackageAssembly(typeof(InventoryPackage))]

public sealed class InventoryPackage : ManagedPackage
{
    public override string Id => "com.mystudio.inventory";

    // wszystkie typy gry i pakietów, po każdym budowaniu skryptów: znajdź klasy gry, które
    // implementują coś z tego pakietu (tak silnik znajduje renderer features w C#)
    public override void OnTypesLoaded(IReadOnlyList<Type> types) { }

    // assembly gry zaraz znikną (przeładowanie): porzuć referencje do ich typów
    public override void OnTypesUnloading() { }
}
```

Statyczne API działa na świecie, którego kod właśnie się wykonuje, przez [CurrentWorld](api:CurrentWorld) - dlatego `Physics.Raycast(...)` i `Db.Save(...)` nie potrzebują argumentu ze światem:

```csharp
public static class Inventory
{
    public static void Give(EntityId player, string item) => CurrentWorld.Service<InventoryState>().Give(player, item);
}
```

Żeby sięgnąć do kodu C++ pakietu, wyeksportuj z jego biblioteki natywnej zwykłe funkcje C i wołaj je przez `[DllImport("com.mystudio.inventory")]` (biblioteka to `<id>.dll`), tak jak `MultiEngine.Physics` woła `mePhysicsRaycast`.
