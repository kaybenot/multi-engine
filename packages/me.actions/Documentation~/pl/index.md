# Akcje (me.actions)

Akcje czasowe do szybkiej rozgrywki w sieci: plik `.action` ma długość, ścieżki **przedziałów z tagami**, **zdarzenia**, **root motion** i **wolumeny** (trajektorię kości albo broni jako ciąg kapsuł), wypiekane z klipu animacji. Każda maszyna liczy akcję z jej czasu startu, na liczbach całkowitych (czas sieciowy w µs), więc serwer i każdy klient odpowiadają tak samo na pytanie „czy akcja była w przedziale X w chwili T”. Akcja idzie siecią jako **jedna niezawodna zmiana** komponentu [ActionState](api:ActionState) przy starcie (i przy przerwaniu), nigdy co tick.

Silnik nie wie, czym jest parowanie, blok czy unik: projekt nazywa swoje tagi (**Ustawienia projektu → Actions**, w C# `ActionTags.*`), a kod gry pyta [Actions.IsInWindow](api:Actions.IsInWindow).

## Przykład

```csharp
// Scripts/Shared: reguła wspólna dla serwera i klienta
public static class Combat
{
    public static bool Blocked(EntityId defender, long contactTime) =>
        Actions.IsInWindow(defender, ActionTags.Block, contactTime);
}

// Scripts/Server: start ataku z wejścia gracza, w chwili, w której nacisnął
public sealed class AttackSystem : ServerSystem
{
    int _attack;
    public override void OnStart() => _attack = Inputs.Channel(InputActions.Player.Attack);
    public override void OnTick(float dt)
    {
        foreach (var (player, hero) in Heroes())
            foreach (var e in Inputs.ThisTick(player))
                if (e.Channel == _attack && e.Pressed) Actions.Start(hero, World.Get<Hero>(hero).Slash, at: e.Time);
    }
}

// Scripts/Client: właściciel startuje akcję od razu (przewidywanie), z czasem wejścia
public sealed class AttackInput : ClientSystem
{
    public override void OnTick(float dt)
    {
        if (Input.Action(InputActions.Player.Attack).WasPressed && OwnHero() is { } hero)
            Actions.Start(hero, World.Get<Hero>(hero).Slash, at: NetTime.Now);
    }
}
```

Akcja wejścia `Attack` ma zaznaczone **Sieć (strumień wejść)**, więc serwer dostaje wciśnięcie z dokładnym czasem ([Inputs](api:Inputs)). Start na serwerze jest cofany do tego czasu (najwyżej o **Maksymalne cofnięcie**, domyślnie 250 ms); start przewidziany przez właściciela ma ten sam czas, więc serwer go potwierdza. Start, którego serwer nie wykonał, cofa się po czasie ok. jednego RTT.

## Plik .action

Tworzenie: **Utwórz → Action** w oknie Projekt. Dwuklik otwiera okno **Action** (Okno → Gameplay → Action):

- **oś czasu**: ścieżka na tag (wybór z tagów projektu), przedziały: dwuklik dodaje, przeciąganie przesuwa, krawędzie zmieniają długość, prawy klik usuwa; wiersz zdarzeń (czerwone: serwerowe, rozgrywka; niebieskie: kosmetyczne, tylko klienci),
- **klip**: plik modelu albo `.clip` (przeciągnij z okna Projekt) i nazwa klipu (pusta: pierwszy klip pliku); klip akcji gra się na encji z `AnimationPlayer` od chwili startu akcji (spóźniony start wchodzi we właściwej fazie). Na encji, której `Animator` gra, klip nakłada się na pozę maszyny stanów do końca akcji (`AnimationPlayer.EndTick`, przesuwany wcześniej, gdy akcję przerwano), a potem wygasa w czasie `fade` odtwarzacza; akcja zaraz po akcji (combo) przenika się między klipami; **Maska ciała** (`clip.mask`: `upperBody`, `lowerBody`, `head`, `arms`, `leftArm`, `rightArm`, `legs`) ogranicza klip nad `Animatorem` do tych kości, więc blok albo cios górną połową ciała zostawia nogi lokomocji,
- **root motion**: brak, ręczne klucze albo **wypiekane z klipu**,
- **wolumeny**: kość, promień i odcinek w przestrzeni kości; **Wypiecz z klipu** zapisuje ich położenie 60 razy na sekundę (kapsuły w przestrzeni encji na starcie akcji; odcinek jest w metrach w przestrzeni kości bez jej skali, tak jak `Attachment` stawia broń), więc serwer liczy trafienia bez póz,
- **podgląd**: zaznaczona w scenie encja z modelem pokazuje klip w chwili głowicy, z wolumenami i ścieżką root motion; Ctrl+Z cofa zmiany.

Plik jest czytelnym JSON-em (`length`, `clip`, `tracks`, `events`, `rootMotion`, `volumes`); edytor kompiluje go do `Library/Imported/<id>.action` (build gry kopiuje skompilowane akcje serwerowi i klientom). Asystent AI zmienia go narzędziem MCP `action_asset`.

## Root motion, który porusza postać (drive)

Z **drive** (`rootMotion.drive`, sekcja **Drive** okna Action) root motion akcji porusza `CharacterController` encji: doskok, unik, wybicie, odrzut. Klient właściciela przewiduje ten ruch w swoich krokach, a serwer porusza postać tak samo w tych samych krokach. Doskok jest więc od razu na ekranie właściciela, a serwer potwierdza go bez korekty.

```json
"rootMotion": {
  "source": "manual",
  "keys": [[0, 0,0,0, 0], [0.28, 0,0,-3, 0], [0.4, 0,0,-3, 0]],
  "drive": {
    "mode": "controller",
    "range": [0, 0.28],
    "horizontal": "curve",
    "vertical": "none",
    "gravity": 1,
    "control": 0,
    "jump": false,
    "direction": "param",
    "impulses": [{ "time": 0, "velocity": [0, 7, 0], "set": true }]
  }
}
```

| Pole | Znaczenie |
|---|---|
| `range` | fazy (sekundy), w których krzywa steruje; poza nimi postać chodzi i spada jak zwykle (domyślnie: cała akcja) |
| `horizontal` | `curve`: ruch krzywej w x/z zastępuje chodzenie; `none`: chodzenie zostaje (akcja z samymi impulsami) |
| `vertical` | `curve`: ruch krzywej w y zastępuje spadanie (bez grawitacji); `none`: grawitacja działa |
| `gravity` | skala grawitacji, gdy krzywa steruje (przy `vertical: none`) |
| `control` | 0..1: ile chodzenia gracza dodaje się do krzywej |
| `jump` | czy przycisk skoku działa, gdy krzywa steruje |
| `direction` | dokąd wskazuje przód krzywej (−z): `param` (yaw w `param` startu, [Actions.DirectionParam](api:Actions.DirectionParam)), `facing` (yaw postaci, gdy drive się zaczyna), `start` (obrót encji w chwili startu akcji), `world` (−z świata) |
| `impulses` | w danej fazie prędkość staje się tym wektorem (`set`) albo dostaje go dodany, w przestrzeni drive (x w prawo, y w górę, −z przód); każdy działa dokładnie raz, także gdy serwer dowiedział się o starcie z opóźnieniem. Wybicie 7 m/s w górę osiąga dokładnie v²/2g |

Taką akcję startuj na kliencie właściciela i na serwerze **w czasie tego samego wejścia** (jak w przykładzie wyżej), z tym samym `param`. Unik w stronę, w którą wskazuje gałka, niesie kierunek w parametrze:

```csharp
// klient
uint param = Actions.DirectionParam(MathF.Atan2(-move.X, -move.Z));
Inputs.Record(_dodge, BitConverter.GetBytes(param));
Actions.Start(hero, Dodge, at: NetTime.Now, param: param);
// serwer, z wejścia
Actions.Start(hero, Dodge, at: e.Time, param: e.Word(0));
```

Przy akcjach startowanych przez gracza lepsze są `param` albo `facing`: `start` czyta obrót, który każda strona miała w chwili wywołania `Start`, a ten może się różnić o klatkę. Akcja, którą serwer startuje sam (odrzut po trafieniu), dociera do właściciela po jednym RTT: jego przewidywanie jest raz korygowane i wygładzane na ekranie. Start, którego serwer odmówi (jego kod gry go nie wystartuje), kosztuje jedną korektę z powrotem. Ustawienie sieci **Ruch czeka na wejścia** (Ustawienia projektu → Sieć → Czas sieciowy i strumień wejść, domyślnie włączone) sprawia, że serwer porusza postać gracza dopiero wtedy, gdy jego kod gry widział wejścia tego gracza do czasu ruchu, więc akcja wystartowana z wejścia jest już na właściwy krok. Bez niego start, o którym serwer dowie się późno, wchodzi w następnym kroku (jedna korekta). `play_status` pokazuje korekty i sterowane kroki każdego klienta, a `net_telemetry` serwerowe `drivenSteps` i `commandsHeld`.

## Celowanie: akcja, która obraca się do celu

Akcja z **celowaniem** (`"aim"`, sekcja **Celowanie** okna akcji) obraca łańcuch kości (zwykle kręgosłup) o kąt podany przy starcie: cios w powietrzu pochyla się do wroga poniżej, pchnięcie unosi się do wyższego. Kąt idzie ze startem tak jak `param`. Każdy klient obraca pokazywaną pozę (pakiet me.animation: `AnimationAim`), a `Actions.Sweep` tak samo obraca objętości niesione przez łańcuch, więc trafienia na serwerze zgadzają się z tym, co widzą gracze.

```json
"aim": {
  "chain": ["mixamorig:Spine", "mixamorig:Spine1", "mixamorig:Spine2"],
  "weights": [0.25, 0.35, 0.4],
  "pitch": [-0.6, 0.2],
  "yaw": [0, 0],
  "range": [0.1, 0.5],
  "blend": 0.08
}
```

| Pole | Znaczenie |
|---|---|
| `chain` | do 4 kości, rodzice pierwsi; każda obraca się wokół własnego stawu, kości poniżej idą za nią |
| `weights` | udział każdej kości w obrocie (domyślnie równe) |
| `pitch`, `yaw` | granice kątów startu (radiany; pitch: w górę +, yaw: w lewo +); kąt startu jest do nich przycinany |
| `range`, `blend` | fazy, w których obraca; wchodzi od początku i wychodzi przed końcem przez `blend` sekund |

Stawy łańcucha są wypiekane z klipu razem z objętościami (po zmianie łańcucha wypiecz ponownie). Startuj akcję u właściciela i na serwerze z tym samym kątem, zapisanym razem z wejściem:

```csharp
// klient: pochylenie w dół, do klatki piersiowej wroga
var to = enemyChest - myChest;
uint aim = Actions.Aim(MathF.Atan2(to.Y, new Vector2(to.X, to.Z).Length()));
Inputs.Record(_attack, BitConverter.GetBytes(aim));
Actions.Start(hero, AirSlash, at: NetTime.Now, aim: aim);
// serwer, z wejścia (sprawdź je: akcja przycina kąt do swoich granic)
Actions.Start(hero, AirSlash, at: e.Time, aim: e.Word(0));
// serwer: kapsuły ostrza obrócone tak, jak pokazuje je każdy klient
int n = Actions.Sweep(run.Action, "blade", from, to, capsules, run.Aim);
```

## Objętości tam, gdzie encja naprawdę była

`Actions.Sweep` stawia objętość według wypieczonego root motion od startu przebiegu (`run.Origin`, `run.Yaw`). Tam encja jest tylko wtedy, gdy rusza nią klip. Akcja, której drive zostawia wysokość fizyce (impuls w górę, grawitacja), sterowanie gracza w jej trakcie albo encja, która w czasie akcji idzie, są gdzie indziej. `Actions.SweepAt` stawia każdą kapsułę tam, gdzie encja naprawdę była w jej fazie:

- **serwer**: jej historia na osi właściciela (pakiet me.netcode: co gracz z nią zrobił, członkowie grup wysokiej wierności). Komendy właściciela dla najnowszych faz mogą być jeszcze w drodze: `knownTo` mówi, dokąd je postawił. Od tego miejsca zamiata się dalej w kolejnym tiku.
- **klient**: gdzie ten klient pokazał encję (własną: pozę z predykcji, inne: interpolowane), zapisywane klatka po klatce dla encji z przebiegiem z ostatniej sekundy.
- Encję, której żadna strona nie trzyma, stawia wypieczony root motion, tak jak `Sweep`.

```csharp
// serwer, co tik: ostrze od miejsca, do którego już zamiatał, tak daleko, jak doszły komendy właściciela
Span<ActionCapsule> capsules = stackalloc ActionCapsule[64];
Span<long> phases = stackalloc long[64];
int n = Actions.SweepAt(hero, run, "blade", sweptTo - run.Start, now - run.Start, capsules, phases, out long known);
// capsules[0..n) sprawdzić z każdym celem tam, gdzie był w run.Start + phases[i]
sweptTo = run.Start + known;
```

## API

| Chcesz | Użyj |
|---|---|
| wystartować / przerwać akcję | [Actions.Start](api:Actions.Start), [Actions.Interrupt](api:Actions.Interrupt) |
| czy akcja encji była w przedziale tagu w chwili T | [Actions.IsInWindow](api:Actions.IsInWindow) |
| chwilę, w której klient pokazuje encję (swoje: teraz, cudze: z opóźnieniem) | [Actions.ViewTime](api:Actions.ViewTime) |
| przebieg akcji w chwili T (start, koniec, seed, parametr) | [Actions.RunAt](api:Actions.RunAt) |
| root motion między fazami | [Actions.RootMotion](api:Actions.RootMotion) |
| czy akcja porusza kontroler postaci; kierunek w parametrze startu | [Actions.HasDrive](api:Actions.HasDrive), [Actions.DirectionParam](api:Actions.DirectionParam), [Actions.ParamDirection](api:Actions.ParamDirection) |
| kapsuły wolumenu między fazami (do sweepów) | [Actions.Sweep](api:Actions.Sweep) |
| to samo, postawione tam, gdzie encja naprawdę była w każdej fazie | [Actions.SweepAt](api:Actions.SweepAt) |
| zdarzenia akcji | `[Handler] void OnAction(in ActionEvent e)` ([ActionEvent](api:ActionEvent)) |

Serwer emituje zdarzenia oznaczone jako serwerowe, gdy czas akcji je mija; klienci emitują wszystkie zdarzenia na osi czasu, na której pokazują encję. Okno Instances pokazuje liczbę encji z akcjami, starty, przerwania, zdarzenia i koszt na tick.
