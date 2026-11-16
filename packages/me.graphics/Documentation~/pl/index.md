# Grafika (RHI, Vulkan)

Warstwa GPU, na której stoją pipeline'y renderowania. Zawiera:

- **RHI** (`me/rhi/Rhi.h`, `me/rhi/CommandList.h`): interfejs renderera do GPU, niezależny od API graficznego. `rhi::Device` tworzy bufory, tekstury, samplery, pipeline'y i zestawy zasobów; `rhi::CommandList` nagrywa to, co robi klatka. Semantyka jest Vulkanowa (jawne bariery, pipeline'y tworzone z góry, zestawy zasobów z dynamicznymi offsetami, jawne load / store celów renderowania), więc backend Vulkana mapuje każde wywołanie 1:1. Lista poleceń to nie zbiór wywołań wirtualnych: zapisuje zwykłe polecenia do pamięci używanej ponownie z klatki na klatkę, a backend tłumaczy całą listę jednym wywołaniem, więc nagranie draw nie kosztuje wywołania wirtualnego ani rozgałęzienia na backend. Projekt, poziomy (Full / Compat) i plan backendu WebGPU są w `docs/design/rhi.md`.
- **Backend Vulkana** (`me/render/VulkanContext.h`): urządzenie Vulkan, swapchain i klatki w locie; implementacja `rhi::Device`. Vulkan jest ładowany w trakcie działania (volk), więc budowanie nie wymaga Vulkan SDK, a uruchomienie - tylko sterownika. Wymagany jest Vulkan 1.3 albo Vulkan 1.2 z rozszerzeniami `VK_KHR_dynamic_rendering` i `VK_KHR_synchronization2` oraz buffer device address (VFX). Na urządzeniu 1.2 te same funkcje przychodzą z rozszerzeń pod nazwami KHR (`aliasVulkanFunctions()` podstawia je pod nazwy z rdzenia). Gdy żadna karta się nie nadaje, komunikat (i log) wymienia dla każdej karty, czego jej brakuje. Ścieżkę 1.2 na nowszym sterowniku sprawdzisz zmienną środowiskową `ME_VULKAN_MAX_API=1.2`.
- **RenderGraph** (`me/render/RenderGraph.h`): klatka opisana jako przebiegi (passy) oraz tekstury i bufory, których używają. Graf odrzuca passy, których wyników nikt nie czyta, przydziela tymczasowe tekstury z puli (dwie tekstury, których czasy życia się nie nakładają, dzielą pamięć), wstawia wszystkie bariery i zmiany layoutów, zaczyna i kończy renderowanie dla passów rastrowych i mierzy czas każdego passa na GPU.
- **AppWindow** (`me/render/AppWindow.h`): okno, klawiatura, mysz i gamepad (SDL3) oraz interfejs Dear ImGui, wspólne dla edytora i klienta gry. To jedyne miejsce, w którym Dear ImGui styka się z backendem grafiki: `uiAddTexture()` / `uiRemoveTexture()` zamieniają widok tekstury na teksturę ImGui.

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

## Tworzenie obiektów GPU

Wszystko idzie przez `rhi::Device` (`SceneRenderer::device()`, `AppWindow::device()`): `createBuffer`, `createTexture` / `createView`, `createSampler`, `createShader`, `createSetLayout`, `createPipelineLayout`, `createGraphicsPipeline` / `createComputePipeline`, `createSetPool` / `allocateSet` / `updateSet`. Obiekty, których klatka w locie może jeszcze używać, są niszczone później (`destroyBuffer`, `destroyTexture`, `destroyView`, `destroyPipeline` same czekają na GPU). Bufory `Memory::Upload` są zmapowane przez cały czas (`device.mapped(buffer)`); jednorazowe wgrania idą przez `device.immediate([&](rhi::CommandList& cmd) { ... })`.

## Kod tylko dla Vulkana

Kod, który potrzebuje samego Vulkana (przyszły ray tracing, zewnętrzna biblioteka), dołącza `me/render/VulkanContext.h`, bierze natywne uchwyty z backendu (`VulkanContext::device()`, `nativeImage()`, `nativeBuffer()`) i nagrywa natywne polecenia w kolejności przez `cmd.native(fn, user)`, które woła `fn` z `VkCommandBuffer` w tym miejscu listy. Taki kod działa tylko na backendzie Vulkana; oznacz go jako Vulkan-only. Funkcje Vulkana są ładowane osobno dla każdej biblioteki (volk): biblioteka, która sama woła `vk*`, raz przed pierwszym wywołaniem woła `me::render::bindVulkan(context)`.
