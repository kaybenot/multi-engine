# Transport UDP (ENet)

Jak serwer gry i jego klienci rozmawiają przez internet: UDP z [ENet](http://enet.bespin.org/), który daje każdemu połączeniu kanał niezawodny i uporządkowany (wiadomości, rzadkie zmiany komponentów) oraz zawodny (pozycje co tick, gdzie spóźniony pakiet i tak jest bezwartościowy). [Netcode](package:me.netcode) decyduje, *co* wysłać; ten pakiet tylko przenosi bajty.

Używają go buildy gry - tryb Play w edytorze łączy serwer i klientów w pamięci, z symulowanym opóźnieniem i utratą pakietów. Kod gry nigdy nie widzi transportu: te same skrypty działają w obu przypadkach.

## Przykład użycia

Zbuduj grę (Plik → Ustawienia buildu..., Ctrl+Shift+B), uruchom serwer dedykowany i podłącz do niego klientów:

```text
MyGameServer.exe --port 7777
MyGame.exe --connect 127.0.0.1:7777
MyGame.exe --connect 127.0.0.1:7777 --user-data Saved/Player2   (drugi klient na tym samym komputerze)
```

| Opcja | Gdzie | Znaczenie |
|---|---|---|
| `--port 7777` | serwer | port UDP (domyślnie: Ustawienia projektu → Network → UDP port) |
| `--bind 127.0.0.1` | serwer | nasłuchuj tylko na tym adresie (domyślnie: wszystkie) |
| `--connect host[:port]` | klient | serwer; klient sam łączy się ponownie, jeśli serwer jeszcze nie działa |

Otwórz port UDP w zaporze komputera z serwerem. Serwer na Linuksa budujesz w tym samym oknie (platforma Linux, przez WSL; na serwerze musi być zainstalowany .NET 8).

## W C++: inny transport

Transport to interfejs `me::ITransport` (`me/net/Transport.h`, pakiet me.netcode): `send` kanałem (niezawodnym albo zawodnym), `poll` zdarzeń (połączenie, dane, rozłączenie), `disconnect`. Pakiet może go zaimplementować (WebSockety, Steam networking, relay) i zastąpić ENet bez zmian w reszcie netcode; sieć w pamięci `LoopbackNetwork` (`me/net/LoopbackTransport.h`) to najmniejszy przykład.
