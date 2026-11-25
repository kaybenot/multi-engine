# Edycja animacji: klipy, klucze, właściwości komponentów, retargeting, podglądy (pakiet me.animation)

Dokument projektowy rozbudowy pakietu `me.animation` (wersja wyjściowa 0.4) o pełną edycję animacji w edytorze:
własne klipy `.clip` z kluczami kości i dowolnych pól komponentów, odtwarzanie w ECS po obu stronach sieci,
warstwę poprawek nad klipami z importu, retargeting, podglądy i narzędzia do pozowania. Opisuje stan wyjściowy
sprawdzony w kodzie, decyzje (i miejsca, gdzie kod zmienił plan), formaty plików, adresowanie, systemy i ich
kolejność, sieć, podglądy, etapy i otwarte sprawy. Każdy etap to osobny commit („Edycja animacji, etap N: …”).

Status etapów: sekcja [Postęp](#10-postęp). Pomiary: [animation-editing-benchmark.md](animation-editing-benchmark.md).

---

## 1. Stan wyjściowy (sprawdzony w kodzie)

| Obszar | Co jest | Gdzie |
|---|---|---|
| Klipy | `.anim` w `Library/Imported/<id>.anim` (v2): wszystkie klipy pliku modelu. Nagłówek z metadanymi (nazwa, długość, `sampleRate`, `frameCount`, flagi, `rootVelocity`, liczba ścieżek, offset kluczy), potem klucze. Ścieżka = kość po nazwie (`nameHash`, FNV-1a), kanały T/R/S: jeden klucz (stały) albo jeden na klatkę. Próbkowanie: dwa odczyty i `lerp`/`nlerp`. `readClips(..., metadataOnly)` czyta same metadane (serwer). | `AnimationClip.h/.cpp` |
| Szkielet | `.skel`: kości (nazwa, rodzic, rest, inverse bind, pudełko). Wyszukiwanie po haszu liniowo. Duplikaty nazw nie są wykrywane. | `Skeleton.h/.cpp` |
| Komponenty | `AnimationPlayer { clip[64], clips (Asset), speed, fade, flags, sequence }`, `AnimationParameters` (8 slotów), `Animator { controller, state, sequence, speed }`, zdarzenie `AnimationEvent { entity, nameHash, name[64], state[64] }`. Lustra C# z tym samym układem. | `AnimationComponents.h`, `Managed/*.cs` |
| Klient | `AnimationSystem` (`HostSystem` klienta): pętla po encjach z `Model`, których mesh ma szkielet; stan w `unordered_map<EntityId, Instance>`; czas klipu sumowany z `dt` od chwili, gdy klient zobaczył zmianę (`sequence`). Cross-fade, blend trees (wspólna faza), Animator (podąża za stanem z serwera, przejścia z `enterState`). | `AnimationSystem.h/.cpp` |
| Serwer | `AnimatorServerSystem`: maszyny stanów (bez póz), zapisuje `Animator.state/sequence`, emituje eventy rozgrywki stanów. `AnimationPlayer` serwer tylko replikuje (nie liczy czasu klipu). | `AnimationSystem.cpp` |
| Pozy w renderze | `SkinPoseSource` (me.rendering) — jedno źródło na proces, `AnimationPackage::pose()` pyta `AnimationSystem::forWorld(world)`. Świat edycji nie ma `AnimationSystem`, więc w trybie edycji modele są w bind pose. Scene view wywołuje `applySkinPose` także dla świata edycji, więc wystarczy, żeby źródło znało pozy encji w podglądzie. | `SkinnedPose.h`, `EditorViewport.cpp:836`, `WorldView.h` |
| Assety | `.blendtree` i `.animator` mają typ `Animation` (`AssetDatabase::typeFromExtension`), czytane z `Assets/` w runtime z hot reloadem co 1 s (`lookupAssetFile`). Build gry kopiuje `Library/Imported/*.anim` na serwer i klienta, `.skel` tylko klientowi, pliki z `Assets/` (poza modelami, teksturami) obu stronom. | `AssetDatabase.cpp:50`, `GameBuild.cpp:520` |
| Import | `ModelImporter.cpp`: kości z węzłów, klipy próbkowane 30 Hz (`kClipSampleRate`), `makeInPlace` (pozioma składowa kości korzenia → `rootVelocity`), nazwy klipów (`clipName`: „mixamo.com” → nazwa pliku). Ponowny import, gdy `clipFileVersion(.anim) < kClipFileVersion`. | `me.modelimport.assimp/editor/ModelImporter.cpp` |
| Rejestr komponentów | `FieldDesc { name, offset, size, kind, mode, quant…, assetTypes, flags }`, `FieldKind` (Raw, Bool, Int, UInt, Float, Vec3, Asset, String, Quat), `SyncMode` (None, Unreliable, Reliable, OwnerOnly). Flagi pól: `kFieldAngle`, `kFieldTransient`. C# rejestruje lustro komponentu z C++ tylko po sprawdzeniu rozmiaru (opis z C++ wygrywa). | `ComponentRegistry.h`, `ManagedModule.cpp:95` |
| World | Gęste pule; `get` to wyszukanie w haszu; `entitiesWith(c)[i]` + `denseData(c)` pozwala zapamiętać indeks i sprawdzić go w O(1) (`entitiesWith(c)[i] == e`). `trackStructuralChanges` ma już jednego konsumenta (AOI serwera) — drugi „zjadłby” zmiany. | `World.h` |
| Sceny i prefaby | JSON, komponenty i pola po nazwach. `"id"` to numer encji z chwili zapisu; `loadPrefabEntities` nadaje nowe numery i przepina `Attachment::parent`. Duplikacja w edytorze: `EditScene::duplicate` = zapis encji bez `id` i wczytanie (kopia zostaje w tym samym drzewie `Attachment`, bo `parent` się kopiuje). Upgradery: `registerSceneUpgrader`. | `Scene.h/.cpp`, `editor/src/EditScene.cpp:329` |
| `Attachment` | `parent`, `localPosition`, `localRotation`, `bone[64]`. Serwer: `updateAttachments` po ticku. Klient: `sampleTransform` liczy dziecko z interpolowanego rodzica (albo jego kości). | `Builtins.h/.cpp`, `ClientHost.cpp:740` |
| Sieć | `MapInstance::replicate` porównuje dane komponentu z cieniem (`reliableSent`, `acked`) maską wszystkich pól danego trybu; brak maski per encja. Tick: systemy pakietów działają przed `++tick_`, więc stan po ticku `T` (`currentTick() == T`) wychodzi z numerem `T + 1`. Klient: `renderTick()` = szacowany tick serwera − `interpolationDelay`; `sampleTransform` interpoluje historię próbek `Transform` (nie czyta żywego komponentu, jeśli jest historia). | `MapInstance.cpp:90, 519`, `ClientHost.cpp:720` |
| Fizyka | Ciało `Kinematic` na serwerze w `sync` idzie `MoveKinematic(pozycja z Transform, dt)` — Jolt liczy z tego prędkość, więc postać (`CharacterVirtual::UpdateGroundVelocity`) jedzie z platformą. `sync` jest wywoływany po systemach pakietów, przed `step`. Na kliencie ciała są kinematycznymi proxy ustawianymi z `Transform`. | `JoltPhysicsWorld.cpp:537, 928` |
| Edytor | `EditorPackage`: okna, `drawAssetInspector`, `drawSceneOverlay`, `sceneTool`, `renderOffscreen`, `registerTools` (MCP). Undo: `UndoService` + `UndoStack` / `SnapshotUndo`; okno wiąże stos w trakcie rysowania. Podglądy offscreen: własny `render::SceneRenderer` (`VfxPreview`). Oś czasu: `AudioDesigner`. | `EditorPackage.h`, `Undo.h`, `me.vfx/editor/VfxPreview.*`, `me.audio/editor/AudioDesigner.*` |

## 2. Decyzje i zmiany planu

Założenia z zadania, które po przeczytaniu kodu wyglądają inaczej (albo wymagały doprecyzowania):

1. **`AnimationTarget` jest w pakiecie, nie w rdzeniu.** Rdzeń dostaje tylko ogólny mechanizm: flagę pola
   `kFieldUniqueOnCopy` (ComponentRegistry.h). Edytor przy duplikowaniu encji (`EditScene::duplicate`) nadaje
   takim polom nową losową wartość (gdy była niezerowa); wczytanie sceny / prefabu ich nie zmienia. Dzięki temu
   rdzeń nie wie nic o animacji, a zachowanie przy duplikacji i instancjonowaniu jest dokładnie takie, jak
   w planie: kopia części w tym samym drzewie dostaje nowe id, 100 instancji prefabu drzwi ma te same id części.
2. **Tick startu: `startTick` + `startTime` w `AnimationPlayer` i `startTick` w `Animator`** (nowe pola na końcu
   struktur, lustra C# też). Sam tick nie wystarczy, bo `speed` i pauza zmieniają się w trakcie klipu: serwer
   przy każdej zmianie prędkości / pauzy „przesuwa bazę” (`startTime` = czas klipu w chwili zmiany, `startTick` =
   tick zmiany), więc czas klipu to zawsze `startTime + (tick − startTick) · dtTicku · speed` (pauza: `startTime`).
   `startTick` zapisuje **system serwera** (nie C#): widzi zmianę `sequence` / klipu w tym samym ticku, w którym
   zrobił ją kod gry, więc obie zmiany idą do klienta w tej samej wiadomości. Wartość to numer stanu, w którym
   zmiana wychodzi (`currentTick() + 1`), czyli ta sama skala co `renderTick()` klienta.
   Klient zaczyna klip (cross-fade), gdy `renderTick() ≥ startTick` — w tym samym momencie, w którym pokazuje
   interpolowany `Transform` z tego ticku; spóźniony gracz od razu liczy właściwą fazę. Encje lokalne klienta
   (`e ≥ kFirstLocalEntity`) i `startTick == 0` (świat bez serwera, np. podgląd) liczą czas z `dt` jak dotąd.
3. **Maska pól sterowanych jest w `MapInstance`, nie w komponencie.** `MapInstance::setDrivenFields(e, c, mask)`:
   te pola nie biorą udziału w porównaniu z cieniem (ani niezawodnym, ani zawodnym). Wyczyszczenie maski
   sprawia, że różnica z cieniem wraca, więc **wartość końcowa wychodzi sama, raz** (bez osobnego mechanizmu).
   Spawn (także spóźniony gracz) wysyła pełny komponent — klient i tak od razu nadpisuje pola sterowane.
   Po stronie klienta `ClientHost::setTransformDriven(e, bits)`: `sampleTransform` bierze sterowane części
   `Transform` z żywego komponentu (który pisze system animacji na czasie interpolacji), a resztę dalej
   interpoluje z historii.
4. **Kto liczy pole** (tryb `auto` ścieżki):
   | pole | serwer | klient |
   |---|---|---|
   | replikowane (`Unreliable` / `Reliable` / `OwnerOnly`) | liczy, nie wysyła | liczy |
   | `None` w komponencie, który ma jakiekolwiek pole replikowane albo istnieje u klienta | nie | liczy |
   | `None` w komponencie bez pól replikowanych, który istnieje na serwerze | liczy | liczy, jeśli komponent istnieje u klienta |
   Rejestr nie mówi, czy komponent C# jest „serwerowy” (Game.Server) czy wspólny — oba wyglądają tak samo. Stąd
   reguła trzeciego wiersza: pola komponentu bez replikacji liczy każda strona, która ten komponent ma (koszt
   na serwerze jest pomijalny, a wynik poprawny). Ścieżka może to nadpisać: `"side": "client" | "server" | "both"`.
5. **Pozy kości w świecie edycji: jawne pozy w źródle pozy pakietu**, nie `AnimationSystem` w świecie edycji.
   `anim::PoseOverrides` (runtime pakietu): `set(world, entity, skeleton, pose lokalna)` liczy paletę;
   `AnimationPackage::pose()` pyta najpierw system świata, potem nadpisania. Okno Animation i okno Preview
   wstawiają tam pozy podglądu; nic w świecie edycji się nie zmienia (scena nie jest brudzona).
6. **Fizyka bez zmian.** `MoveKinematic` już liczy prędkość ciała z przesunięcia, a postać bierze prędkość
   podłoża. System właściwości serwera jest `HostSystem`, więc działa po gameplayu i przed `physics.sync/step`
   tego samego ticku — drzwi z kolizją ruszają bryłą w tym samym ticku. Postać przesuwana jest w
   `moveCharacters` na początku ticku, więc reaguje na ruch platformy z opóźnieniem jednego ticku (tak jak na
   każdy ruch sterowany z C#).
7. **Krzywe właściwości w runtime: próbki**, jak kości (decyzja po pomiarze, patrz benchmark: próbka to dwa
   odczyty i `lerp`, segment Hermite'a to wyszukanie segmentu + wielomian). Kanały skokowe (`Bool`, `Int`,
   `UInt`, `Asset`) jako lista kluczy. `sampleRate` klipu: 30 (domyślnie) albo 60.
8. **Jeden format skompilowany dla klipów z modelu i `.clip`.** `.clip` kompiluje się do
   `Library/Imported/<id>.anim` (ten sam czytnik, ten sam `AnimationAssets::clips(id)`), więc `AnimationPlayer`,
   blend trees i stany Animatora grają `.clip` przez to samo pole `clips` / `motion`. Plik `.anim` v3 ma trzy
   części: metadane (z eventami, markerami i adresami), ścieżki właściwości, ścieżki kości. Serwer czyta
   pierwsze dwie (`ClipLoad::Properties`), klient całość. Pliki v1/v2 są czytane dalej; importer modeli nie
   wymusza ponownego importu z powodu v3 (próg ponownego importu zostaje na v2).
9. **`.clip` jest kompilowany przez importer pakietu edytora**, a w runtime (tryb gry w edytorze) również
   przeładowywany: `AnimationAssets` sprawdza co 1 s czas zapisu `.anim`, więc zapis `.clip` w edytorze →
   import → nowy `.anim` → klip podmienia się w grze (jak `.blendtree`). Build gry dostaje `.anim` jak dotąd.
10. **Binding (adres → pamięć) bez wyszukiwania po nazwie w pętli.** Raz na parę (klip, encja) adres jest
    zamieniany na `(encja celu, ComponentId, offset, rodzaj)`; w klatce sprawdzany jest tylko zapamiętany indeks
    w gęstej puli (`entitiesWith(c)[i] == cel`, O(1)) — gdy komponent się przesunął (swap-remove), jeden
    `denseIndex`; gdy zniknął, ścieżka czeka na ponowne rozwiązanie. Cele w drzewie `Attachment` są
    weryfikowane ponownie co 0,5 s (zmiana rodzica / nowa część) — bez drugiego konsumenta dziennika zmian.
11. **Eventy klipów `.clip` z metadanych.** `AnimationEvent` dostaje na końcu `value` (float), `text[32]` i
    `clip[64]`; dla eventów stanu Animatora `clip` jest pusty. Serwer emituje eventy rozgrywki, klienci
    kosmetyczne; w mieszaniu tylko z ruchu o wadze ≥ `eventWeight` klipu (domyślnie 0,5).
12. **Klipy addytywne i warstwy** (etap 7) — kości addytywne względem pozy referencyjnej (pierwsza klatka albo
    inny klip), właściwości addytywne dodają różnicę do wartości bazowej.

## 3. Formaty

### 3.1 Źródło `.clip` (JSON, `Assets/**`, typ `Animation`)

```json
{
  "version": 1,
  "name": "DoorOpen",
  "length": 1.5,
  "sampleRate": 30,
  "loop": false,
  "additive": false,
  "afterEnd": "keep",
  "eventWeight": 0.5,
  "tracks": [
    { "bone": "Hips", "property": "rotation", "rotation": "euler",
      "curves": [ { "keys": [ {"t": 0, "v": 0}, {"t": 0.5, "v": 30, "interp": "linear"} ] }, {"keys": []}, {"keys": []} ] },
    { "target": "self", "component": "MultiEngine.Transform", "field": "rotation", "rotation": "euler",
      "curves": [ {"keys": []}, {"keys": [ {"t": 0, "v": 0}, {"t": 1.5, "v": 95, "in": 0, "out": 0, "tangent": "free"} ]}, {"keys": []} ] },
    { "target": "5f0c2a9b31d7e804", "label": "Lamp", "component": "MultiEngine.PointLight", "field": "intensity",
      "side": "client", "curves": [ {"keys": [ {"t": 0, "v": 0}, {"t": 0.1, "v": 800} ]} ] }
  ],
  "events": [ {"t": 1.4, "name": "Opened", "server": true, "value": 0, "text": ""} ],
  "markers": [ {"t": 0.25, "name": "FootL"} ]
}
```

* `tracks[]`: albo `bone` (kość po nazwie, `property`: `position` / `rotation` / `scale`), albo adres pola:
  `target` (`"self"` albo 16 znaków hex id `AnimationTarget`), `label` (nazwa encji — tylko do czytania i
  podpowiedzi przypisania), `component`, `field`, opcjonalnie `axis` (0/1/2: jedna oś `Vec3`), `side`.
* Krzywe: tyle, ile składowych: `Float`/oś/`Bool`/`Int`/`UInt`/`Asset` 1, `Vec3` 3, rotacja `euler` 3
  (stopnie, X = pitch, Y = yaw, Z = roll, kolejność silnika: `quatFromYawPitchRoll`), rotacja `quaternion` 4
  (x, y, z, w; np. po imporcie mocapu). Pusta krzywa = składowa nieanimowana (wartość z pozy spoczynkowej /
  bieżąca wartość pola).
* Klucz: `t` (s), `v`, opcjonalnie `in`/`out` (styczne, jednostki/s), `inWeight`/`outWeight`
  (0..1, domyślnie 1/3), `interp` (`constant` / `linear` / `cubic`, domyślnie `cubic`), `tangent` (`auto` /
  `clamped` / `free` / `broken`, domyślnie `clamped`). Pola z wartością domyślną nie są zapisywane (krótkie
  diffy). Rodzaje skokowe ignorują styczne; `Asset` zapisuje `v` jako hex id.
* `afterEnd`: `keep` (pole zostaje z ostatnią wartością) albo `restore` (wraca do wartości sprzed klipu).
* Etap 4: `"base": {"model": "<id>", "clip": "Run"}` + `"mode"` ścieżek (`additive` / `override` z `weight`,
  `from`, `to`, `blend`) — warstwa poprawek nad klipem z importu.
* Walidacja (`ClipSource::validate`): długość > 0, klucze posortowane, liczba krzywych zgodna z rodzajem, brak
  pól `Raw`/`String`, brak komponentów z listy zakazanej (`AnimationPlayer`, `Animator`,
  `AnimationParameters`, `AnimationTarget`, `Attachment.parent`, komponenty sieci `ServerOnly`/`Static`/
  `Relevance`/`AlwaysRelevant`/`ClientOnly`, `CharacterController`) — jedna lista w `ClipSource.cpp`.

### 3.2 Skompilowany `.anim` v3

```
u32 magic "MEAN", u32 version = 3, u32 clipCount
per klip (metadane):  str name, f32 duration, f32 sampleRate, u32 frameCount, u32 flags, vec3 rootVelocity,
                      u32 boneTracks, u64 boneOffset,
                      f32 eventWeight, u32 events [f32 t, str name, u8 server, f32 value, str text],
                      u32 markers [f32 t, str name],
                      u32 propertyTracks [u64 target, str label, str component, str field, i8 axis, u8 side, u8 type],
                      u64 propertyOffset
część 2 (właściwości), per klip, per ścieżka: u8 constant; ciągłe: f32 × (1 albo frameCount) × składowe;
                      skokowe: u32 n [f32 t, u64 raw]
część 3 (kości), per klip: jak v2
```

Flagi klipu: `kClipLoop`, `kClipAdditive`, `kClipRestoreAfter`. `readClips(path, set, ClipLoad)`:
`Metadata` (dawne `metadataOnly = true`), `Properties` (serwer: metadane + właściwości), `All`.

### 3.3 `.retarget` (etap 5), biblioteka póz `.poselib` (etap 6)

```json
{ "version": 1, "source": "<model id>", "target": "<model id>", "mode": "names" | "humanoid" | "chains",
  "names": {"mixamorig:Hips": "pelvis"},
  "chains": [ {"source": "TentacleA", "target": "Tentacle", "rotation": "relative", "translation": "none", "ik": false} ],
  "hipsScale": "legs", "footIk": true }
```
```json
{ "version": 1, "skeleton": "<model id>",
  "poses": [ {"name": "Guard", "bones": {"Spine": {"t": [x,y,z], "r": [x,y,z,w], "s": [x,y,z]}}} ] }
```
Kości pozy są po nazwach (lokalne transformacje), więc poza pasuje do każdego modelu o tych samych nazwach;
`skeleton` to model, na którym ją zrobiono (miniatury, gdy okno Animation nic nie pokazuje).
Opis humanoida i łańcuchy kości szkieletu są w `.meta` modelu (`"humanoid": {...}`, `"chains": [...]`).

### 3.4 Warstwy w `.animator` i klip addytywny (etap 7)

```json
{ "version": 1, "parameters": [...], "states": [...], "transitions": [...], "defaultState": "Walk",
  "layers": [ { "name": "UpperBody", "blend": "override", "weight": 1, "weightParameter": "Aim",
                "mask": {"preset": "upperBody", "bones": ["Spine2"], "exclude": ["Neck"]},
                "states": [...], "transitions": [...], "defaultState": "Empty" } ] }
```
Bez `layers` plik jest taki jak w 0.4. Klip addytywny: `"additive": true` i opcjonalnie
`"additiveReference": {"model": "<id modelu albo .clip>", "clip": "Idle", "time": 0}` (bez niego: pierwsza klatka).

## 4. Adresowanie encji w klipie

* Komponent `AnimationTarget { uint64_t id; }` (pakiet, pole `Reliable` z flagą `kFieldUniqueOnCopy`). Dodaje
  go edytor tylko celom ścieżek (okno Animation przy „Dodaj właściwość” na encji innej niż `self`).
* Adres ścieżki: `(cel, komponent, pole[, oś])`. Cel `self` = encja, na której gra klip; inaczej encja z tym id
  `AnimationTarget` w drzewie `Attachment` encji (dowolnie głęboko, BFS od korzenia — korzeniem jest encja
  z klipem). Indeks dzieci budowany raz na klatkę, tylko gdy coś trzeba rozwiązać.
* W runtime brakujący cel = ścieżka pominięta + jedno ostrzeżenie w logu na (klip, ścieżka).
* Edytor: gdy klip trafia na drzewo bez pasujących id, proponuje przypisanie po `label` (nazwie encji); ścieżki
  bez celu są żółte, okno „Przypisz cel” wybiera encję z drzewa (nadaje jej `AnimationTarget` z id ścieżki).
* Kości: po nazwie, jak dotąd; importer ostrzega o powtórzonych nazwach kości.

## 5. Odtwarzanie i systemy

* Klient — `AnimationSystem` (jak dotąd `HostSystem` klienta, `forWorld`), przebudowany: pętla po gęstych pulach
  `AnimationPlayer` i `Animator` (nie po `Model`), stan encji w gęstym wektorze z indeksem zapamiętanym przy
  pozycji w puli. Na encję: ruchy (klip / drzewo / stany maszyny) z wagami → kości (gdy model ma szkielet) i
  właściwości (gdy któryś ruch ma ścieżki właściwości). Encja bez szkieletu i bez właściwości kosztuje jedno
  sprawdzenie.
* Serwer — `AnimationServerSystem` (dawny `AnimatorServerSystem`, nazwa zostaje jako alias): maszyny stanów,
  `startTick` odtwarzaczy, eventy rozgrywki klipów, właściwości liczone przez serwer, maska pól sterowanych.
* Mieszanie właściwości: `Float`/`Vec3`/oś — średnia ważona; `Quat` — suma ważona z wyrównaniem znaku + normalizacja
  (nlerp); skokowe — wartość ruchu o największej wadze. Pole obecne w części ruchów: wagi normalizowane po ruchach,
  które je mają (`keep`), albo dopełnione wartością sprzed animacji (`restore`). Wartość „sprzed animacji”
  zapamiętana przy pierwszym zapisie.
* Kolejność na serwerze: gameplay C# → systemy pakietów (animacja) → `physics.sync + step` → replikacja.
  Na kliencie: sieć → C# → systemy pakietów (animacja) → render.

## 6. Sieć

* Przez sieć idzie tylko „który klip / stan, od którego ticku” (`AnimationPlayer`, `Animator`).
* Pola sterowane klipem: maska w `MapInstance` (pkt 2.3), po zakończeniu klipu jedna wysyłka wartości końcowej.
* Pozy kości liczy tylko klient.
* Blend trees i maszyny stanów mają fazę liczoną z `dt` po obu stronach (waga zależy od parametrów, więc nie ma
  zamkniętego wzoru na fazę od ticku startu): faza na początku stanu jest wyrównana do `startTick`, potem obie
  strony sumują `dt` (różnica ograniczona do różnicy kroków; „Otwarte sprawy”).

## 7. Podglądy

1. Świat edycji: sesja podglądu okna Animation (zapamiętane wartości pól → zapis próbek → przywrócenie),
   kości przez `PoseOverrides`. Wyjście z podglądu: zamknięcie okna, zmiana zaznaczenia, Play, zapis sceny.
   Zmiany idą bez `markSceneChanged`, poza `UndoService`.
2. Okno Animation Preview: własny `SceneRenderer` (wzór `VfxPreview`), świat podglądu z kopią modelu.
3. Inspektor (model / `.clip` / `.blendtree`): jeden współdzielony mały podgląd, gra klip pod kursorem.
4. Tryb gry: okno Animation pokazuje stan zaznaczonej encji (tylko do odczytu).

## 8. Etapy

| Etap | Zakres |
|---|---|
| 0 | rozpoznanie, ten dokument, benchmark (pomiar bazowy kości) |
| 1 | `.clip` + kompilacja `.anim` v3, `AnimationTarget`, binding, system właściwości (klient + serwer), mieszanie, `startTick`, maska pól, eventy klipów, C# API, MCP `animation_clip`, testy, pomiary |
| 2 | okno Animation (oś czasu, ścieżki, dopesheet, krzywe, nagrywanie, eventy, pozowanie kości), podgląd w świecie, przypisywanie celów, undo |
| 3 | okno Animation Preview, podgląd w Inspektorach, widok trybu gry |
| 4 | warstwa poprawek (`base`), wyodrębnianie, redukcja kluczy, wygładzanie, pętla, przycinanie, tempo, kontakty stóp |
| 5 | retargeting A/B/C, BVH, two-bone IK, okno Retarget |
| 6 | `IkSolvers.h`, IK i piny, lustro, kopiuj/wklej pozę, onion skin, trajektorie, biblioteka póz |
| 7 | klipy addytywne, warstwy Animatora z maskami, `SetLayerWeight`, MCP z warstwami |
| 8 | API edytora C#, MCP `animation_retarget`, dokumentacja, sample, tutorial |

## 9. Otwarte sprawy

* Synchronizacja faz blend trees po markerach (`FootL` / `FootR`): markery są w klipach i w metadanych `.anim`, ale
  fazy klipów drzewa nadal dzieli tylko znormalizowany czas. Propozycja: przy wiązaniu drzewa mapa faza → faza między
  klipami z kolejnych par markerów (odcinkami liniowa), liczona raz na drzewo.
* Pliki testowe z licencją pozwalającą na dołączenie (postacie Quaternius CC0, mocap CMU) nie zostały pobrane: sieć z
  tej sesji nie była używana do pobierania assetów. Testy retargetu i BVH używają szkieletów i plików generowanych w
  kodzie. Propozycja: dodać do `Samples~` jedną postać CC0 i kilka plików CMU (z adnotacją licencji) i test regresji
  wykrywania humanoida na nich.
* Retargeting w runtime (pakiet, który przenosi pozę na inny szkielet w trakcie gry) — poza zakresem; solvery IK są
  wspólne (`IkSolvers.h`).
* Porównanie „nałożone” w oknie Preview: druga siatka półprzezroczysta wymaga materiału przezroczystego w rendererze
  dla siatek ze skinningiem (dziś: szkielet drugiego ruchu). Propozycja: tryb „ghost” w `DrawItem` (alfa + brak zapisu
  głębi) w me.render.universal, przydatny też dla onion skin.
* Okno Animation pokazuje klip tylko na encji zaznaczonej w świecie edycji; podgląd na wielu encjach naraz (np.
  wszystkie drzwi z tym klipem) nie jest zrobiony. Propozycja: lista encji sesji podglądu w `ClipPreview`.
* Nagrywanie pól bez ścieżki porównuje co klatkę wszystkie animowalne pola drzewa encji (koszt edytora rośnie z liczbą
  części). Przy bardzo dużych drzewach (setki części) — propozycja: porównywać tylko encje, których dotknął Inspektor
  albo gizmo (zdarzenie edycji z edytora).

* Poza zakresem tej pracy (zgodnie z założeniami), do osobnych zadań: Timeline / Sequencer (wiele encji i klipów na
  jednej osi czasu, przerywniki); kompresja klipów (ACL albo podobna: dziś próbki 30/60 Hz bez kompresji); nadpisania
  parametrów materiałów jako ścieżki klipu (pola komponentów tak, parametry `.mat` nie); pakiet IK w czasie gry
  (solvery w `IkSolvers.h` są gotowe, brakuje systemu i komponentów: look-at, stopy na podłożu, ręce na broni).
* Ścieżki pól mają w oknie Animation wybór „Liczona na” (auto / serwer / klienci / obie); pole z `SyncMode::None`
  przy „Auto” liczą tylko klienci. Wybór per pole w klipie, nie per encja: dwa klipy na tym samym polu z różnymi
  stronami mieszają się po stronie, która liczy oba.

* Warstwy Animatora i pola komponentów: warstwa nadpisująca miesza pola z wagą (pole, którego warstwy niżej nie
  animują, dostaje wartość warstwy); pola w warstwie addytywnej też są nadpisywane, nie dodawane (który typ pola
  „dodaje się” — liczba tak, kolor, asset nie — wymaga decyzji per pole). Maski dotyczą tylko kości.
* Presety masek (górna połowa, ręce, ...) szukają kości humanoida po nazwach w czasie gry (`detectHumanoid`); opis
  humanoida z `.meta` modelu (okno Retarget) jest tylko w edytorze. Propozycja: import modelu zapisuje opis
  humanoida obok szkieletu (`.skel` v2), wtedy presety działają też dla nietypowych nazw.
* Wyzwalacz (`SetTrigger`) zużywa każda warstwa osobno: dwie warstwy czekające na ten sam wyzwalacz przejdą obie.
  Tak jest prościej i przewidywalnie; gdyby gra chciała „pierwsza bierze”, potrzebna kolejność warstw przy zużyciu.
* Warstwa addytywna z drzewem blendów (nie klipem addytywnym): pozą odniesienia jest drzewo w fazie 0 z wagami z
  chwili, gdy ruch został pierwszy raz użyty. Przy zmianie parametrów drzewa odniesienie się nie zmienia.
* Najwyżej 3 warstwy ponad bazową (komponent `AnimatorLayers` ma stałe pola; replikacja per pole). Więcej warstw =
  drugi komponent albo tablica w komponencie (brak tablic w polach replikacji).

* Onion skin i trajektorie rysują szkielet (linie), nie siatkę: półprzezroczysta siatka ze skinningiem wymaga trybu
  „ghost” w rendererze (punkt wyżej). Miniatury biblioteki póz to szkielet rysowany w ImGui (zero kosztu GPU);
  renderowane miniatury — razem z trybem „ghost” (jeden `PosePreview` na siatkę miniatur).
* Piny okna Animation są stanem okna (nie klipu): znikają po zmianie klipu albo encji. IK celuje w pozycję końca
  łańcucha; obrót końca (dłoń płasko na stole) zostaje, jaki był — propozycja: tryb „pozycja + obrót” pinu.
* Lustro zakłada symetryczną pozę spoczynkową (lewa strona = odbicie prawej) i płaszczyznę YZ modelu; kości środka
  bez pary odbijają swój obrót. Pola komponentów w „Odbij klip” zostają bez zmian (nie wiadomo, które są „stronne”).

* Pola `double`: ścieżka `Float` pisze `double`, gdy pole ma 8 bajtów; mieszanie liczy w
  `float` (precyzja wystarcza dla animacji, nie dla pozycji w dużych światach — tych silnik i tak nie trzyma w double).
* Długie klipy właściwości z rzadkimi kluczami zajmują w próbkach więcej niż w segmentach (benchmark): propozycja —
  przy kompilacji wybór reprezentacji per ścieżka (segmenty, gdy kluczy < 1/8 klatek), razem z kompresją klipów.
* Ścieżka dochodząca do slotu o innym typie (dwa klipy zapisują to samo pole jako `float` i `vec3`) jest pomijana
  w tej encji; edytor powinien to wykrywać przy zapisie (etap 2).

* Skala czasu serwera (`Simulation.TimeScale ≠ 1`): czas klipu liczony z ticków nie uwzględnia skali (obie
  strony liczą tak samo, więc są zgodne, ale klip nie zwalnia razem z symulacją). Propozycja: `startTick`
  w czasie symulacji (`simulationTime`) i przesyłanie skali do klientów (już jest `serverTimeScale`).
* Fazy blend trees i stanów Animatora liczone z `dt` po obu stronach (pkt 6): przy bardzo długich stanach z
  ruchomymi wagami różnica może urosnąć do kilku klatek. Propozycja: okresowa korekta fazy z serwera
  (`phase` w `Animator`, wysyłana rzadko, `Unreliable`).

## 10. Postęp

* Etap 0: zrobiony — ten dokument, benchmark (`animation_bench`) i pomiar bazowy kości.
* Etap 1: zrobiony — `.clip` (`ClipSource.h`: krzywe, styczne, Euler z rozwijaniem, walidacja, kompilacja),
  `.anim` v3, `AnimationTarget` + `kFieldUniqueOnCopy`, `PropertyAnimation.h` (sloty, binding, mieszanie,
  `writeDirect`), przebudowany `AnimationSystem` (gęste instancje, `startTick`, eventy klipów) i
  `AnimationServerSystem`, maska pól sterowanych (`MapInstance::setDrivenFields`, `ClientHost::setTransformDriven`),
  C# (`Animation.Play(e, clip)`, `ClipLength(clip)`, `ClipEventTime`, `ClipLoops`, `AnimationTarget`, pola
  `AnimationEvent`), MCP `animation_clip`, testy (krzywe, pliki, mieszanie, adresy, kto liczy, sieć z drzwiami i
  spóźnionym graczem, eventy bez duplikatów w pętli). Pomiary: cel 1 ms osiągnięty (0,86 ms).
  Zmiany względem planu: `AnimationPlayer.startTime` (obok ticku startu) — przesunięcie bazy przy zmianie prędkości i
  pauzie; pola startu są `Transient` (zapis gry zaczyna klipy od nowa); kolejność krzywych Eulera `x pitch, y yaw,
  z roll`; pusta krzywa kanału kości = wartość 0 (pozycja, Euler) albo 1 (skala) — okno Animation zawsze wypełnia
  wszystkie krzywe kanału kluczami z pozy spoczynkowej.
* Etap 2: zrobiony — okno Animation (`AnimationWindow`): linijka (sekundy / klatki), przewijanie, zakres pętli
  podglądu, zoom (Ctrl+kółko), play / pauza / klatka ±, prędkość; lista ścieżek jako drzewo encja → komponent →
  pole i kości w kolejności szkieletu, wyszukiwarka, ukrywanie / blokada / wyciszanie, „Dodaj właściwość” (pola encji
  i jej części, osie `Vec3`, kości); dopesheet (zaznaczanie prostokątem, przesuwanie, skalowanie czasu z Alt,
  kopiuj / wklej / duplikuj, usuwanie, przyciąganie do klatek); krzywe (styczne, wagi, interpolacja, tryby stycznych,
  dopasowanie widoku, normalizacja); Record (zmiany pól z Inspektora / gizma — także pól bez ścieżki — i pozowanie
  kości stają się kluczami), K; eventy i markery (pas nad ścieżkami, edycja w panelu bocznym); pozowanie kości w
  scenie (kości jako bryły, klik wybiera, gizmo z paska narzędzi sceny); „Nowy klip” dodaje encji `AnimationPlayer`,
  „Zapisz kopię”; brakujące cele na żółto, „Przypisz cel” i „Przypisz po nazwie”; widok trybu gry tylko do odczytu
  (`AnimationSystem::playing`). Podgląd w świecie edycji (`ClipPreview`) przez nowy hak edytora
  `EditorContext::setScenePreview` (ukrywa wartości podglądu w `EditScene::save()` / `saveEntity()`: undo, zapis,
  Play, prefab z encji). MCP `animation_preview`. Samotest edytora (`--self-test undo`): dokument `.clip` (Ctrl+Z /
  Ctrl+Y) i sprawdzenie, że scena po podglądzie jest identyczna jak przed nim.
  Zmiany względem planu: zmiana pola podglądanego bez nagrywania staje się jego własną wartością (scena ją zapisze),
  bo inaczej edycja w Inspektorze byłaby gubiona przy następnym kroku undo; pozowanie kości zawsze wstawia klucze
  (kości nie mają „własnej” wartości w scenie).
* Etap 3: zrobiony — okno Animation Preview (`PreviewWindow`, `PosePreview`: własny `SceneRenderer` jak w
  podglądzie VFX): model na podłodze z siatką, orbita, prędkość, pętla, pauza / klatka, szkielet na wierzchu,
  ścieżka i prędkość korzenia (kość ruchu: najpłytsza z animowaną pozycją), porównanie dwóch ruchów obok siebie
  albo nałożone, suwaki parametrów blend tree z wagami. Inspektor: modelu (nowy hak
  `EditorPackage::drawAssetInspectorExtras`: lista klipów, gra klip pod kursorem, pauza bez kursora, dwuklik →
  okno Preview), `.clip` (podsumowanie, otwarcie w oknie Animation, podgląd na wybranym modelu) i `.blendtree`
  (podgląd z parametrami podglądu wag) — jeden współdzielony renderer. Tryb gry: okno Animation pokazuje klip / stan,
  czas i wagi (klient: `AnimationSystem::playing`; serwer: czas klipu i stan maszyny z `AnimationServerSystem`), z
  przełącznikiem „Śledź zaznaczenie”. Koszt okna Preview: patrz benchmark.
  Zmiana względem planu: tryb „nałożone” rysuje drugi ruch jako półprzezroczysty szkielet na pierwszym, nie
  półprzezroczystą siatkę — renderer nie ma przezroczystego materiału dla siatek ze skinningiem (dwie nieprzezroczyste
  siatki w jednym miejscu migotałyby). „Otwarte sprawy”.
* Etap 4: zrobiony — warstwa poprawek: `ClipSource::base` (model + klip z importu), ścieżki z trybem `additive` /
  `override`, wagą, zakresem `from`–`to` i przejściem `blend`; `compileLayered` (`ClipTools.h`) próbkuje bazę w tempie
  klipu i nakłada ścieżki; import `.clip` kompiluje warstwę ponownie, gdy `.anim` bazy jest nowszy (nowy import pliku
  zachowuje poprawki). Inspektor modelu: „Edytuj (warstwa poprawek)”, „Wyodrębnij jako klip”; okno Animation:
  ustawienia ścieżki warstwy, pozowanie kości w warstwie wstawia przesunięcia względem bazy, Narzędzia: redukcja
  kluczy z podglądem liczby kluczy i błędu, wygładzanie, naprawa pętli, przycinanie i zmiana tempa zakresu pętli,
  kontakty stóp (markery `FootL` / `FootR` i opcjonalny kosmetyczny event), „Zapisz jako nowy klip” (baza + warstwa
  wypalone i zredukowane). MCP `animation_clip`: `base`, `op: tool` (reduce, smooth, fixLoop, trim, retime, bake,
  także klip modelu → `.clip`). Testy: ponowny import bazy zachowuje poprawki, redukcja (242 → 11 kluczy, poza
  najgorzej 0,47° i 0,81 cm przy tolerancji 0,5°), pętla ciągła w wartości i prędkości, przycinanie / tempo /
  wygładzanie, kontakty stóp na proceduralnym szkielecie.
  Decyzje: kość warstwy, której baza nie rusza, warstwa ustawia bezwzględnie (pozy spoczynkowej nie ma w klipie);
  redukcja kluczy jest na krzywą (tolerancja na składową), sprawdzana co pół klatki; synchronizacja faz blend trees
  po markerach — nie zrobiona („Otwarte sprawy”).
* Etap 5: zrobiony — `IkSolvers.h` (two-bone z biegunem, FABRIK, CCD, `rotationBetween`, `boneChain`), `Retarget.h`:
  A mapa nazw (normalizacja: prefiksy `mixamorig:`, `DEF-`, `ORG-`, `Bip01`, `J_Bip_`, strona `Left`/`_l`/`.L`),
  B humanoid (22 kości, wykrywanie dla Mixamo, UE Mannequin, Rigify, VRM, CMU BVH; pozy spoczynkowe wyrównane kość po
  kości kierunkiem do następnej kości humanoida; translacja bioder skalowana długością nóg; opcjonalne IK stóp),
  C łańcuchy (obrót łańcucha rozkładany po długości przy innej liczbie kości, tryby obrotu i translacji, IK końca
  FABRIK-iem, kości poza łańcuchami po nazwach). Profil `.retarget`; opis humanoida i łańcuchy modelu w jego `.meta`
  (`"humanoid"`, `"chains"`). Okno Retarget (źródło z klipami, cel, tryb i tabele, zapis do modeli, podgląd obok
  siebie, „Retargetuj” → pliki `.clip` ze zredukowanymi kluczami). BVH: własny parser (`Bvh.h`; kanały Eulera w
  kolejności z pliku, `End Site` jako kości, centymetry → metry, klatka spoczynkowa `restFrame` w `.meta`), `.bvh`
  jako model w `AssetDatabase`, import przez pakiet me.modelimport.assimp. MCP `animation_retarget`. Testy (szkielety
  proceduralne): A-pose ↔ T-pose (ręce w tej samej pozie w świecie), biodra przy nogach 2× krótszych, IK stóp,
  two-bone / FABRIK / CCD, łańcuch macki 6 → 9 (koniec obrócony o te same 60°, z IK w miejscu końca źródła), BVH
  (jednostki, kolejność kanałów, klatka spoczynkowa, błędy). Sprawdzone w edytorze: BVH → import → retarget łańcuchem
  na mackę z Waving Tentacles → podgląd.
  Decyzje (etap 5): wynik retargetu to pliki `.clip` (nie ustawienie importu pliku źródłowego) — prostsze, edytowalne w oknie
  Animation, działa także dla folderów klipów; BVH własnym parserem zamiast assimp — pełna kontrola kolejności kanałów
  i jednostek, testowalny bez plików z sieci.
* Etap 6: zrobiony — `PoseTools.h`: pary lewo↔prawo (`mirrorMap`: z opisu humanoida, potem po nazwach
  znormalizowanych, np. palce), `mirrorPose` (obrót partnera względem jego pozy spoczynkowej, odbity w płaszczyźnie YZ,
  na pozie spoczynkowej kości — działa przy różnie zorientowanych kościach obu stron; ruch korzenia odbity), biblioteka
  póz `.poselib` (`capturePose`, `blendPose` z wagą). Okno Animation, panel „Poza”: IK przy gizmo przesuwania (2 kości:
  two-bone z biegunem w kierunku obecnego zgięcia, 3–6: FABRIK), piny (kość zostaje w miejscu świata, jej łańcuch
  dopasowuje się po każdej zmianie innej kości; pin ustępuje, gdy użytkownik rusza jego własny łańcuch), kopiuj pozę /
  kości (gałąź zaznaczonej kości), wklej / wklej odbitą, odbij pozę, odbij klip (każda klatka odbita, klucze
  zredukowane, markery i eventy `Left`/`Right`, `FootL`/`FootR` zamieniają strony), onion skin (szkielety ±N klatek),
  trajektoria kości z kluczami (kliknięcie → czas). Klucze z pozy: tylko kości, które się zmieniły albo mają już
  ścieżkę; w warstwie poprawek przesunięcia względem bazy. Każda operacja to jeden krok undo okna. Okno Pose Library
  (dokument z undo / Ctrl+S, siatka miniatur, dodaj pozę / zaznaczone kości, wstaw z wagą, odbitą, zmiana nazwy,
  zastąpienie, usunięcie; Create > Animation > Pose Library). MCP `animation_pose` (bones, mirrorPose, mirrorClip, ik,
  move, rotate z pinami, insert, capture). `ClipPreview::poseAt` (próbki klipu w innym czasie bez ruszania podglądu),
  szkielet podglądu odświeżany po ponownym imporcie modelu.
  Testy: pary i odbicie na dwóch konwencjach nazw (każdy staw w odbiciu partnera, błąd 0,00000 m; podwójne odbicie =
  poza), biblioteka (JSON w obie strony, mieszanie z wagą, kości spoza pozy nietknięte). Sprawdzone w edytorze (MCP,
  proceduralny manekin glTF z nazwami Mixamo): IK dłoni do punktu (błąd 0, długości kości zachowane), biodra w dół
  z przypiętymi stopami (stopy w miejscu, kolana zgięte do przodu), odbicie pozy i klipu (dłoń w lustrzanym punkcie),
  zapis i wstawianie póz biblioteki.
  Decyzje: IK i piny tylko w edytorze (klucze w klipie; IK w czasie gry poza zakresem — solvery wspólne); pozy
  biblioteki po nazwach kości, nie indeksach (przenoszą się między modelami).
* Etap 7: zrobiony — klipy addytywne: `.clip` z `additive` kompiluje kości jako zmianę względem pozy odniesienia
  (pierwsza klatka albo inny klip w danym czasie: `additiveReference`), flaga `kClipAdditive`; `sampleClip` pokazuje
  taki klip sam na pozie spoczynkowej, a dla warstwy daje surowe zmiany (`asDelta`); `addPose` / `poseDelta`. Okno
  Animation: przełącznik Additive (dotąd wyłączony) z wyborem odniesienia; edytuje się pozy z kluczy (podgląd bez
  zamiany na zmianę). Warstwy Animatora: `.animator` zyskuje `layers` (stare pliki bez zmian; warstwa = nazwa,
  `blend` override/additive, `weight`, opcjonalny `weightParameter`, maska `preset`/`bones`/`exclude`, własne stany,
  przejścia i stan domyślny na wspólnych parametrach). Serwer liczy maszyny wszystkich warstw (eventy gameplay
  warstw o wadze > 0, ścieżki pól), stan warstw 1..3 idzie do klientów w komponencie `AnimatorLayers` (stan,
  sekwencja, tick startu jak `Animator`; waga ustawiona przez grę). Klient: warstwa bazowa, potem każda warstwa po
  kolei — nadpisująca miesza kości maski (kości maski, których jej klip nie rusza, zostają z warstw niżej; stan bez
  ruchu, np. „Empty”, nic nie zmienia), addytywna dodaje zmianę (klip addytywny albo zmiana zwykłego klipu względem
  jego klatki 0). C#: `AnimatorLayers`, `Animation.SetLayerWeight(entity, layer | name, weight)`,
  `GetLayerWeight`, `LayerIndex`, `IsInState(entity, state, layer)`; eksport `meAnimationLayerIndex`. Okno Animator:
  zakładki warstw („+” dodaje warstwę ze stanem „Empty”), ustawienia warstwy (mieszanie, waga, parametr wagi, maska z
  presetami i listami kości), stan na żywo w trybie gry per warstwa. MCP `animation_controller` z `layers`.
  Pomiary: `animation-editing-benchmark.md`, etap 7. Testy: format z warstwami (stare pliki identyczne, limit 3
  warstw), wagi (kontroler, gra, parametr), maski presetów na proceduralnym człowieku, kompilacja i próbkowanie
  klipów addytywnych (własna klatka, inny klip, brak odniesienia = błąd), gra: chód + atak górnej połowy + oddech
  (eventy serwera i klientów, poza ręki, maska nóg, kość spoza klipu warstwy, waga 0). Sprawdzone w edytorze (MCP,
  manekin): kontroler z dwiema warstwami przez `animation_controller`, tryb gry — nogi idą, prawa ręka macha z
  warstwy, lewa zostaje z chodu, `AnimatorLayers` na serwerze i u klienta.
  Decyzje: stan warstw w osobnym komponencie (nie w `Animator`): animatory bez warstw nie płacą za nie ani pamięcią,
  ani schematem; waga gry nadpisuje wagę kontrolera (ujemna = kontrolera), parametr wagi ją mnoży.
* Etap 8: zrobiony — API edytora w C#: `MultiEngine.Editor.AnimationClips` (utwórz klip, klucze kości i pól części
  drzewa, eventy, odczyt, redukcja kluczy) i `Retargeting` (retarget modeli do `.clip`, wykrywanie humanoida); jedno
  wejście natywne `meAnimationEditorCall` w DLL edytora pakietu uruchamia na wątku głównym te same narzędzia, co MCP
  (`animation_clip`, `animation_retarget`, ...), więc logika nie jest zdublowana, a błędy przychodzą jako
  `InvalidOperationException`. Okno Animation: menu ścieżki „Liczona na” (strona ścieżki była dotąd tylko w JSON-ie);
  zaznaczenie części drzewa otwartego klipu zostawia okno przy korzeniu (pola lampy nagrywają się do klipu drzwi).
  Przykłady pakietu: **Doors and Lights** (klipy z okna Animation: zawias, lampa jako część z `AnimationTarget`,
  eventy rozgrywki, szyld liczony tylko przez klientów) i **Retargeted Mocap** (chód BVH przeniesiony na manekina,
  profil `.retarget`, kontroler z warstwą machania i oddechem, `SetLayerWeight`); manekin glTF i BVH są wygenerowane
  skryptem (bez licencji), klipy i kontroler zapisał edytor. Dokumentacja pakietu PL/EN (okno Animation, adresowanie,
  sieć, pozowanie, warstwa poprawek i narzędzia, retargeting, podglądy, warstwy, API edytora), samouczek
  „Pierwsza własna animacja: od klucza do gry” (PL/EN, kod kompilowany testem samouczków), README. Wersja pakietu
  0.5.0 (me.modelimport.assimp zależy od `^0.5.0`). Sprawdzone w edytorze (MCP): narzędzie `[EditorTool]` w projekcie
  woła `AnimationClips` i `Retargeting` (klip, ścieżki, event zastąpiony, humanoid 22 kości, `Walk.clip`, błąd jako
  wyjątek), import obu przykładów, kompilacja ich skryptów i tryb gry (eventy drzwi, fale z warstwy, zrzut ekranu).

## 11. Podsumowanie

**Zrobione** (etapy 0–8, każdy osobnym commitem): klipy `.clip` z kluczami kości i dowolnych pól komponentów
(adresowanie części drzewa przez `AnimationTarget`), kompilacja do `.anim` v3, odtwarzanie od ticku startu z
eventami serwera i klientów, pola liczone po obu stronach bez ruchu w sieci; okno Animation (arkusz kluczy, krzywe,
nagrywanie, podgląd bez zmiany sceny, widok trybu gry, pozowanie kości z IK i pinami, lustro, biblioteka póz, onion
skin, trajektorie), okno Animation Preview i podglądy w Inspektorze; warstwy poprawek i narzędzia dla klipów z plików
i motion capture; retargeting (nazwy, humanoid, łańcuchy) z BVH i oknem Retarget; klipy addytywne i warstwy
Animatora z maskami i wagami; API C# (gra: `SetLayerWeight`, `IsInState` warstw, `ClipEventTime`, ...; edytor:
`AnimationClips`, `Retargeting`), narzędzia MCP, dokumentacja, przykłady, samouczek.

**Pomiary** (`animation-editing-benchmark.md`): 10 000 encji z 4 ścieżkami pól na kliencie 0,86–0,92 ms na klatkę
(cel < ~1 ms), serwer 0,76–0,83 ms na tick; koszt kości bez zmian (1000 postaci, jeden klip: 2,18 ms przed, 2,00 ms
po); drzwi sterowane klipem 0 B/s w trakcie ruchu (zamiast ≈ 800 B/s); podgląd 0,03–0,05 ms CPU na render i 0, gdy
ukryty; warstwa nadpisująca ≈ 1 µs, addytywna ≈ 2 µs na postać z 60 kośćmi.

**Odstępstwa od planu**: retargeting działa offline do plików `.clip` (nie jako ustawienie importu); BVH ma własny
parser (nie assimp); presety masek szukają kości humanoida po nazwach w czasie gry (opis z `.meta` jest w edytorze);
stan warstw jest w osobnym komponencie `AnimatorLayers` (animatory bez warstw nic nie płacą); pliki testowe z
licencją (CC0, CMU) nie zostały pobrane — testy i przykłady używają szkieletów, modelu i ruchu wygenerowanych kodem.

**Otwarte sprawy**: punkt 9.
