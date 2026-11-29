# Animacja

Animacja szkieletowa i animacja pól komponentów: modele ze szkieletem (postacie, potwory, macki, mechanizmy) importowane razem z klipami, własne klipy robione w edytorze (okno **Animation**: klucze kości i dowolnych pól, np. obrót drzwi czy jasność lampy), poprawki animacji z plików i motion capture, retargeting między szkieletami, maszyny stanów z warstwami. Klipy odtwarza komponent [AnimationPlayer](api:AnimationPlayer) albo [Animator](api:Animator). Pozę liczy każdy klient osobno, a mesh deformuje GPU. Przez sieć leci tylko to, który klip gra: kilka bajtów, i to tylko wtedy, gdy klip się zmienia.

| Gdzie | Co się dzieje |
|---|---|
| import (edytor) | FBX / glTF z kośćmi albo z animowanymi węzłami → `.mesh` z wagami, `.skel` (szkielet) i `.anim` (klipy, próbkowane 30 razy na sekundę) |
| serwer | ustawia `AnimationPlayer` (który klip, prędkość, zapętlenie), zna długości klipów ([Animation.ClipLength](api:Animation.ClipLength)), ale nie liczy póz |
| klient | co klatkę odtwarza klip, płynnie przechodzi do nowego (cross-fade), liczy macierze kości i granice modelu |
| obie strony | pola komponentów z klipów (`Transform`, światła, pola gry) liczą te strony, które je mają: nic nie leci przez sieć w trakcie ruchu |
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

Przykłady pakietu (Menedżer pakietów → Animacja → Przykłady):

- **Waving Tentacles**: model glTF z dwoma klipami, system serwera, który zmienia klipy, i system klienta, który przypina światełka do końców macek.
- **Doors and Lights**: klipy zrobione w oknie Animation, które animują pola komponentów: drzwi na zawiasach z lampą (część drzewa drzwi), eventy rozgrywki na końcu klipów i szyld kołysany ścieżką liczoną tylko przez klientów.
- **Retargeted Mocap**: chód z pliku BVH przeniesiony na postać o innym szkielecie (profil `.retarget`) i kontroler z warstwą machania górną połową ciała oraz oddechem.

Krok po kroku: samouczek [Pierwsza własna animacja](first-animation.md).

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

Jak to działa w sieci: maszynę stanów liczy **serwer** (bez póz: zna tylko długości klipów i blend trees), więc to on decyduje, kiedy wchodzi w nowy stan i kiedy padają eventy rozgrywki. Do klientów leci komponent [Animator](api:Animator): nazwa stanu i licznik wejść (kilka bajtów, tylko przy zmianie). Klient przenika do tego stanu i sam liczy pozę oraz eventy kosmetyczne. Encje lokalne klienta (np. podgląd w menu) liczą maszynę u siebie. Tak samo **własna, przewidywana postać** klienta (ta, którą porusza jego intencja ruchu): jej maszyna działa u klienta bez czekania na serwer, więc stany nadążają za przewidywanym ruchem; ustawiaj jej parametry także na kliencie (system klienta wołający co klatkę `Animation.SetFloat` dla `ClientNet.OwnCharacter`, z przewidywanego `CharacterController`), a blend trees też nie będą opóźnione o RTT. Eventy rozgrywki (serwerowe) nadal padają tylko na serwerze; inni gracze widzą maszynę serwera. `Animator` ma pierwszeństwo przed `AnimationPlayer` na tej samej encji.

Narzędzie MCP `animation_controller` tworzy albo zmienia cały kontroler z JSON-a (stany z modelem i klipem albo plikiem `.blendtree`, przejścia, parametry, eventy).

## Warstwy Animatora

Kontroler może mieć do trzech **warstw** nad warstwą bazową (zakładki w oknie Animator, **+** dodaje warstwę ze stanem „Empty”). Każda warstwa to osobna maszyna stanów na tych samych parametrach:

- **Mieszanie *Nadpisuje***: poza warstwy zastępuje kości z jej maski, w miarę wagi. Kości maski, których klip warstwy nie rusza, zostają takie, jak ustawiły je warstwy niżej, a stan bez ruchu (np. „Empty”) niczego nie zmienia. Typowo: atak, celowanie, machanie górną połową ciała, gdy nogi chodzą.
- **Mieszanie *Addytywna***: zmiana klipów warstwy względem ich pierwszej klatki dodaje się do tego, co gra pod nią (oddech, pochylenie, wzdrygnięcie po trafieniu). Klip zapisany jako addytywny (okno Animation → ustawienia klipu → **Additive**, z pozą odniesienia: jego pierwsza klatka albo klip modelu w danym czasie) jest już zmianą.
- **Maska**: preset części humanoida (górna / dolna połowa, głowa, ręce, lewa / prawa ręka, nogi; kości rozpoznane po nazwach Mixamo, UE, Rigify, VRM) i/lub lista kości (każda z kośćmi pod nią) oraz kości wyłączone. Pusta maska to cały szkielet.
- **Waga**: liczba 0..1, opcjonalnie razy parametr (*Parametr wagi*, np. `Aim` ustawiany przez `Animation.SetFloat`), a z kodu gry [Animation.SetLayerWeight](api:Animation.SetLayerWeight) (po indeksie albo nazwie; ujemna wartość wraca do wagi z kontrolera).

```csharp
// serwer: atak górną połową ciała w trakcie chodu
Animation.SetTrigger(hero, "Attack");                        // przejście w warstwie "UpperBody"
Animation.SetLayerWeight(hero, "UpperBody", wounded ? 0.5f : 1f);
if (Animation.IsInState(hero, "Attack", layer: 1)) { /* ... */ }
```

Serwer liczy maszyny wszystkich warstw: ich eventy rozgrywki przychodzą na serwerze (tylko z warstw o wadze większej od zera), a stan warstw leci do klientów w komponencie [AnimatorLayers](api:AnimatorLayers) (kilka bajtów przy zmianie stanu albo wagi). Klienci mieszają pozy. Warstwa nadpisująca kosztuje klienta tyle co cross-fade (≈ 1 µs na postać z 60 kośćmi), addytywna ≈ 2 µs.

### Klip nad Animatorem

`AnimationPlayer` z flagą jawnego startu (pakiet me.actions ustawia ją na starcie akcji) na encji, której `Animator` gra, nakłada się na pozę maszyny (wszystkich warstw): od `StartTick` / `StartTime` do `EndTick` (0: koniec klipu), z wejściem i wyjściem w czasie `Fade`. Klienci grają go w czasie, w którym pokazują encję (własna przewidywana postać: teraz), więc spóźniony start wchodzi we właściwej fazie.

## Własne klipy: okno Animation

**Okno → Animacja → Animation** tworzy i edytuje klipy `.clip` zaznaczonej encji. Klip może animować kości modelu i **dowolne pole komponentu**: `Transform` drzwi, jasność światła, kolor materiału, pola komponentów C# gry (liczby, `bool`, wektory, obroty, enumy, `AssetRef`).

- **Nowy klip** (przycisk **+** w pasku) zapisuje plik i daje encji `AnimationPlayer`, który go gra. Lista obok przełącza klipy encji.
- **Nagrywaj** (czerwona kropka): zmiana pola w Inspektorze albo gizmo staje się kluczem w miejscu kursora czasu; pole bez ścieżki dostaje nową. **+** przy ścieżkach dodaje ścieżkę ręcznie (pole encji, jej części albo kość).
- **Arkusz kluczy i krzywe** (**Tab**): zaznaczanie prostokątem, przesuwanie, skalowanie w czasie (Alt + przeciąganie), kopiuj / wklej, interpolacja (stała, liniowa, krzywa) i styczne (ograniczone, auto, wolne, złamane), uchwyty w widoku krzywych. **K** wstawia klucze z wartościami w miejscu kursora.
- **Eventy i markery**: prawy klik na pasku nad ścieżkami. Event ma nazwę, liczbę i tekst; zaznaczona *Rozgrywka (serwer)* przychodzi na serwerze, odznaczona (kosmetyczna) na klientach. Kod gry: `[Handler] void OnAnimation(in AnimationEvent e)` (`e.Name`, `e.Value`, `e.Text`, `e.Clip`).
- **Podgląd w scenie**: klip pokazuje się na encji w widoku sceny, ale scena się nie zmienia. Zapis sceny, Ctrl+Z sceny, prefab z encji i tryb gry widzą własne wartości pól. Przewijanie czasu nie jest krokiem undo; edycje klipu są (Ctrl+Z w oknie).
- **Ustawienia klipu** (prawy panel, nic nie zaznaczone): długość, 30 / 60 klatek, pętla, *Po końcu* (zostaw ostatnie wartości albo wróć do wartości sprzed klipu), waga eventów przy mieszaniu, *Additive*.
- **W trybie gry** okno pokazuje (tylko do odczytu), co gra na zaznaczonej encji: klip albo stan Animatora, czas, wagi blend tree i przenikania, osobno u klienta i na serwerze.

`Animation.Play(entity, clipAsset)` gra plik `.clip` z jego ustawieniami (pętla z klipu); `.clip` może też być ruchem stanu Animatora albo blend tree.

### Części drzewa i AnimationTarget

Klip zapisany dla encji animuje też jej **części**: encje przyczepione do niej (`Attachment`), np. skrzydło drzwi i lampę nad nimi. Gdy klip jest otwarty, zaznaczenie jego części zostawia okno przy klipie, więc pola części nagrywają się do niego. Ścieżka części nie wskazuje jej po nazwie ani id encji, tylko po komponencie [AnimationTarget](api:AnimationTarget) z losowym id, który okno dodaje części przy pierwszej ścieżce. Dzięki temu jeden klip gra na każdej kopii prefabu, a duplikat części dostaje nowe id. Ścieżka bez pasującej części (żółta na liście) czeka na przypisanie: prawy klik → *Przypisz cel* albo *Przypisz po nazwie*.

### Sieć: kto liczy pole

Klip gra na serwerze i u klientów od tego samego ticku (`AnimationPlayer` niesie tick startu), więc gracz, który dołączy w trakcie, widzi tę samą fazę. Kto liczy pole, wybierasz w menu ścieżki → **Liczona na**:

| ustawienie | kto liczy | co leci przez sieć |
|---|---|---|
| **Auto** (domyślne) | pola replikowane: obie strony; pozostałe: klienci | nic w trakcie ruchu (pole jest „sterowane”); po końcu raz wartość końcowa |
| **Serwer** | tylko serwer | zmiany pola zwykłą replikacją (np. pole, którego klienci nie mają) |
| **Tylko klienci** | klienci | nic (efekt kosmetyczny) |
| **Obie strony** | obie | nic w trakcie ruchu |

Drzwi otwierane klipem kosztują więc tylko jedną wiadomość startu, a nie strumień `Transform` (pomiar: 0 B/s zamiast ≈ 800 B/s przy 20 Hz). Eventy rozgrywki emituje tylko serwer, kosmetyczne tylko klienci, każdy raz na przejście klipu.

## Pozowanie kości

Klip encji z modelem ze szkieletem pokazuje w widoku sceny kości: kliknięcie stawu zaznacza kość, a gizmo (obrót, przesunięcie, skala) w trybie Nagrywaj zapisuje klucze. Panel **Poza** (prawy panel okna Animation):

- **IK**: przesunięcie kości gizmo przesuwania obraca kości nad nią (2: kończyna zgina się w środkowym stawie, więcej: łańcuch kręgosłupa czy ogona).
- **Przypnij**: kość zostaje w swoim miejscu w świecie, gdy ruszasz inne (stopy na ziemi przy kucaniu); jej łańcuch dopasowuje się sam.
- **Kopiuj pozę / kości**, **Wklej**, **Wklej odbitą**, **Odbij pozę**, **Odbij klip** (cały ruch kości z lewej na prawą; markery i eventy `Left`/`Right`, `FootL`/`FootR` zamieniają się). Pary kości bierze z opisu humanoida modelu albo z nazw.
- **Onion skin** (szkielet kilka klatek przed i po kursorze) i **Trajektoria** zaznaczonej kości (kliknięcie drogi ustawia czas).
- **Biblioteka póz** (Okno → Animacja → Pose Library, plik `.poselib`): pozy z miniaturami, wstawiane do klipu z wagą albo odbite.

## IK w czasie gry

Każdy klient może w czasie gry wyginać pokazywaną pozę **kinematyką odwrotną**: głowa patrzy na wroga z lock-onem, ręka trzyma krawędź, stopy stoją na nierównym terenie. Komponent `AnimationIk` ma cztery cele, rozwiązywane po kolei po warstwach Animatora i klipie akcji:

| Solver | Co robi | Kości, które się obracają (`chain`, 0 = domyślnie) |
|---|---|---|
| `TwoBone` | kość końcowa sięga celu, środkowy staw (łokieć, kolano) zgina się w stronę bieguna (bez bieguna: tak, jak zgina go klip) | jej rodzic i dziadek (2) |
| `Chain` | FABRIK: kość końcowa sięga celu | kości nad nią (3) |
| `Ccd` | CCD: to samo, staw po stawie | kości nad nią (3) |
| `Aim` | oś `axis` kości końcowej wskazuje cel, obrót rozłożony na łańcuch | kość końcowa i kości nad nią (1) |

```csharp
// klient, co klatkę: głowa (oraz szyja i górna część kręgosłupa) patrzy na głowę wroga
Animation.SetIkGoal(hero, 0, "mixamorig:Head", IkSolver.Aim, enemyHead, weight: 0.8f, chain: 3, axis: new Vector3(0, 0, 1));
// lewa ręka na krawędzi, łokieć na bok
Animation.SetIkGoal(hero, 1, "mixamorig:LeftHand", IkSolver.TwoBone, ledgePoint, pole: elbowHint);
Animation.ClearIkGoal(hero, 1);   // wygasa przez AnimationIk.Fade (0,15 s)
```

Cele i bieguny to pozycje w świecie. Waga celu dochodzi do ustawionej przez `Fade` i tak samo wygasa po wyłączeniu celu. `AnimationIk` nie jest replikowany: każdy klient ma własny (prefab może go nieść z wyłączonymi celami). Zmienia **tylko to, co pokazuje klient**: serwer nigdy nie pozuje kości, więc trafienia i reszta rozgrywki go nie widzą. Jeśli cios ma trafiać tam, gdzie celuje, użyj **celowania akcji** (pakiet me.actions, `"aim"` w pliku .action): serwer obraca zamiatane objętości ciosu tak samo, jak każdy klient obraca pozę (`AnimationAim`, zapisywany przez me.actions; kod gry go nie rusza).

## Animacje z plików: warstwa poprawek i narzędzia

Klipu z FBX czy BVH nie edytuje się w miejscu, bo ponowny import by go nadpisał. Inspektor modelu → *Animation* daje dla każdego klipu:

- **Edytuj (warstwa poprawek)**: plik `.clip` z polem `base` (model i klip), w którym zapisujesz tylko poprawki: ścieżki addytywne albo nadpisujące, z wagą, zakresem czasu i przenikaniem. Nowy import pliku zostawia poprawki i nakłada je na nową wersję.
- **Wyodrębnij jako klip**: kopia całego klipu jako `.clip` do dowolnej edycji.

Narzędzia okna Animation (przycisk narzędzi; na zaznaczonych ścieżkach albo wszystkich, każde jako jeden krok undo): **redukcja kluczy** z podglądem oszczędności i największego błędu, **wygładzanie** (szum motion capture), **naprawa pętli**, **przycięcie** i **zmiana tempa** zakresu, **kontakty stóp** (markery `FootL` / `FootR` i event kroku), **zapis wypalony** (warstwa poprawek + baza jako zwykły klip).

## Retargeting

**Okno → Animacja → Retarget** przenosi klipy jednego szkieletu na drugi i zapisuje je jako pliki `.clip` (gra odtwarza zwykłe klipy; nie ma retargetingu w trakcie gry):

- **Nazwy**: te same kości po znormalizowaniu nazw (prefiksy `mixamorig:`, `DEF-`, strony `Left` / `_l` / `.L`).
- **Humanoid**: 22 kości człowieka rozpoznane po nazwach (Mixamo, UE Mannequin, Rigify, VRM, CMU BVH), pozy spoczynkowe wyrównane (T-poza i A-poza dają ten sam ruch), ruch bioder skalowany długością nóg, opcjonalne IK stóp.
- **Łańcuchy**: dowolne stworzenia: łańcuchy kości źródła i celu (różna liczba kości rozkłada obrót po długości), obrót względny / kopiowany, translacja, IK końca.

Okno pokazuje źródło i cel obok siebie grające ten sam klip. Ustawienia można zapisać jako profil `.retarget`, a opis humanoida i łańcuchy modelu trafiają do jego `.meta`. Pliki **BVH** (motion capture) importują się jak modele z jednym klipem (jednostki na metry, *Klatka spoczynkowa* w ustawieniach importu).

## Podglądy

- **Okno → Animacja → Podgląd animacji**: model z klipem, blend tree albo stanem na podłodze, z przewijaniem, prędkością, kośćmi, śladami stóp i porównaniem dwóch ruchów obok siebie.
- **Inspektor** pliku z klipami, `.clip`, `.blendtree` i modelu pokazuje mały podgląd (z suwakami parametrów drzewa).
- Podglądy renderują się tylko wtedy, gdy są widoczne (ukryte okno nic nie kosztuje): ≈ 0,03–0,05 ms CPU na render.

## API edytora (C#) i narzędzia AI

Kod edytora w C# (okna, menu, `[EditorTool]`) ma [AnimationClips](api:Editor.AnimationClips) (utwórz klip, klucze kości i pól, eventy, odczyt, redukcja kluczy) i [Retargeting](api:Editor.Retargeting) (retarget modeli, wykrywanie humanoida):

```csharp
AnimationClips.Create("Assets/Animations/Spin.clip", length: 2f);
AnimationClips.SetFieldKeys("Assets/Animations/Spin.clip", fan, "MultiEngine.Transform", "rotation",
    new[] { new ClipKey(0, 0), new ClipKey(2, 360) }, axis: 1);
var files = Retargeting.Retarget(EditorAssets.Find("Assets/Mocap/walk.bvh"), EditorAssets.Find("Assets/Hero.fbx"));
```

Asystenci AI (MCP) mają `animation_clip` (klipy, ścieżki, eventy, narzędzia), `animation_pose` (pozy, IK, lustro, biblioteka póz), `animation_controller` (kontroler z warstwami), `animation_blendtree`, `animation_retarget` i `animation_preview`.

### Podgląd 3D we własnym oknie

[AnimationPreview](api:Editor.AnimationPreview) wstawia obraz okna Animation Preview do okna edytora napisanego w C#: modele ustawione klipem w danej chwili, inne modele zawieszone na ich kościach (broń w dłoni, tak jak `Attachment` z kością ustawia ją w grze) oraz linie i kapsuły rysowane na wierzchu (hitboxy, ścieżki). Mysz obraca i przybliża; renderuje się tylko w klatkach, w których okno go rysuje.

```csharp
AnimationPreview? _preview;

protected override void OnGui()
{
    if (_preview is null)
    {
        _preview = new AnimationPreview();
        int hero = _preview.AddFigure(heroModel);
        _preview.Attach(swordModel, hero, "RightHand", new Vector3(-0.12f, 0.08f, 0.02f), Quaternion.Identity);
        _preview.Frame(new Vector3(0, 1, 0), 1.5f);
    }
    Gui.Slider("Time", ref _time, 0, length);
    _preview.SetMotion(0, clips, "slash", _time);                       // poza na tę klatkę
    _preview.Capsule(bladeGrip, bladeTip, 0.08f, new Vector4(1, 0.4f, 0.3f, 1));   // nakładki tej klatki
    _preview.Draw(Gui.AvailableWidth, 360);
}

protected override void OnClose() => _preview?.Dispose();
```

| | |
|---|---|
| `AddFigure(model)`, `SetMotion(figura, ruch, klip, czas)`, `SetOffset` | modele i ich poza: klip z pliku modelu, `.clip` albo `.blendtree` |
| `Attach(model, figura, kość, pozycja, obrót)` | model na kości (albo osobno, z figurą -1) |
| `TryGetBone(figura, kość, out pozycja, out obrót)` | gdzie jest kość w bieżącej pozie |
| `Line`, `Capsule` | nakładki, dodawane od nowa w każdej klatce |
| `Frame(środek, promień)`, `FrameAll()`, `Ground`, `Grid` | kamera (na miejsce albo na wszystko, co zawiera) i podłoga |
| `SaveImage(ścieżka, rozmiar, przezroczysty)` | obraz jako PNG (ikona przedmiotu: bez podłogi i siatki, po narysowaniu klatki lub dwóch; `przezroczysty`: alfa 0 tam, gdzie nic nie narysowano, z bufora głębokości) |

## Shader Graph

Mesh jest deformowany przed shaderem, więc grafy dostają pozycje i normalne po skinningu i działają bez zmian, łącznie z przesuwaniem wierzchołków w wejściu Vertex. Dwa node'y dają mesh *przed* skinningiem: **Bind Pose Position** i **Bind Pose Normal**. Użyj ich, gdy tekstura proceduralna albo triplanar ma się trzymać skóry zamiast „pływać” podczas ruchu.

## Wydajność

- Na kliencie animacja to kilka mikrosekund na postać: dwa klucze i jedna interpolacja na kość, potem macierze. Granice modelu liczą się z prostopadłościanów kości, a nie z wierzchołków.
- Skinning to jeden dispatch na postać na klatkę, niezależnie od liczby passów, które ją rysują (kaskady cieni, atlas, features). Postaci ze skinningiem nie są instancjonowane: każda to osobny draw call.
- Animowana postać zawsze unieważnia kafelek cienia światła lokalnego, w którego zasięgu stoi.
- Klipy pól: ≈ 0,09 µs na encję z czterema animowanymi polami na kliencie (10 000 encji: 0,9 ms na klatkę), podobnie na serwerze na tick. Warstwy Animatora: nadpisująca ≈ 1 µs, addytywna ≈ 2 µs na postać z 60 kośćmi.

## W C++

- `me/animation/AnimationComponents.h`: `AnimationPlayer`, `AnimationParameters`, `Animator`, `AnimatorLayers`, `AnimationTarget`, `AnimationEvent` (ten sam układ co w C#).
- `me/animation/ClipSource.h`, `me/animation/ClipTools.h`: źródło `.clip` (krzywe, ścieżki, eventy), kompilacja do `.anim` v3, warstwy poprawek, klipy addytywne, redukcja / wygładzanie / pętla / przycięcie / tempo / kontakty stóp.
- `me/animation/PropertyAnimation.h`: ścieżki pól komponentów (adresy, mieszanie, kto liczy pole).
- `me/animation/Retarget.h`, `me/animation/Bvh.h`, `me/animation/IkSolvers.h`, `me/animation/PoseTools.h`: retargeting, BVH, IK (two-bone, FABRIK, CCD), lustro i biblioteka póz.
- `me/animation/AnimatorController.h`, `me/animation/StateMachine.h`: format `.animator` (z warstwami i maskami) i maszyna stanów bez póz (`stepMachine`, `enterState`); `AnimatorServerSystem` w `AnimationSystem.h` liczy maszyny wszystkich warstw na serwerze.
- `me/animation/AnimationSystem.h`: system klienta (`me::HostSystem` z pakietu me.netcode), `AnimationSystem::forWorld(world)->boneMatrix(entity, "bone", m)`; `AnimationAssets` (wczytane szkielety i klipy).
- `me/animation/Skeleton.h`, `me/animation/AnimationClip.h`: formaty `.skel` / `.anim`, `sampleClip`, `localToModel`, `posedBounds`.
- Renderer nie zależy od tego pakietu: pyta `me::skinPoseSource()` (`me/rendering/SkinnedPose.h`) o paletę kości encji. Inny pakiet (np. ragdoll) może podawać pozy tą samą drogą.
