# Efekty wizualne (VFX Graph)

Cząsteczki liczone na GPU, budowane z node'ów: od kilku iskier po deszcz z rozbryzgami, wybuchy z odłamkami ciągnącymi dym i tysiące świetlików, z których każdy naprawdę oświetla scenę. Efekt (`.vfx`) edytuje się w oknie **VFX Graph**, edytor kompiluje go do Slang/SPIR-V (`Library/Imported/<id>.vfxc`), a gra tylko go odtwarza.

## Jak to działa w rendererze

Efekty są częścią klastrowego renderera forward ([Universal Render Pipeline](package:me.render.universal)), a nie osobnym systemem rysowanym na końcu:

| Kiedy w klatce | Co |
|---|---|
| raz na klatkę (compute, przed widokami) | **symulacja**: spawn (liczba z CPU), Initialize, Update, zdarzenia GPU między systemami, zabijanie i kompaktowanie listy żywych cząstek |
| per widok, razem z klastrami świateł | **światła cząstek** (Output Particle Light) trafiają do tego samego bufora świateł co Point Lighty i są przypisywane do klastrów - oświetlają wszystko, także wodę i inne cząstki |
| cienie (kaskady głównego światła) | nieprzezroczyste / Alpha Clip wyjścia mesh z opcją *Cast Shadows* |
| przy geometrii nieprzezroczystej | wyjścia Opaque / Alpha Clip (np. odłamki jako meshe) - piszą głębię jak zwykłe obiekty |
| razem z przezroczystymi obiektami | wyjścia Additive / Alpha / Premultiplied i smugi (Output Particle Strip), sortowane razem z przezroczystymi obiektami (po środku bounds), a w środku systemu opcjonalnie od tyłu do przodu (bitonic sort na GPU); miękkie cząstki i Scene Color czytają kopię głębi / koloru sceny |

Kolizje z głębią sceny (deszcz, iskry) używają głębi z poprzedniej klatki, więc symulacja nie czeka na rysowanie.

## Pierwszy efekt

1. Panel Projekt → Create → **Visual Effect** → szablon (*Fire*, *Smoke*, *Sparks*, *Explosion*, *Magic Orb*, *Rain*, *Snow*, *Fireflies*, *Fountain*, *Portal*, *Trails*, *Aura* albo *Simple Loop*). Okno VFX Graph otwiera się od razu, podgląd gra.
2. Entity → Effects → **Visual Effect** (albo na pliku: *Add to the scene*): encja z komponentem `VisualEffect`.
3. Zmieniaj wartości w blokach - podgląd przelicza się po chwili. Ctrl+S zapisuje i aktualizuje scenę.

Asystent AI tworzy efekt z szablonu narzędziem MCP `vfx_create` (szablon i ścieżka pod `Assets/`), a potem kładzie go na encji (`VisualEffect.asset`) albo gra z C#.

## Okno VFX Graph

- **Konteksty** to kolumny: *Event* → *Spawn* (ile cząstek i kiedy, liczone na CPU) → *Initialize Particle* (nowe cząstki: pozycja, prędkość, czas życia, kolor...) → *Update Particle* (co klatkę: siły, kolizje, zmiany w czasie życia) → *Output Particle Quad / Mesh / Strip / Light*. Łączy je przepływ (Flow, białe linie z góry na dół). Każdy *Initialize* to osobny system cząstek z własną pojemnością.
- **Bloki** układa się w kontekstach (**+ Add block**), wykonują się od góry. Tytuł bloku można przeciągnąć (zmiana kolejności, także do innego kontekstu), checkbox wyłącza blok bez usuwania.
- **Operatory** (Spacja albo prawy przycisk) liczą wartości dla bloków: każdy node Shader Graph (matematyka, szumy, tekstury, własne node'y Slang) plus VFX: *Get Attribute*, *Age Over Lifetime*, *Random*, *Sample Curve / Gradient*, *Noise 3D*, *Curl Noise*, *SDF*, *Rotate 3D*, *Oscillator*, *Source Attribute*, *Scene Color*...
- **Blackboard**: właściwości efektu (np. `Rate`, `Color`). Eksponowane można ustawić per encja w Inspektorze i z C# bez rekompilacji.
- **Podgląd**: Play/Pause, Restart, Stop spawning (OnStop), prędkość, *Night* (bez słońca - widać emisję i światła cząstek), *Move* (efekt krąży: ślady w world space), bloom, wysyłanie zdarzeń.
- Krzywe i gradienty (np. *Size over Life*, *Color over Life*) edytuje się kliknięciem w podgląd krzywej / paska.
- **Arrange** układa graf od nowa (kolumna na system); **Note** dodaje notatkę (dwuklik - edycja, przeciąganie - przesuwanie).
- Klawisze: Ctrl+Z/Y, Ctrl+C/V/D, Delete, F (pokaż wszystko / zaznaczone), środkowy lub prawy przycisk - przesuwanie, kółko - zoom.

## Bloki

| Kategoria | Bloki |
|---|---|
| Spawn | Constant Spawn Rate, Single Burst, Periodic Burst, Variable Spawn Rate, Spawn Over Distance |
| Atrybuty | Set Attribute (dowolny atrybut: Set / Add / Multiply / Blend), Set Custom Attribute, Set Lifetime / Color / Size / Angle / Velocity Random, Velocity from Direction & Speed |
| Pozycja | Sphere, Box, Cone, Circle, Line, Torus, Sequential (objętość albo powierzchnia, opcjonalnie prędkość od środka), **Mesh** (na trójkątach modelu z assetu albo własnego modelu encji - także skinowanej postaci, więc aura podąża za animacją) |
| Siły | Gravity, Force, Linear Drag, Turbulence, Vortex, Attractor, Conform to Sphere, Speed Limit |
| Kolizje | Plane, Sphere, Box, Depth Buffer (odbicie, tarcie, opcjonalnie śmierć), Kill (Shape), Kill (Condition) |
| Życie | Size / Alpha / Color over Life, Attribute over Life, Speed over Life, Flipbook Player |
| Zdarzenia GPU | Trigger Event on Die / Rate / Always / Collide - cząstki rodzą się w innym systemie (sub-emitery: odłamki z dymem, rozbryzgi) |
| Wyjście | Multiply Size / Color, Camera Fade, Set Pivot, Orient to Velocity |

Wyjścia: quady (zwrócone do kamery, wzdłuż prędkości, poziome, pionowe, pod kątem), flipbooki, miękkie cząstki, kształt koła, oświetlone albo nie; meshe (nieprzezroczyste rzucają cienie); **strip** - wstęga przez ostatnie pozycje każdej cząstki (smugi pocisków, cięcia mieczem, komety: *Points*, *Sample Interval*, *Trail Time*, *Width*, *Taper*, *Fade*); światła cząstek (lumeny, zasięg).

## Wiele efektów naraz (MMO)

- **LOD spawnu**: Initialize Particle → *LOD Distance* D: od D do 2·D od kamery efekt rodzi coraz mniej cząstek, dalej niż 2·D - żadnych (żywe dożywają).
- **Budżet cząstek** (*Effect particle budget* w Project Settings → Rendering, per poziom jakości): gdy żywych cząstek jest więcej niż budżet, efekty dalej niż 15 m rodzą mniej, aż się zmieści; *Effect particles* i *Effect distance* skalują wszystkie efekty dla poziomu jakości (Low: połowa cząstek, krótsze dystanse LOD).
- **Pula instancji**: skończone efekty jednorazowe i te, które zniknęły z widoku, są odkładane i używane ponownie przez następny efekt tego samego assetu (bez alokacji GPU w czasie walki).
- Efekty poza ekranem nie są symulowane (decydują bounds); statystyki renderera pokazują żywe, odłożone i ponownie użyte instancje oraz skalę budżetu.

## C#

```csharp
// serwer: komponent jest replikowany - każdy klient widzi to samo
VisualEffects.Play(torch);                          // OnPlay
VisualEffects.SetProperty(torch, "Rate", 40f);      // eksponowana właściwość
VisualEffects.Stop(torch);                          // OnStop: cząstki dożywają

// zdarzenie z pozycją (np. trafienie): wiadomość do klientów
VisualEffects.SendEvent(sword, "Hit", position: hitPoint, color: new Vector4(1, 0.3f, 0.1f, 1));

// jednorazowy efekt bez encji (usuwa się sam, gdy zgaśnie)
VisualEffects.PlayOneShot(explosion, position);
```

`SetLocalProperty` zmienia wartość tylko u tego klienta (np. kosmetyka), `AliveParticles` zwraca liczbę żywych cząstek.

## Ograniczenia

- Cienie rzucają tylko nieprzezroczyste cząstki-meshe i tylko od głównego światła (kaskady); quady i smugi nie. Cząstki nie trafiają do prepassu (SSAO/SSR ich nie widzą).
- Światła cząstek nie mają cieni; najwyżej 4096 na klatkę.
- Sortowanie wewnątrz systemu: do 65536 cząstek; pojemność systemu do 4 mln.
- Smugi: do 64 punktów na cząstkę, bez sortowania wewnątrz systemu. Position: Mesh - jeden mesh na system.
- Każdy efekt jest kompilowany trzy razy: dla poziomów Full i Compat renderera ([Grafika](package:me.graphics)) i dla WebGPU ([Grafika (WebGPU)](package:me.graphics.webgpu)). Na Compat (starsze karty) Position: Mesh czyta siatkę przez podpięte bufory zamiast adresów; efekty działają tak samo. Efekt skompilowany przez silnik starszy niż poziom Compat jest kompilowany ponownie, gdy edytor otwiera projekt.
