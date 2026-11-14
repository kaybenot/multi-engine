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
