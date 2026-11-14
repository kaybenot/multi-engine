# Logowanie: OpenID Connect / JWT

Konta usługi, której już używasz: **Supabase, Firebase, Auth0, Keycloak, Amazon Cognito, Epic Online Services (Connect), Google, Apple** albo każdej innej, która podpisuje swoje tokeny (JWT) opublikowanymi kluczami. Dostawca `oidc` pakietu [me.auth](../../../me.auth/Documentation~/pl/index.md).

Klient dostaje token od usługi; serwer gry sprawdza go kluczami usługi: podpis, wystawcę, odbiorcę, ważność. Klucze pochodzą od usługi (discovery OpenID Connect, JWKS) i są trzymane w pamięci; gdy usługa je wymieni, token z nieznanym kluczem sprawia, że serwer pobiera je ponownie.

## Przykład użycia

```csharp
// Supabase albo Firebase: e-mail i hasło, bez przeglądarki
await Auth.LoginAsync("oidc", new() { ["email"] = email, ["password"] = password });

// Auth0, Keycloak, Google, ...: systemowa przeglądarka (authorization code + PKCE)
await Auth.LoginAsync("oidc");

// Token, który gra dostała z SDK usługi (Firebase, EOS, ...)
await Auth.LoginWithTokenAsync("oidc", idToken);

// Serwer: player.Account.AccountId to np. "supabase:<id użytkownika>", "firebase:<uid>", "oidc:https://issuer|sub"
```

Refresh token usługi jest trzymany zaszyfrowany, więc następne uruchomienie loguje się po cichu.

## Ustawienia

Project Settings → Auth → `providers.oidc`, z **presetem**:

| Preset | Czego potrzebuje | Id konta |
|---|---|---|
| `supabase` | `project` (ref z https://&lt;ref&gt;.supabase.co), `apiKey` (klucz anon) | `supabase:<id użytkownika>` |
| `firebase` | `project`, `apiKey` (web API key) | `firebase:<uid>` |
| `auth0` | `domain`, `clientId`, `audience` | `auth0:<sub>` |
| `keycloak` | `host`, `realm`, `clientId`, `audience` | `keycloak:<sub>` |
| `cognito` | `region`, `userPool`, `clientId` | `cognito:<sub>` |
| `eos` | `clientId` | `eos:<product user id>` |
| `google` | `clientId` | `google:<sub>` |
| `apple` | `clientId` | `apple:<sub>` |

```json
"oidc": { "preset": "supabase", "project": "abcdefgh", "apiKey": "eyJ..." }
```

Ustawienia projektu nadpisują wszystko z presetu. Presety to punkt startowy: przy konfiguracji sprawdź je z dokumentacją usługi.

Bez presetu:

| Ustawienie | |
|---|---|
| `issuer` (albo `issuers`) | usługa; jej dokument discovery jest pod issuer/.well-known/openid-configuration |
| `jwksUri` | klucze, gdy usługa nie ma discovery |
| `audience` (albo `audiences`) | dla kogo muszą być tokeny (client id, API) — wymagane |
| `audienceClaim` | `aud` (access tokeny Cognito: `client_id`) |
| `algorithms` | dozwolone podpisy (domyślnie RS/PS/ES 256–512; nigdy `none`) |
| `jwtSecret` | **tylko serwer**: usługi podpisujące wspólnym sekretem (HS256, np. starsze projekty Supabase) |
| `idClaim`, `idPrefix` | id użytkownika (domyślnie `sub`) i jego prefiks (domyślnie `oidc:<issuer>|`) |
| `nameClaims` | gdzie jest nazwa do wyświetlenia, po kolei (ścieżki: `user_metadata.name`) |
| `copyClaims` | claims zachowane w `Account.Claims` (domyślnie `email`, `email_verified`) |
| `requireVerifiedEmail` | odrzucaj konta z niepotwierdzonym mailem |
| `clockSkew` | tolerowana różnica zegarów w sekundach (domyślnie 60) |
| `clientId`, `scopes`, `redirectPort` | logowanie w przeglądarce (przekierowanie na http://127.0.0.1:&lt;port&gt;/callback; zarejestruj je w usłudze) |
| `flow` | `device`: gracz wpisuje kod na stronie (konsole, TV); `Auth.Prompt` ma kod i adres |
| `tokenType` | `id_token` (domyślnie) albo `access_token` |

## Uwagi do usług

- **Supabase**: projekty z asymetrycznymi kluczami JWT działają z presetem bez zmian. Starsze podpisują sekretem JWT: wpisz go w `jwtSecret` jako `${SUPABASE_JWT_SECRET}` (nigdy nie trafia do klientów).
- **Firebase**: klient loguje się e-mailem i hasłem albo podaje ID token z SDK Firebase (`LoginWithTokenAsync`).
- **EOS**: podaj ID token interfejsu Connect (`EOS_Connect_CopyIdToken`). Preset nie sprawdza wystawcy; ustaw `issuer` na to, co niosą twoje tokeny, żeby sprawdzał też jego.
- **Discord, PlayFab, usługi z nieprzezroczystymi tokenami**: użyj [me.auth.webhook](../../../me.auth.webhook/Documentation~/pl/index.md).
