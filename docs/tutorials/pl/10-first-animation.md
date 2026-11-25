# 9. Pierwsza własna animacja: od klucza do gry

Na planszy pojawią się drzwi, które otwierają się, gdy gracz podejdzie, a lampa nad nimi rozbłyska. Animację zrobisz w edytorze kluczami (bez programu 3D), a kod gry powie tylko „zagraj”. Oba klienty zobaczą ten sam ruch w tej samej chwili, a przez sieć nie poleci ani jeden bajt na klatkę ruchu: każda strona liczy go sama z tego samego klipu.

| Pojęcie | Co to jest |
|---|---|
| **klip** (`.clip`) | plik z kluczami: jak zmieniają się pola komponentów (i kości) w czasie |
| **klucz** | wartość pola w chwili czasu; między kluczami silnik liczy krzywą |
| **ścieżka** | jedno animowane pole jednej encji, np. obrót drzwi albo jasność lampy |
| **event klipu** | nazwany moment klipu („Opened” w 1,5 s), który kod gry dostaje jak zdarzenie |

## Drzwi z zawiasem

Drzwi obracają się wokół zawiasu, a nie środka, więc zawias będzie osobną encją, a skrzydło i lampa będą do niego przyczepione.

1. **Encja → Pusta encja**, nazwa `Door`. Postaw ją tam, gdzie ma być zawias.
2. **Encja → Obiekt 3D → Sześcian**, nazwa `Leaf`, Skala `1, 2, 0.1`. Przesuń go o pół szerokości w bok od zawiasu (pozycja X o 0,5 większa niż `Door`).
3. W Hierarchii przeciągnij `Leaf` na `Door`. Skrzydło jest teraz przyczepione (komponent `Attachment`) i obraca się razem z zawiasem.
4. **Encja → Światło → Światło punktowe**, nazwa `Lamp`, nad drzwiami, jasność `0`. Też przeciągnij je na `Door`.

## Klip: klucze

1. Zaznacz `Door` i otwórz **Okno → Animacja → Animacja**. Kliknij **+** (*Nowy klip*) w pasku okna. Powstaje `Assets/Animations/Door.clip`, a `Door` dostaje `AnimationPlayer`, który go gra. Tutaj klip uruchomi kod gry, więc usuń `AnimationPlayer` z `Door` w Inspektorze (okno zostaje przy klipie).
2. Włącz **Nagrywaj** (czerwona kropka). Od teraz każda zmiana pola w Inspektorze albo gizmo zostaje kluczem w miejscu kursora czasu.
3. Kursor na `0`: obrót `Door` wokół Y ustaw na `0` (klucz w 0 s, drzwi zamknięte).
4. Kliknij linijkę czasu na `1.5` i ustaw obrót Y na `90`. Na liście ścieżek pojawia się `Transform.rotation` z dwoma kluczami.
5. Zaznacz `Lamp` (okno zostaje przy klipie `Door`, bo lampa to część jego drzewa). Kursor na `1.0`: jasność `0`. Kursor na `1.5`: jasność `2500`. Ścieżka lampy trafia do tego samego klipu, a lampa dostaje komponent `AnimationTarget`, po którym klip ją rozpoznaje (także w prefabie i w jego kopiach).
6. Wyłącz **Nagrywaj** i przeciągnij kursor po linijce: drzwi i lampa poruszają się w widoku sceny. To tylko podgląd: scena się nie zmieniła, a zapis sceny i Ctrl+Z sceny widzą drzwi zamknięte.
7. **Tab** przełącza na krzywe. Zaznacz klucze obrotu i w prawym panelu ustaw **Styczne → auto**, żeby drzwi ruszały i zatrzymywały się łagodnie.

W ustawieniach klipu (prawy panel, gdy nic nie jest zaznaczone) odznacz **Pętla**: drzwi otwierają się raz i zostają otwarte.

## Event „Opened”

Kursor na `1.5`, prawy klik na pasku eventów nad ścieżkami → **Dodaj event tutaj**. W prawym panelu nazwa `Opened` i zaznaczona **Rozgrywka (serwer)**: taki event emituje serwer, do logiki gry. Odznaczony byłby kosmetyczny i przychodziłby na klientach (np. dźwięk skrzypnięcia). **Ctrl+S** zapisuje klip.

## Komponent drzwi

W `Scripts/Shared` utwórz **Komponent C#** `Door`:

```csharp
using MultiEngine;

namespace PierwszaGra;

/// <summary>Drzwi, które otwierają się, gdy gracz podejdzie.</summary>
[Component]
public partial struct Door : IComponent
{
    [AssetType(AssetKind.Animation)] public AssetRef OpenClip;   // klip z okna Animacja
    public bool Opened;
}
```

Dodaj go do `Door` i przeciągnij `Door.clip` z Projektu na pole *Open Clip*.

## System serwera

W `Scripts/Server` utwórz **System serwera C#** `DoorSystem`:

```csharp
using System.Numerics;
using MultiEngine;

namespace PierwszaGra;

public sealed class DoorSystem : ServerSystem
{
    const float OpenRange = 3f;

    public override void OnTick(float dt)
    {
        foreach (var door in World.Query<Door>())
        {
            ref var d = ref World.Get<Door>(door);
            if (d.Opened) continue;
            var at = World.Get<Transform>(door).Position;
            foreach (var hero in World.Query<Score>())
            {
                if (Vector3.Distance(World.Get<Transform>(hero).Position, at) > OpenRange) continue;
                d.Opened = true;
                Animation.Play(door, d.OpenClip);   // u wszystkich klientów od tego samego ticku
                break;
            }
        }
    }

    // eventy klipów z zaznaczoną "Rozgrywka (serwer)" przychodzą tutaj
    [Handler]
    void OnAnimation(in AnimationEvent e)
    {
        if (e.Name == "Opened") Log.Info($"drzwi {e.Entity} są otwarte");
    }
}
```

`Animation.Play` z plikiem `.clip` gra go tak, jak go ustawiono w oknie (tu raz, bez pętli). Serwer zapisuje w `AnimationPlayer`, od którego ticku klip gra, a każdy klient zaczyna go w tym samym ticku, więc drzwi są u wszystkich w tej samej pozycji, także u gracza, który dołączy w trakcie ruchu.

## W grze

Uruchom grę z dwoma klientami i podejdź do drzwi. Otwierają się u obu, lampa rozbłyska, a w konsoli serwera pojawia się `drzwi ... są otwarte`. Zaznacz `Door` w trybie gry: okno Animacja pokazuje, co gra na tej encji (klip, czas, wagi), u klienta i na serwerze.

Ile to kosztuje sieć: obrót drzwi i jasność lampy to pola replikowane, więc liczy je każda strona sama i w czasie ruchu nie są wysyłane. Po końcu klipu serwer wysyła raz wartości końcowe. Gdyby pole miał liczyć tylko serwer, prawy klik na ścieżce → **Liczona na → Serwer (wysyła klientom)**: wtedy zmiany lecą zwykłą replikacją. **Tylko klienci (kosmetyczne)** to ruch, którego serwer w ogóle nie liczy (np. kołysanie szyldu).

## Co dalej

- Postać z kośćmi: ten sam klip może mieć ścieżki kości. Okno Animacja pokazuje szkielet modelu: kliknij staw, obróć gizmo w trybie Nagrywaj, a panel **Poza** daje IK, piny, lustro i bibliotekę póz.
- Animacja z pliku (FBX, motion capture) do poprawienia: Inspektor modelu → **Edytuj (warstwa poprawek)** zapisuje poprawki osobno, więc ponowny import pliku ich nie kasuje.
- Animacja z innej postaci albo z BVH: okno **Retarget** (Okno → Animacja).
- Atak górną połową ciała w trakcie chodu: warstwy w oknie **Animator** i `Animation.SetLayerWeight`.
- Gotowe przykłady: Menedżer pakietów → Animacja → Przykłady → **Doors and Lights** (to, co tutaj, dla trzech drzwi) i **Retargeted Mocap**.

[Animation.Play](api:Animation.Play), [AnimationEvent](api:AnimationEvent), [AnimationTarget](api:AnimationTarget), strona pakietu [Animacja](package:me.animation).
