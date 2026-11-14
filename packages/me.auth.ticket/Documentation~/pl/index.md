# Logowanie: konta silnika

Własne konta gry: gracze rejestrują się i logują e-mailem i hasłem w **twojej usłudze kont**, która daje klientowi gry krótkotrwałe **bilety gry**. Serwer gry sprawdza bilet samym kluczem publicznym usługi: nigdy nie widzi haseł i nie pyta usługi. Dostawca `ticket` pakietu [me.auth](../../../me.auth/Documentation~/pl/index.md).

```
 klient gry ──e-mail, hasło──► usługa kont ──► refresh token (trzymany zaszyfrowany) + bilet (JWT ES256, 5 min)
 klient gry ──bilet w handshake──► serwer gry: podpis (klucz publiczny), id gry, ważność, jedno użycie
```

Usługa kont jest szablonem w silniku: `templates/services/AccountService` (ASP.NET Core; rejestracja, potwierdzanie maila, reset hasła, logowanie, odświeżanie, wylogowanie). Skopiuj ją, hostuj obok strony i wskaż ją grze. Takie same bilety może zamiast niej wydawać dowolny twój backend.

## Przykład użycia

```csharp
// Ekran logowania (Scripts/Client)
var result = await Auth.LoginWithPasswordAsync(emailField.Text, passwordField.Text);
if (!result.Succeeded) error.Text = result.Error!.Text;   // „Nieprawidłowy e-mail lub hasło.”, „Najpierw potwierdź adres e-mail: ...”

// Serwer (Scripts/Server): player.Account.AccountId to "me:<id konta>"
var profile = await Db.LoadOrCreateAsync<Profile>(player.Account!.AccountId);
```

Przy następnym uruchomieniu gra loguje się **po cichu**: refresh token trzymany na komputerze gracza (zaszyfrowany) bierze z usługi nowy bilet. `Auth.LogoutAsync()` unieważnia go w usłudze i zapomina.

## Ustawienia

Project Settings → Auth → `providers.ticket`:

```json
"ticket": {
  "serviceUrl": "https://konta.example.com",
  "publicKey": "-----BEGIN PUBLIC KEY-----\nMFkw...\n-----END PUBLIC KEY-----",
  "issuer": "https://konta.example.com",
  "unverifiedEmail": "allow"
}
```

| Ustawienie | |
|---|---|
| `serviceUrl` | usługa kont (https; http tylko do localhost w trakcie pracy). Tam loguje się klient |
| `publicKey` | klucz publiczny usługi (PEM). `publicKeys` (lista) w trakcie wymiany kluczy; albo `jwksUrl` (`/.well-known/jwks.json` usługi) |
| `issuer` | `iss`, które muszą mieć bilety (zalecane) |
| `audience` | `aud`, które muszą mieć bilety (domyślnie id gry z Project Settings → Auth) |
| `maxAge` | sekundy: starsze bilety są odrzucane bez względu na ich ważność (domyślnie 600) |
| `unverifiedEmail` | `allow` (domyślnie: claim `email_verified` mówi grze; patrz `IPlayerAdmission`) albo `deny` |
| `idPrefix` | domyślnie `me:` |

Nowa para kluczy: `TicketProvider.GenerateKeys()` (usługa kont robi ją sama przy pierwszym starcie, patrz jej README). Klucz **prywatny** zostaje wyłącznie w usłudze.

## Bilety własnego backendu

Bilet to JWT podpisany ES256 (P-256):

| Claim | |
|---|---|
| `sub` | id konta (stałe, nigdy nieużywane ponownie) |
| `aud` | id gry |
| `iss` | twoja usługa |
| `iat`, `exp` | wydany teraz, ważny kilka minut |
| `jti` | losowe jednorazowe id |
| `name` | nazwa do wyświetlenia |
| `email`, `email_verified` | opcjonalnie |

W C#: `Jwt.Sign(claims, prywatnyKluczEcdsa, "key-1")`; gdzie indziej dowolna biblioteka JWT (Node `jose`, Python `PyJWT`, Go `golang-jwt`). Gra może sama podać taki bilet: `Auth.LoginAsync("ticket", new() { ["ticket"] = t })`.

## Bezpieczeństwo

Bilety są krótkotrwałe, dla jednej gry i jednorazowe (serwer pamięta ich `jti` do wygaśnięcia): przechwycony w sieci niewiele daje. Refresh token nigdy nie trafia do serwera gry. Logowanie w usłudze zawsze idzie przez HTTPS.
