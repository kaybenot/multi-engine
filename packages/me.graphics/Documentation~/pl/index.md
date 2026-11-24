# Grafika (RHI, Vulkan)

Warstwa GPU, na której stoją pipeline'y renderowania. Zawiera:

- **RHI** (`me/rhi/Rhi.h`, `me/rhi/CommandList.h`): interfejs renderera do GPU, niezależny od API graficznego. `rhi::Device` tworzy bufory, tekstury, samplery, pipeline'y i zestawy zasobów; `rhi::CommandList` nagrywa to, co robi klatka. Semantyka jest Vulkanowa (jawne bariery, pipeline'y tworzone z góry, zestawy zasobów z dynamicznymi offsetami, jawne load / store celów renderowania), więc backend Vulkana mapuje każde wywołanie 1:1. Lista poleceń to nie zbiór wywołań wirtualnych: zapisuje zwykłe polecenia do pamięci używanej ponownie z klatki na klatkę, a backend tłumaczy całą listę jednym wywołaniem, więc nagranie draw nie kosztuje wywołania wirtualnego ani rozgałęzienia na backend. Projekt, poziomy (Full / Compat) i backend WebGPU są w `docs/design/rhi.md`; wymagania sprzętowe, wybór API i testowanie poziomów opisuje podręcznik: [Obsługiwany sprzęt i poziomy grafiki](../../manual/graphics-hardware.html).
- **Backend Vulkana** (`me/render/VulkanContext.h`): urządzenie Vulkan, swapchain i klatki w locie; implementacja `rhi::Device`. Vulkan jest ładowany w trakcie działania (volk), więc budowanie nie wymaga Vulkan SDK, a uruchomienie - tylko sterownika. Poziom Full wymaga Vulkana 1.3 albo Vulkana 1.2 z rozszerzeniami `VK_KHR_dynamic_rendering` i `VK_KHR_synchronization2` oraz buffer device address (VFX); starsze karty (Vulkan 1.1+) dostają poziom Compat (niżej). Na urządzeniu 1.2 te same funkcje przychodzą z rozszerzeń pod nazwami KHR (`aliasVulkanFunctions()` podstawia je pod nazwy z rdzenia). Gdy żadna karta się nie nadaje, komunikat (i log) wymienia dla każdej karty, czego jej brakuje. Ścieżkę 1.2 na nowszym sterowniku sprawdzisz zmienną środowiskową `ME_VULKAN_MAX_API=1.2`.
- **RenderGraph** (`me/render/RenderGraph.h`): klatka opisana jako przebiegi (passy) oraz tekstury i bufory, których używają. Graf odrzuca passy, których wyników nikt nie czyta, przydziela tymczasowe tekstury z puli (dwie tekstury, których czasy życia się nie nakładają, dzielą pamięć), wstawia wszystkie bariery i zmiany layoutów, zaczyna i kończy renderowanie dla passów rastrowych i mierzy czas każdego passa na GPU.
- **AppWindow** (`me/render/AppWindow.h`): okno, klawiatura, mysz i gamepad (SDL3) oraz interfejs Dear ImGui, wspólne dla edytora i klienta gry. API grafiki stoi za interfejsem `WindowBackend` (`me/render/WindowBackend.h`: urządzenie, swapchain, renderer ImGui): Vulkan jest wbudowany, WebGPU dodaje pakiet [Grafika (WebGPU)](package:me.graphics.webgpu). `uiAddTexture()` / `uiRemoveTexture()` zamieniają widok tekstury na teksturę ImGui.

Kod gry (C#) nie używa tego pakietu bezpośrednio: zmienia [komponenty](package:me.rendering), a [renderer features](package:me.render.universal) opisują passy w C#. Ta strona jest dla kodu C++ - pakietów natywnych i pipeline'ów.

## Przykład użycia: pass w render graphie

Pass deklaruje w funkcji setup, co czyta i co zapisuje, i zwraca funkcję, która nagrywa komendy. Nic więcej nie trzeba: żadnych barier, przydzielania obrazów ani obiektów render pass.

```cpp
#include "me/render/RenderGraph.h"
using namespace me;
using namespace me::render;

// kopia obrazu kamery, czytana potem przez inny pass
void addCameraCopy(RenderGraph& graph, RGTexture cameraColor) {
    graph.addPass("Camera Copy", RGPassType::Transfer, [&](RGBuilder& b) {
        const RGTextureDesc desc = b.desc(cameraColor);
        RGTexture copy = b.create("Camera Copy", desc);
        b.read(cameraColor, RGUsage::TransferSrc);
        b.write(copy, RGUsage::TransferDst);
        graph.setTexture("CameraCopy", copy);   // tablica: kolejne passy znajdą ją po nazwie
        return [=](RGContext& ctx) {
            rhi::TextureCopy region;
            region.src.width = region.dst.width = desc.width;
            region.src.height = region.dst.height = desc.height;
            ctx.cmd.copyTexture(ctx.image(cameraColor), rhi::Layout::TransferSrc, ctx.image(copy), rhi::Layout::TransferDst,
                                std::span<const rhi::TextureCopy>(&region, 1));
        };
    });
}
```

Jeśli żaden późniejszy pass nie czyta `CameraCopy`, graf pomija ten pass i w ogóle nie tworzy tekstury. W [renderer feature](package:me.render.universal) graf to `ctx.graph()`, a obraz kamery to `ctx.cameraColor()`.

| Typ passa | Graf robi |
|---|---|
| `Raster` | zaczyna renderowanie do celów z `setColor` / `setDepth` (load: Load, Clear albo DontCare), ustawia viewport i scissor, kończy renderowanie po passie |
| `Compute` | bariery dla storage images i buforów; pass robi dispatch |
| `Transfer` | bariery dla kopii |
| `Custom` | tylko bariery; resztę pass nagrywa sam (np. kilka render passów do warstw tablicy) |

Frame Debugger (Okno → Analysis → Frame Debugger) pokazuje graf ostatniej klatki: passy po kolei, odrzucone, tekstury każdego passa i jego czas na GPU.

## Poziomy: Full i Compat

Urządzenie ma jeden z dwóch poziomów (`device.caps().tier`), wybrany przy starcie:

| | Full | Compat |
|---|---|---|
| Urządzenie | Vulkan 1.3 albo 1.2 z `VK_KHR_dynamic_rendering`, `VK_KHR_synchronization2` i buffer device address | Vulkan 1.1+ |
| Renderowanie do celów | dynamic rendering | dynamic rendering, gdy urządzenie go ma; inaczej `VkRenderPass` + `VkFramebuffer`, które backend robi sam z opisu passa i trzyma w pamięci podręcznej |
| Bariery | synchronization2 | synchronization2, gdy jest; inaczej klasyczne `vkCmdPipelineBarrier` |
| Shadery | `<plik>.<wejście>.spv` | `<plik>.<wejście>.compat.spv` (SPIR-V 1.3, `ME_TIER_COMPAT=1`) |
| Buffer device address | tak | nie (`caps().bufferDeviceAddress == false`; użycie `DeviceAddress` jest pomijane) |

Kod nad RHI nie widzi różnicy w poleceniach: ta sama lista poleceń działa na obu poziomach. Poziom zmienia to, co renderer rysuje (limity drogich efektów: [Universal Render Pipeline](package:me.render.universal)), i to, który plik shadera ładuje: `rhi::shaderFileSuffix(device.caps())` zwraca `".spv"` albo `".compat.spv"`.

Wybór: `ContextSettings::tier` (`TierChoice::Auto` / `Full` / `Compat`), z wiersza poleceń klienta gry i edytora `--tier=auto|full|compat` (`render::parseGraphicsFlag`). API wybiera `ContextSettings::backend` / `--rhi=vulkan|webgpu|webgpu-d3d11|...`; WebGPU jest zawsze poziomem Compat. Gdy wybrane API nie działa, `AppWindow` próbuje drugiego (`backendFallback`: Vulkan → WebGPU D3D12 → D3D11 → Vulkan przez Dawn), a gdy żadne nie działa, pokazuje jeden komunikat: co zgłosiło każde API i czego gra potrzebuje. API podane w `--rhi` nie przechodzi na drugie (do testów). Log: `graphics: <API> on <karta>, tier <poziom> (<dlaczego>); chosen by: <dlaczego to API>`. Kolejność ustawień w kliencie gry i edytorze: `docs/design/rhi.md` §7. Auto bierze Full, gdy karta go ma. Log mówi, co wybrano i dlaczego: `Vulkan: <karta> (Vulkan 1.1.0, tier Compat: missing for the Full tier: Vulkan 1.2; render passes, classic barriers)`. Do testów: `ME_VULKAN_MAX_API=1.1` albo `1.2` (karta widziana jako starsza) i `ME_VULKAN_LEGACY=1` (render passy i klasyczne bariery na każdej karcie); prawdziwe ograniczenia starszych kart symuluje warstwa Khronos Profiles z Vulkan SDK (np. profil `VP_LUNARG_desktop_baseline_2022`).

## Tworzenie obiektów GPU

Wszystko idzie przez `rhi::Device` (`SceneRenderer::device()`, `AppWindow::device()`): `createBuffer`, `createTexture` / `createView`, `createSampler`, `createShader`, `createSetLayout`, `createPipelineLayout`, `createGraphicsPipeline` / `createComputePipeline`, `createSetPool` / `allocateSet` / `updateSet`. Obiekty, których klatka w locie może jeszcze używać, są niszczone później (`destroyBuffer`, `destroyTexture`, `destroyView`, `destroyPipeline` same czekają na GPU). Bufory `Memory::Upload` są zmapowane przez cały czas (`device.mapped(buffer)`); jednorazowe wgrania idą przez `device.immediate([&](rhi::CommandList& cmd) { ... })`.

## Pipeline'y: kompilacja w tle, pamięć podręczna, statystyki

Sterownik zamienia SPIR-V na kod karty dopiero w `createGraphicsPipeline` / `createComputePipeline` — na zimnej pamięci to od kilku do kilkudziesięciu milisekund na pipeline. RHI daje trzy rzeczy (projekt: `docs/design/pipeline-cache.md`):

- **Trwała pamięć podręczna.** Backend Vulkana używa jednego `VkPipelineCache`, wczytanego przy starcie z `ContextSettings::pipelineCache.directory` (osobny plik na kartę i poziom) i zapisywanego atomowo po rozgrzewaniu, w tle co najwyżej co 30 s, gdy przybyło pipeline'ów, i przy zamykaniu. Inna karta, sterownik, wersja gry (`contentVersion`) albo uszkodzony plik to po prostu pusty cache (`device.pipelineCacheInfo().firstLaunch`), bez błędu. `device.savePipelineCache()`, `clearPipelineCache()`, `setPipelineCacheDirectory()` (edytor po otwarciu projektu: `Library/ShaderCache`).
- **Kompilacja w tle.** `desc.mode = rhi::PipelineMode::Background` albo zakres `rhi::AsyncPipelines` (wszystkie pipeline'y utworzone w nim z trybem `Default`): uchwyt jest od razu, kompilacja idzie na wątkach pipeline'ów (`setPipelineThreads`), `rhi::pipelineReady(p)` mówi, kiedy jest gotowy. Klatka, która zwiąże go wcześniej, czeka przy wysyłce. `pendingPipelines()`, `waitPipelines()`.
- **Klucze i statystyki.** `pipelineKey(desc)`: skrót wszystkiego, co wyznacza pipeline (kod shaderów, wejścia, układ, stan), stały między uruchomieniami. `setPipelinePhase(Loading | Gameplay | Editing)`: pipeline skompilowany na wątku klatki w fazie `Gameplay` jest liczony (`pipelineStats().duringGameplay`), trafia do `recentPipelines(true)` (nazwa, klucz, czas, miejsce w kodzie) i do logu jako ostrzeżenie (`setPipelineWarnings`). Profiler: strefa „Pipeline compile” z nazwą, wątki „Pipelines N”, licznik „Pipelines created”, metryki „Pipelines created”, „Pipeline compile time”, „Pipelines compiling”.

```cpp
{
    rhi::AsyncPipelines async(device);  // wszystko poniżej kompiluje się obok siebie
    renderer.prewarmEngine();
    for (uint64_t material : materials) renderer.prewarmMaterial(material);
}
while (device.pendingPipelines() > 0) drawLoadingScreen();
device.setPipelinePhase(rhi::PipelinePhase::Gameplay);
```

**WebGPU (Dawn).** Natywny pipeline zależy też od tego, co jest powiązane (tekstury bez filtrowania, samplery bez filtrowania), więc backend robi warianty przy pierwszym rysowaniu; są liczone tak samo (`noteLatePipeline`). Tam rozgrzewa je klatka rozgrzewająca: kompiluje warianty tego, co rysuje, i do każdego wariant „przewidywany” (nic szczególnego nie jest powiązane), którego zwykle używają następne klatki. Kompilacji w tle na WebGPU nie ma (`Caps::backgroundPipelines` = false): `wgpuDeviceCreateRenderPipelineAsync` w tej wersji Dawn kompiluje kilka razy wolniej niż wywołanie synchroniczne (pomiar w `docs/design/pipeline-cache.md` §12). Trwała pamięć podręczna: Dawn oddaje skompilowane dane (shadery przetłumaczone i skompilowane dla D3D / Vulkana) silnikowi, który trzyma je w jednym pliku `webgpu-….pcache` na kartę i API obok pliku Vulkana (ten sam nagłówek, zapis atomowy, te same zasady pierwszego uruchomienia i limitu: ponad limitem odpadają najpierw dane nieużyte w tym uruchomieniu). Na D3D12 drugi start testu `pipeline_cache_tests` trwa ~0,1 s zamiast ~5 s. W przeglądarce pamięcią shaderów zarządza przeglądarka.

## Kod tylko dla Vulkana

Kod, który potrzebuje samego Vulkana (przyszły ray tracing, zewnętrzna biblioteka), dołącza `me/render/VulkanContext.h`, bierze natywne uchwyty z backendu (`VulkanContext::device()`, `nativeImage()`, `nativeBuffer()`) i nagrywa natywne polecenia w kolejności przez `cmd.native(fn, user)`, które woła `fn` z `VkCommandBuffer` w tym miejscu listy. Taki kod działa tylko na backendzie Vulkana; oznacz go jako Vulkan-only. Funkcje Vulkana są ładowane osobno dla każdej biblioteki (volk): biblioteka, która sama woła `vk*`, raz przed pierwszym wywołaniem woła `me::render::bindVulkan(context)`.
