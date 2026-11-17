# Obsługiwany sprzęt i poziomy grafiki

Klient gry rysuje przez jedno z dwóch API grafiki i na jednym z dwóch poziomów renderera. Wybiera je sam przy starcie, a gra i jej skrypty wyglądają i działają tak samo; różnią się tylko najdroższe efekty.

| | Poziom **Full** | Poziom **Compat** |
|---|---|---|
| Vulkan | Vulkan 1.3, albo 1.2 z `VK_KHR_dynamic_rendering`, `VK_KHR_synchronization2` i buffer device address | Vulkan 1.1 lub nowszy |
| WebGPU (pakiet [Grafika (WebGPU)](package:me.graphics.webgpu)) | — | Direct3D 12, Direct3D 11 (poziom funkcji 11) albo Vulkan, przez Dawn |

## Wymagania gry

- **Bez pakietu WebGPU**: karta grafiki ze sterownikiem Vulkana 1.1 lub nowszego. Współczesne karty z aktualnym sterownikiem mają poziom Full.
- **Z pakietem WebGPU** (Package Manager → Grafika (WebGPU)): dodatkowo każdy komputer z Windows i kartą z Direct3D 12 albo Direct3D 11 (poziom funkcji 11), także bez sterownika Vulkana, na poziomie Compat. Build gry jest wtedy większy o ok. 11 MB (`webgpu_dawn.dll`).
- Edytor wymaga Vulkana (dowolny poziom).

## Jak klient wybiera

1. Vulkan: poziom Full, gdy karta ma wszystko, czego Full potrzebuje, inaczej Compat.
2. Gdy Vulkan nie działa (brak sterownika, zbyt stara karta) i gra ma pakiet WebGPU: WebGPU przez Direct3D 12, potem Direct3D 11, potem Vulkan przez Dawn. Tylko z kartą grafiki; rysowanie procesorem (WARP) trzeba wymusić.
3. Gdy nic nie działa: jeden komunikat z powodem dla każdego API i wymaganiami gry.

Co wybrano i dlaczego, mówi `client.log` (linie `graphics: ...`) i nakładka **F3** w kliencie: API, karta, poziom, powód poziomu, powód API. W C#: `Graphics.Backend`, `Graphics.Tier`, `Graphics.TierReason`, `Graphics.BackendReason`, `Graphics.Adapter`.

## Jak zmienić wybór

Kolejno, ostatnie wygrywa:

| Gdzie | Co |
|---|---|
| Ustawienia projektu → Rendering → **Graphics API** | API, które klienci gry próbują najpierw (Auto, najpierw Vulkan, najpierw WebGPU) |
| Ustawienia projektu → Rendering → **Full tier** | wyłączony: Compat na każdym komputerze (do testów, jak gra wygląda na starszych kartach) |
| Ustawienia gry w samej grze | wybór gracza, zapisany w jego Prefs: `GraphicsSettings.SetApi(Prefs, GraphicsApi.WebGPU)`, potem `Session.Restart()`. Opcję WebGPU pokazuj tylko, gdy `GraphicsSettings.IsApiAvailable(GraphicsApi.WebGPU)` |
| Wiersz poleceń | `--rhi=vulkan`, `--rhi=webgpu`, `--rhi=webgpu-d3d11`, `--rhi=webgpu-vulkan`, `--rhi=webgpu-warp`, `--tier=compat`, `--tier=full` |

Ustawienia projektu i gracza są preferencją: gdy wybrane API nie działa na komputerze, gra użyje drugiego. API z `--rhi` działa albo gra kończy się komunikatem (do testów).

## Co działa na którym poziomie

| | Full | Compat |
|---|---|---|
| Oświetlenie (clustered forward), cienie PCF / PCSS | pełne | pełne, najwyżej 2 kaskady cieni słońca |
| Chmury wolumetryczne | jak w ustawieniach jakości | jakość niska (≤ 1) |
| Mgła wolumetryczna | jak w ustawieniach jakości | grubsza siatka (kafelki ≥ 16 px, ≤ 32 warstwy) |
| GTAO (okluzja otoczenia), SSR (odbicia w przestrzeni ekranu) | jak w wolumenie | wyłączone |
| Woda | jak w ustawieniach jakości | jakość niska (≤ 1) |
| Materiały i Shader Graph, VFX Graph, teren, TAA, MSAA, post-processing, głębia ostrości, rozmycie ruchu, UI, renderer features | pełne | pełne |

Renderer stosuje te limity sam; `SceneRenderer::quality()` zwraca to, co naprawdę rysuje. Gra może na Compat ukryć opcje, których tam nie ma (`Graphics.Tier == GraphicsTier.Compat`).

## Jak testować bez innego sprzętu

| Chcesz sprawdzić | Zrób |
|---|---|
| jak gra wygląda na Compat, w edytorze | Preferencje → Grafika → **Podgląd poziomu Compat** (po ponownym uruchomieniu edytora) |
| klienta na Compat | `--tier=compat`, albo Ustawienia projektu → Rendering → Full tier wyłączony |
| starszą kartę z Vulkanem | zmienna `ME_VULKAN_MAX_API=1.1` (karta widziana jako Vulkan 1.1: render passy i klasyczne bariery); prawdziwe ograniczenia starych kart symuluje warstwa Khronos Profiles z Vulkan SDK, np. profil `VP_LUNARG_desktop_baseline_2022` |
| klienta na WebGPU | `--rhi=webgpu` (Direct3D 12) albo `--rhi=webgpu-d3d11`; `--rhi=webgpu-warp` rysuje procesorem, bez karty |
| komputer bez Vulkana | zmienna `SDL_VULKAN_LIBRARY=brak.dll` (SDL nie znajduje Vulkana): klient przechodzi na WebGPU, jeśli gra ma pakiet |
| kilku klientów na różnych API naraz | Build Settings → **Grafika klientów**: każdy klient Build And Run z własnym API i poziomem, wszyscy na tym samym serwerze |

## Przeglądarka i urządzenia mobilne

Jeszcze nie. Renderer C++ działa już w przeglądarce z WebGPU (próba w `packages/me.graphics.webgpu/web`, `build.bat web`), ale gra potrzebuje jeszcze C# w WebAssembly, sieci przez WebTransport albo WebSocket i ładowania assetów przez HTTP. Szczegóły i szacunek zakresu, też dla Androida i iOS: `docs/design/rhi.md`, rozdział „Platformy”.
