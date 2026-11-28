# Netcode

Rdzeń multiplayera silnika. **Serwer jest autorytatywny**: wykonuje logikę gry i jest właścicielem stanu; klienci wysyłają, co gracz chce zrobić, i dostają to, co widzą. Wszystko, co płynie między nimi, przechodzi przez ten pakiet:

- **Replikacja** komponentów: pola oznaczone [Sync](api:SyncAttribute) same docierają do klientów, tylko dla encji w *zasięgu widzenia* gracza (interest management), jako różnice względem tego, co klient już ma, skwantyzowane ([Quantize](api:QuantizeAttribute)) i zmieszczone w budżecie na tick.
- **Wiadomości (RPC)**: [ServerRpc](api:ServerRpcAttribute) od klienta do serwera, [ClientRpc](api:ClientRpcAttribute) od serwera do klientów, odbierane przez metody [Handler](api:HandlerAttribute).
- **Predykcja** własnej postaci gracza: klient przesuwa ją od razu, serwer potwierdza albo poprawia (z wygładzaniem).
- **Tryb Play**: edytor uruchamia serwer i kilku klientów w jednym procesie, połączonych siecią w pamięci z symulowanym opóźnieniem, jitterem i utratą pakietów (panel Play settings).

Transport jest osobno: [UDP (ENet)](package:me.net.enet) w buildach gry, sieć w pamięci w edytorze.

## Przykład użycia

Czat w trzech plikach (gotowy do zaimportowania jako przykład **Chat**, niżej). Wiadomości to częściowe rekordy; generator kodu pisze ich serializację:

```csharp
// Scripts/Shared/ChatMessages.cs
[ServerRpc] public partial record SayRequest(FixedString64 Text);           // klient -> serwer
[ClientRpc] public partial record ChatLine(Player From, FixedString64 Text); // serwer -> klienci
```

Serwer sprawdza, co przysłał klient (nigdy nie ufaj klientowi), i rozsyła to wszystkim:

```csharp
// Scripts/Server/ChatServerSystem.cs
public sealed class ChatServerSystem : ServerSystem
{
    [Handler]
    void OnSay(Player from, SayRequest msg)
    {
        string text = ((string)msg.Text).Trim();
        if (text.Length > 0) Net.Broadcast(new ChatLine(from, text));
    }
}
```

Klient wysyła po naciśnięciu klawisza i wypisuje, co przyszło:

```csharp
// Scripts/Client/ChatClientSystem.cs
public sealed class ChatClientSystem : ClientSystem
{
    public override void OnTick(float dt)
    {
        if (Input.WasPressed(Key.T)) Net.Send(new SayRequest("hello"));
    }

    [Handler] void OnChatLine(ChatLine line) => Log.Info($"<{line.From}> {line.Text}");
}
```

Stan, który wszyscy mają widzieć, to komponent, nie wiadomość:

```csharp
[Component]
public partial struct Health : IComponent
{
    [Sync(SyncMode.Reliable)] public int Current;  // dostaje go każdy klient, który widzi encję
    [Sync(SyncMode.OwnerOnly)] public int Gold;    // tylko klient właściciela
    public float RegenTimer;                       // tylko serwer
}
```

Zmieniasz go na serwerze przez `ref` ([World.Get](api:World.Get)); replikacja sama zauważy zmianę.

## Mapy i instancje

**Mapa** to jedna lub kilka scen i to, jak serwer uruchamia jej kopie. Każda mapa to plik w `Assets` projektu (`Assets/Maps/Dungeon_Crypt.map`; nazwa mapy to nazwa pliku), a **Ustawienia projektu → Mapy** wymieniają mapy projektu i mapę domyślną, na której zaczynają gracze. Działająca kopia to **instancja mapy** z własnym światem; ile ich jest, decyduje **zasada** mapy:

| Zasada | Instancje |
|---|---|
| Shared | jeden świat dla wszystkich |
| Channels | nowy kanał, gdy otwarte są pełne (maks. graczy; 100, gdy 0) |
| PerParty | jedna na drużynę |
| Personal | jedna na gracza |
| Manual | tylko te, które otworzy kod gry albo edytor |

Mapa ma też punkty startowe, informację, czy jej puste instancje zostają otwarte (stała), czy zamykają się po czasie, i czy jest streamowana (otwarty świat podzielony na komórki). Serwer gry przyjmuje `--map Nazwa` (gracze zaczynają na innej mapie) albo `--scene Assets/Scenes/X.scene` (jedna scena jako mapa). Projekty sprzed map uruchamiają swoją scenę startową jako mapę "Main", dopóki mapy nie zostaną zapisane w ustawieniach projektu.

**Otwarte światy.** Mapa z włączonym streamingiem jest dzielona na kwadratowe komórki (Ustawienia projektu → Mapy → Otwarty świat): jej encje leżą per komórka obok pliku mapy (`Assets/Maps/<mapa>.cells/`), edytor edytuje wszystkie albo region (mapa komórek w ustawieniach mapy) i zapisuje każdą komórkę z powrotem. Serwer wczytuje wszystkie komórki; klient wczytuje w tle komórki wokół kamery: bliskie z kolizjami, dalsze bez, dalekie jako wypieczony HLOD (jeden połączony, uproszczony mesh na komórkę: **Zbuduj HLOD**); horyzont pokrywa teren. F3 w kliencie gry (w edytorze Play Settings → Nakładka streamingu) pokazuje wczytane komórki, ich pamięć i czasy wczytywania.

## Czas sieciowy i strumień wejść

Do szybkich interakcji (blok, unik, parowanie oceniane tak, jak widział je gracz) silnik daje wspólną oś czasu i wejścia z dokładnym czasem (projekt: `docs/design/realtime-interactions.md`):

- [NetTime.Now](api:NetTime.Now): czas sieciowy w mikrosekundach (`long`) od startu instancji mapy. Na serwerze to czas ticku, na kliencie szacunek czasu serwera: klient synchronizuje zegar (kilka próbek na sekundę, wybierana lepsza połowa okna, zegar dogania cel płynnie i nigdy się nie cofa). [NetTime.TickToTime](api:NetTime.TickToTime) i [TimeToTick](api:NetTime.TimeToTick) przeliczają ticki.
- **Strumień wejść**: akcje wejścia z zaznaczonym polem **Sieć (strumień wejść)** w oknie Akcje wejścia trafiają na serwer jako zdarzenia z czasem odczytu urządzeń (każde wciśnięcie, puszczenie i zmiana wartości), powtarzane w każdym pakiecie, dopóki serwer ich nie potwierdzi. Precyzja nie zależy od tickrate serwera.
- Na serwerze [Inputs.ThisTick](api:Inputs.ThisTick) daje wejścia gracza, które dotarły w tym ticku, [Inputs.Range](api:Inputs.Range) wejścia z przedziału czasu, a [Inputs.Watermark](api:Inputs.Watermark) czas, do którego serwer ma komplet wejść gracza. Kanał akcji: [Inputs.Channel](api:Inputs.Channel) (raz, w `OnStart`).

```csharp
public sealed class BlockSystem : ServerSystem
{
    readonly List<Player> _players = new();
    int _block;
    public override void OnStart() => _block = Inputs.Channel(InputActions.Player.Block);
    public override void OnPlayerConnected(Player player) => _players.Add(player);
    public override void OnPlayerDisconnected(Player player) => _players.Remove(player);
    public override void OnTick(float dt)
    {
        foreach (var player in _players)
            foreach (var e in Inputs.ThisTick(player))
                if (e.Channel == _block && e.Pressed) Log.Info($"{player} blocked at {e.Time} (now {NetTime.Now})");
    }
}
```

Serwer przycina czas wejść do wiarygodnego zakresu (wejście z przyszłości albo przetrzymane dłużej niż zmierzone opóźnienie gracza plus zapas jest przesuwane i oznaczone [Clamped](api:InputEvent.Clamped)); zdarzenia, których klient nie zdążył powtórzyć, są dziurą ([AfterGap](api:InputEvent.AfterGap), licznik w [Inputs.Lag](api:Inputs.Lag)). Gra bez akcji sieciowych i bez pakietów, które tego potrzebują, nie wysyła nic dodatkowego; **Ustawienia projektu → Network → Czas sieciowy i strumień wejść** włącza je od startu i ustawia limity.

**Predykcja własnych komponentów.** Komponent oznaczony [Predicted](api:PredictedAttribute) na encji gracza liczą obie strony tym samym kodem: metody [PredictedStep](api:PredictedStepAttribute) (`static void Step(in PredictStep step)` w Scripts/Shared) w stałych krokach 60 Hz z wejść gracza z tego kroku. Klient gracza liczy krok od razu (wciśnięcie działa w tej samej klatce), serwer liczy ten sam krok, gdy ma komplet wejść, i odsyła stan; różnica to korekta: stan serwera, ponowne przeliczenie kolejnych kroków, skok pozycji wygładzony. Zdarzenia z kroku ([PredictStep.Emit](api:PredictStep.Emit)) idą raz; zdarzenie, którego serwer nie potwierdził, jest odrzucone ([PredictionRejected](api:PredictionRejected)), a efekt podpięty przez [Presentation.Predicted](api:Presentation.Predicted) (dźwięk, cząsteczki, animacja reakcji) się cofa.

```csharp
[Component, Predicted] public partial struct Stamina { [Sync] public float Value; }

public static class StaminaRules
{
    [PredictedStep]
    static void Step(in PredictStep step)
    {
        ref var stamina = ref step.World.Get<Stamina>(step.Entity);
        stamina.Value = MathF.Min(100, stamina.Value + 5 * step.Dt);
    }
}
```

**Ruch sterowany akcjami.** Postać gracza porusza się komendami ruchu 60 razy na sekundę; każda obejmuje okno czasu sieciowego (od czasu poprzedniej komendy do własnego). Przed krokiem przewidywanie klienta i serwer zadają to samo pytanie: co steruje postacią w tym oknie? Z [Actions](package:me.actions) odpowiedzią jest root motion akcji z drive (doskok, wybicie, odrzut), więc właściciel widzi go od razu, a serwer porusza postać tak samo. Potwierdzenie komendy przez serwer niesie to, co tam ustalił (w który przebieg akcji wszedł i w jakim kierunku), więc akcja, o której serwer dowiedział się późno, kosztuje najwyżej jedną korektę, a jej impulsy działają dokładnie raz. **Ustawienia projektu → Sieć → Czas sieciowy i strumień wejść → Ruch czeka na wejścia** (domyślnie włączone): serwer porusza postać gracza komendą dopiero wtedy, gdy jego kod gry widział wejścia tego gracza do czasu komendy (najwyżej przez maksymalny wiek wejścia gracza; komendy czekają wtedy tick, liczony w telemetrii jako `commandsHeld`), więc akcja wystartowana z wejścia jest już na właściwy krok i nic nie jest korygowane.

**Grupy wysokiej wierności i historia.** Encja z komponentem [NetFidelity](api:NetFidelity) (gracze, przeciwnicy, pociski symulowane na serwerze) wchodzi w grupę z encjami w zasięgu `Reach`: serwer nagrywa ich stany do historii ([History.TryGetState](api:History.TryGetState), [History.Sweep](api:History.Sweep), [History.Overlap](api:History.Overlap) — kształt z [HistoryShape](api:HistoryShape)) i każdy klient pokazuje wszystkich członków grupy z **jednym** opóźnieniem: małym, gdy gracz może za chwilę wejść w interakcję (`Engaged`), większym, gdy tylko patrzy (`Observing`; wyniki przychodzą wtedy przed kontaktem). Serwer zna opóźnienie, z którym gracz widział grupę ([NetView.JudgeTime](api:NetView.JudgeTime)), więc może ocenić, co gracz widział w chwili decyzji. Gra bez `NetFidelity` nie ma grup, historii ani dodatkowych wiadomości.

**Zatrzymanie elastyczne.** [Presentation.HitStop](api:Presentation.HitStop) zatrzymuje encje na ekranie klienta na co najmniej `minMs`, najwyżej `maxMs` (z numerem interakcji: do jej wyniku), potem doganiają, grając szybciej. Wypełnia czekanie na wynik u źródła i u widzów.

```csharp
public sealed class Impacts : ClientSystem
{
    public void Show(EntityId attacker, EntityId target) => Presentation.HitStop(new[] { attacker, target }, 60, 150);
}
```

**Bezpieczeństwo i telemetria.** Serwer nie ufa czasom klienta: przycina je do zakresu wynikającego ze zmierzonego opóźnienia, zgłoszone opóźnienie widoku grupy obcina do tego, na co pozwala opóźnienie gracza, a zegar klienta, który chodzi szybciej niż serwer, wykrywa (dwa okna po 3 s z rzędu szybciej o ponad 3 %). Limit zdarzeń na kanał: **Ustawienia projektu → Network → Zdarzenia wejścia na sekundę** albo [Inputs.SetRate](api:Inputs.SetRate) dla jednego kanału. Własne reguły gry: statyczna metoda z [InputValidator](api:InputValidatorAttribute) dostaje każde wejście, zanim zobaczy je kod gry; `false` odrzuca je (nie ma go w `Inputs.ThisTick`, `Inputs.Range` ani w tym, co nacisnął sędzia interakcji). Co serwer zmierzył: [NetTelemetry.Of](api:NetTelemetry.Of) (ping, utrata, opóźnienie wejść, przycięte, ponad limit, odrzucone, obcięte opóźnienia, tempo zegara, sędziowane interakcje) i [NetTelemetry.ExportJson](api:NetTelemetry.ExportJson) (wszyscy gracze i agregaty instancji). Silnik tylko mierzy: co zrobić z podejrzanym, decyduje gra.

```csharp
public static class AimRules
{
    // kierunek celowania musi być wektorem jednostkowym
    [InputValidator("Player/Aim")]
    static bool Aim(Player player, in InputEvent e) => MathF.Abs(e.X * e.X + e.Y * e.Y - 1f) < 0.01f;
}

public sealed class Watchdog : ServerSystem
{
    public override void OnPlayerDisconnected(Player player)
    {
        var t = NetTelemetry.Of(player);
        if (t.FastClock || t.Rejected > 0) Log.Warn($"{player}: zegar {t.ClockRate:F2}x, odrzucone {t.Rejected}");
    }
}
```

W trybie Play okno **Ustawienia gry → Symulowana sieć** ma presety (LAN, dobra, średnia, słaba, zła) oraz opóźnienie, jitter, utratę, duplikaty i przestawianie kolejności, wspólne albo **per klient** (np. 1v1v1 z trzema różnymi pingami).

## Ustawienia

Ustawienia projektu → **Network**: port UDP, częstotliwość ticków (domyślnie 20 Hz), zasięg widzenia, maksymalna liczba graczy, budżet snapshotu (bajty na klienta na tick), opóźnienie interpolacji klientów i uśpione komórki (rozmiar komórki, jak długo komórka nie śpi po wyjściu ostatniego gracza, co który tick działają dalekie komórki). Ustawienia projektu → **Prediction**: kiedy i jak płynnie klient poprawia przewidzianą postać.

| Chcesz | Użyj |
|---|---|
| wysłać do jednego gracza / wszystkich blisko encji / wszystkich | [ServerNet.Send](api:ServerNet.Send), [SendNearby](api:ServerNet.SendNearby), [Broadcast](api:ServerNet.Broadcast) |
| z której encji patrzy gracz (środek zasięgu widzenia) | [ServerNet.SetViewer](api:ServerNet.SetViewer) |
| encję wysyłaną wszystkim bez względu na odległość | komponent [AlwaysRelevant](api:AlwaysRelevant) |
| inny zasięg widzenia dla jednej encji (punkt orientacyjny widoczny z daleka, kamyk tylko z bliska) | komponent [Relevance](api:Relevance): jego promień zamiast zasięgu widzenia (tylko serwer; zmiana działa od następnego ticka) |
| pomijać pracę tam, gdzie nie ma graczy (uśpione komórki) | [Simulation.ShouldTick](api:Simulation.ShouldTick) / [Simulation.Lod](api:Simulation.Lod); nadrabianie w handlerze zdarzenia [CellWoke](api:CellWoke). Postacie NPC w uśpionych komórkach same stoją w miejscu |
| encję sceny tylko na serwerze (spawner, punkt startu) | komponent `ServerOnly` (Encja → Znacznik serwera) |
| encję sceny tylko u klientów, każdy z własną kopią (kamera, dekoracje, efekty) | komponent `ClientOnly` (Encja → Kamera dodaje go sama): serwer jej nie tworzy, klient tworzy ją z lokalnym id przed startem kodu gry |
| geometrię poziomu, która się nie rusza i nie ma danych gry (teren, skały, budynki, drzewa) | komponent [Static](api:Static) (Inspector → **Oznacz jako Static**, Hierarchy → **Zaznacz kandydatów na Static**; nowe tereny mają go od razu): nigdy nie jest replikowany, więc nie kosztuje pasma. Serwer i każdy klient wczytują go ze sceny sami; serwer trzyma tylko to, z czym symuluje (kolizje, teren, woda), klienci wszystko, z lokalnymi id |
| ruch postaci gracza z predykcją | [ClientNet.SetMoveIntent](api:ClientNet.SetMoveIntent) + CharacterController ([Fizyka](package:me.physics)) |
| płynną pozycję cudzej encji między snapshotami | [ClientNet.TryGetInterpolated](api:ClientNet.TryGetInterpolated) |

## W C++: podpięcie pod światy serwera i klienta

Pakiet natywny dowiaduje się o każdej instancji mapy (świecie serwera) i każdym świecie klienta w swoim procesie, gdy dziedziczy także po `me::NetcodeHooks` (`onServerCreated` dotyczy całego procesu serwera) - tak [Fizyka](package:me.physics) daje każdemu światu symulację:

```cpp
#include "me/netcode/NetcodeHooks.h"
#include "me/packages/Package.h"
#include "me/replication/MapInstance.h"

class StatsPackage final : public me::Package, public me::NetcodeHooks {
    // serwer uruchamia dowolnie wiele instancji map (kanały, lochy): każda ma własny World
    void onInstanceCreated(me::MapInstance& instance) override { me::logInfo("{} działa", instance.name()); }
    void onClientCreated(me::ClientHost& client) override { /* podepnij coś do klienta */ }
};
```

Pakiet wpisuje `"me.netcode"` w `dependencies`, więc ładuje się po nim, a hooki są wołane w kolejności zależności.

To, co steruje krokiem ruchu postaci, pochodzi od jednego dostawcy na świat (`me/netcode/MoveDrive.h`): `MapInstance::setMoveDriveProvider` i `ClientHost::setMoveDriveProvider` przyjmują funkcję, która dostaje okno kroku (`MoveDriveQuery`: encja, `[from, to)`, stan przed krokiem, a na kliencie to, co potwierdził serwer) i małe `DriveMemo` przekazywane z kroku na krok, a wypełnia `MoveDrive` kroku ([Fizyka](package:me.physics)). Musi liczyć to samo po obu stronach z tego, co obie mają (me.actions: oś czasu akcji). Kroki graczy są pytane na komendę, kroki NPC na tick.
