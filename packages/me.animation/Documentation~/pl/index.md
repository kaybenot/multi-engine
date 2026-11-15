# Animacja

Animacja szkieletowa: modele ze szkieletem (postacie, potwory, macki, mechanizmy) importowane razem z klipami i odtwarzane przez komponent [AnimationPlayer](api:AnimationPlayer). Pozę liczy każdy klient osobno, a mesh deformuje GPU. Przez sieć leci tylko to, który klip gra: kilka bajtów, i to tylko wtedy, gdy klip się zmienia.

| Gdzie | Co się dzieje |
|---|---|
| import (edytor) | FBX / glTF z kośćmi albo z animowanymi węzłami → `.mesh` z wagami, `.skel` (szkielet) i `.anim` (klipy, próbkowane 30 razy na sekundę) |
| serwer | ustawia `AnimationPlayer` (który klip, prędkość, zapętlenie), zna długości klipów ([Animation.ClipLength](api:Animation.ClipLength)), ale nie liczy póz |
| klient | co klatkę odtwarza klip, płynnie przechodzi do nowego (cross-fade), liczy macierze kości i granice modelu |
| GPU | jeden pass compute deformuje mesh, a wszystkie passy (kamera, cienie, renderer features) rysują wynik jak zwykły mesh |

## Przykład użycia

Postać, która chodzi, a na rozkaz raz atakuje (nazwy klipów są w Inspektorze modelu → Animation):

```csharp
// Scripts/Server/GuardSystem.cs
using MultiEngine;

public sealed class GuardSystem : ServerSystem
{
    public override void OnStart()
    {
        foreach (var guard in World.Query<Guard>())
            Animation.Play(guard, "Walk");
    }

    public void Attack(EntityId guard)
    {
        Animation.Play(guard, "Attack", fade: 0.1f, loop: false);   // raz, potem trzyma ostatnią klatkę
        // serwer nie liczy póz, ale zna czas klipu: cios trafia w 40% animacji
        float hitAt = Animation.ClipLength(World.Get<Model>(guard).Mesh, "Attack") * 0.4f;
    }
}
```

Na kliencie można odczytać kość pozy, którą ten klient pokazuje, np. żeby przypiąć miecz do dłoni:

```csharp
if (Animation.TryGetBone(guard, "mixamorig:RightHand", out var position, out var rotation))
{
    ref var t = ref World.Get<Transform>(sword);   // lokalna encja klienta
    t.Position = position;
}
```

Przykład **Waving Tentacles** ma gotowy model glTF z dwoma klipami, system serwera, który zmienia klipy, i system klienta, który przypina światełka do końców macek.

## Modele i klipy

- **Import.** Każdy model z kośćmi albo z animacją jest importowany razem ze szkieletem. Inspektor modelu → *Animation* pokazuje liczbę kości i listę klipów z długościami. Te nazwy wpisujesz w `AnimationPlayer.Clip` albo `Animation.Play`. Klip z nazwą nadaną przez eksporter („mixamo.com”, „Take 001”) dostaje nazwę pliku (np. `Strut Walking`). Części modelu bez wag (np. miecz podpięty pod dłoń w pliku) poruszają się razem ze swoim węzłem.
- **Ustawienia importu** (Inspektor modelu → Import, zapisane w `.meta`): *Skala*; *Zamień jednostki na metry* (FBX z Mixamo i Mayi jest w centymetrach, więc bez tego postać miałaby 170 m); *Obrót Y*: przód w silniku to -Z, a postacie z Mixamo i glTF patrzą w +Z, więc ustaw **180**; *Ruch korzenia* (niżej).
- **Ruch korzenia.** Klipy chodu i biegu z Mixamo (bez „In Place”) przesuwają biodra do przodu. Domyślnie (*W miejscu*) import usuwa poziomy ruch kości korzenia (najpłytszej kości z animowaną pozycją, np. bioder), zostawia ruch w pionie i zapisuje średnią prędkość klipu. Postać przesuwa kod gry, a [Animation.ClipVelocity](api:Animation.ClipVelocity) mówi, z jaką prędkością odtwarzać klip, żeby stopy nie ślizgały się po ziemi: `speed = prędkośćPostaci / ClipVelocity(...).Length()`. Inspektor pokazuje ją w kolumnie *Prędkość korzenia*. *Zachowaj* zostawia ruch tak, jak go zapisano.
- **Klipy z innych plików.** Ścieżka klipu jest powiązana z kością przez nazwę, więc klip działa na każdym szkielecie o tych samych nazwach kości. Animacje mogą leżeć w osobnych plikach (np. FBX z samą animacją): ustaw `AnimationPlayer.Clips` na ten plik.
- **Bez klipu** (`Clip` puste albo brak `AnimationPlayer`) model ma pozę z pliku (bind pose).

## Blend trees

Blend tree (`.blendtree`, Projekt → Create → Animation → Blend Tree) miesza kilka klipów według parametrów:

- **1D**: klipy na progach jednego parametru, np. `Speed`: idle 0, chód 1,5, bieg 4. Między progami klipy mieszają się liniowo.
- **2D**: klipy w punktach dwóch parametrów, X = w prawo, Y = do przodu: idle (0, 0), chód (0; 1,5), bieg (0, 4), krok w bok w lewo (−1,6; 0) i w prawo. Wagi liczy gradient band interpolation (Johansen 2009), która działa dla punktów rozłożonych dowolnie na płaszczyźnie.

Inspektor pliku pokazuje listę ruchów (model + klip, próg albo pozycja, prędkość), podgląd wag (suwak albo przeciągany punkt na wykresie 2D) i dwa skróty: **Dodaj wszystkie klipy z tego folderu** i **Progi z prędkości korzenia**, które ustawia progi i pozycje z tego, jak szybko i w którą stronę klipy przesuwały postać przed importem „w miejscu” (pliki animacji muszą mieć ten sam *Obrót Y* co postać). Klipy drzewa grają w jednym rytmie (wspólny znormalizowany czas), więc przy przejściu z chodu w bieg stopy nie plączą się.

```csharp
public sealed class LocomotionSystem : ServerSystem
{
    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Hero>())
        {
            ref var hero = ref World.Get<Hero>(e);
            if (!World.Has<AnimationPlayer>(e)) Animation.Play(e, hero.Locomotion);   // AssetRef .blendtree z Inspektora
            // prędkość w osiach postaci: X w prawo, Y do przodu
            Vector3 v = World.Get<CharacterController>(e).Velocity;
            float yaw = World.Get<Transform>(e).Yaw;
            var forward = new Vector3(-MathF.Sin(yaw), 0, -MathF.Cos(yaw));
            var right = new Vector3(MathF.Cos(yaw), 0, -MathF.Sin(yaw));
            Animation.SetFloat(e, "X", Vector3.Dot(v, right));
            Animation.SetFloat(e, "Y", Vector3.Dot(v, forward));
        }
    }
}
```

Parametry są w komponencie [AnimationParameters](api:AnimationParameters) (osiem nazw na encję): nazwy replikują się niezawodnie, wartości szybkim kanałem, bo zmieniają się ciągle. Serwer nie liczy póz, więc mieszanie wag dzieje się tylko na klientach.

## Animator (maszyna stanów)

Kontroler animacji (`.animator`, Projekt → Create → Animation → Animator Controller) to maszyna stanów animacji: stany odtwarzają klip albo blend tree, a przejścia przełączają je, gdy spełnione są warunki na parametrach. Podwójne kliknięcie otwiera okno **Animator** (też Window → Animator):

- **Stany** grają klip modelu albo blend tree (pole *Motion*, można upuścić plik z Projektu), z prędkością i zapętleniem. Pomarańczowy stan jest domyślny. Prawy klik na tle: nowy stan; na stanie: *Make transition*, *Set as default state*, *Delete state*. Środkowy przycisk przesuwa widok.
- **Przejścia** (strzałki) mają warunki na parametrach (`Speed > 0.1`, `Grounded true`, `Jump trigger`), opcjonalny *exit time* (znormalizowany czas stanu, np. 0,95 = prawie koniec klipu) i czas przenikania. Stan **Any State** daje przejścia z każdego stanu (np. skok albo trafienie).
- **Parametry**: `float`, `bool` i `trigger`. Trigger to licznik: [Animation.SetTrigger](api:Animation.SetTrigger) go zwiększa, a przejście zużywa jedno zwiększenie. Wszystkie żyją w [AnimationParameters](api:AnimationParameters) (osiem na encję), razem z parametrami blend trees ze stanów.
- **Eventy** stanu („Hit” w 40% ataku): zaznaczony *server* to event rozgrywki emitowany w świecie serwera (obrażenia, dźwięk widoczny dla logiki), odznaczony to event kosmetyczny emitowany w świecie każdego klienta (kroki, cząsteczki).

Podczas gry okno pokazuje stan zaznaczonej encji (zielony, z paskiem postępu) i przejście, które właśnie trwa.

```csharp
// Scripts/Server/HeroAnimationSystem.cs
public sealed class HeroAnimationSystem : ServerSystem
{
    public override void OnStart()
    {
        foreach (var e in World.Query<Hero>())
            Animation.UseController(e, World.Get<Hero>(e).Animator);   // AssetRef .animator z Inspektora
    }

    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Hero>())
            Animation.SetFloat(e, "Y", World.Get<CharacterController>(e).Velocity.Length());
    }

    public void Jump(EntityId hero) => Animation.SetTrigger(hero, "Jump");

    // eventy z zaznaczonym "server" przychodzą tutaj
    [Handler]
    void OnAnimation(in AnimationEvent e)
    {
        if (e.Name == "Hit" && Animation.IsInState(e.Entity, "Attack")) DealDamage(e.Entity);
    }
}
```

Jak to działa w sieci: maszynę stanów liczy **serwer** (bez póz: zna tylko długości klipów i blend trees), więc to on decyduje, kiedy wchodzi w nowy stan i kiedy padają eventy rozgrywki. Do klientów leci komponent [Animator](api:Animator): nazwa stanu i licznik wejść (kilka bajtów, tylko przy zmianie). Klient przenika do tego stanu i sam liczy pozę oraz eventy kosmetyczne. Encje lokalne klienta (np. podgląd w menu) liczą maszynę u siebie. `Animator` ma pierwszeństwo przed `AnimationPlayer` na tej samej encji.

Narzędzie MCP `animation_controller` tworzy albo zmienia cały kontroler z JSON-a (stany z modelem i klipem albo plikiem `.blendtree`, przejścia, parametry, eventy).

## Shader Graph

Mesh jest deformowany przed shaderem, więc grafy dostają pozycje i normalne po skinningu i działają bez zmian, łącznie z przesuwaniem wierzchołków w wejściu Vertex. Dwa node'y dają mesh *przed* skinningiem: **Bind Pose Position** i **Bind Pose Normal**. Użyj ich, gdy tekstura proceduralna albo triplanar ma się trzymać skóry zamiast „pływać” podczas ruchu.

## Wydajność

- Na kliencie animacja to kilka mikrosekund na postać: dwa klucze i jedna interpolacja na kość, potem macierze. Granice modelu liczą się z prostopadłościanów kości, a nie z wierzchołków.
- Skinning to jeden dispatch na postać na klatkę, niezależnie od liczby passów, które ją rysują (kaskady cieni, atlas, features). Postaci ze skinningiem nie są instancjonowane: każda to osobny draw call.
- Animowana postać zawsze unieważnia kafelek cienia światła lokalnego, w którego zasięgu stoi.

## W C++

- `me/animation/AnimationComponents.h`: `AnimationPlayer`, `AnimationParameters`, `Animator`, `AnimationEvent` (ten sam układ co w C#).
- `me/animation/AnimatorController.h`, `me/animation/StateMachine.h`: format `.animator` i maszyna stanów bez póz (`stepMachine`, `enterState`); `AnimatorServerSystem` w `AnimationSystem.h` liczy ją na serwerze.
- `me/animation/AnimationSystem.h`: system klienta (`me::HostSystem` z pakietu me.netcode), `AnimationSystem::forWorld(world)->boneMatrix(entity, "bone", m)`; `AnimationAssets` (wczytane szkielety i klipy).
- `me/animation/Skeleton.h`, `me/animation/AnimationClip.h`: formaty `.skel` / `.anim`, `sampleClip`, `localToModel`, `posedBounds`.
- Renderer nie zależy od tego pakietu: pyta `me::skinPoseSource()` (`me/rendering/SkinnedPose.h`) o paletę kości encji. Inny pakiet (np. ragdoll) może podawać pozy tą samą drogą.
