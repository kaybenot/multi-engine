# Grafika (Vulkan)

Warstwa GPU, na której stoją pipeline'y renderowania. Zawiera:

- **VulkanContext** (`me/render/VulkanContext.h`): urządzenie Vulkan, swapchain i klatki w locie. Vulkan jest ładowany w trakcie działania (volk), więc budowanie nie wymaga Vulkan SDK, a uruchomienie - tylko sterownika. Wymagany jest Vulkan 1.3 albo Vulkan 1.2 z rozszerzeniami `VK_KHR_dynamic_rendering` i `VK_KHR_synchronization2` oraz buffer device address (VFX). Silnik używa dynamic rendering i synchronization2, które przekładają się wprost na D3D12 i Metal; na urządzeniu 1.2 te same funkcje przychodzą z rozszerzeń pod nazwami KHR (`aliasVulkanFunctions()` w `bindVulkan()` podstawia je pod nazwy z rdzenia). Gdy żadna karta się nie nadaje, komunikat (i log) wymienia dla każdej karty, czego jej brakuje. Ścieżkę 1.2 na nowszym sterowniku sprawdzisz zmienną środowiskową `ME_VULKAN_MAX_API=1.2`.
- **RenderGraph** (`me/render/RenderGraph.h`): klatka opisana jako przebiegi (passy) oraz tekstury i bufory, których używają. Graf odrzuca passy, których wyników nikt nie czyta, przydziela tymczasowe tekstury z puli (dwie tekstury, których czasy życia się nie nakładają, dzielą pamięć), wstawia wszystkie bariery i zmiany layoutów, zaczyna i kończy renderowanie dla passów rastrowych i mierzy czas każdego passa na GPU.
- **AppWindow** (`me/render/AppWindow.h`): okno, klawiatura, mysz i gamepad (SDL3) oraz interfejs Dear ImGui, wspólne dla edytora i klienta gry.

Kod gry (C#) nie używa tego pakietu bezpośrednio: zmienia [komponenty](package:me.rendering), a [renderer features](package:me.render.universal) opisują passy w C#. Ta strona jest dla kodu C++ - pakietów natywnych i pipeline'ów.

## Przykład użycia: pass w render graphie

Pass deklaruje w funkcji setup, co czyta i co zapisuje, i zwraca funkcję, która nagrywa komendy. Nic więcej nie trzeba: żadnych barier, przydzielania obrazów ani obiektów render pass.

```cpp
#include "me/render/RenderGraph.h"
using namespace me::render;

// kopia obrazu kamery w połowie rozdzielczości, czytana potem przez inny pass
void addDownsample(RenderGraph& graph, RGTexture cameraColor, uint32_t width, uint32_t height) {
    graph.addPass("Downsample", RGPassType::Transfer, [&](RGBuilder& b) {
        RGTexture half = b.create("Half", {width / 2, height / 2, VK_FORMAT_R8G8B8A8_UNORM});
        b.read(cameraColor, RGUsage::TransferSrc);
        b.write(half, RGUsage::TransferDst);
        graph.setTexture("HalfColor", half);   // tablica: kolejne passy znajdą ją po nazwie
        return [=](RGContext& ctx) {
            VkImageBlit2 region{VK_STRUCTURE_TYPE_IMAGE_BLIT_2};
            region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.srcOffsets[1] = {int32_t(width), int32_t(height), 1};
            region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.dstOffsets[1] = {int32_t(width / 2), int32_t(height / 2), 1};
            VkBlitImageInfo2 blit{VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2};
            blit.srcImage = ctx.image(cameraColor);
            blit.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            blit.dstImage = ctx.image(half);
            blit.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            blit.regionCount = 1;
            blit.pRegions = &region;
            blit.filter = VK_FILTER_LINEAR;
            vkCmdBlitImage2(ctx.cmd, &blit);
        };
    });
}
```

Jeśli żaden późniejszy pass nie czyta `HalfColor`, graf pomija ten pass i w ogóle nie tworzy tekstury. W [renderer feature](package:me.render.universal) graf to `ctx.graph()`, a obraz kamery to `ctx.cameraColor()`.

| Typ passa | Graf robi |
|---|---|
| `Raster` | zaczyna renderowanie do celów z `setColor` / `setDepth` (load: Load, Clear albo DontCare), ustawia viewport i scissor, kończy renderowanie po passie |
| `Compute` | bariery dla storage images i buforów; pass robi dispatch |
| `Transfer` | bariery dla kopii i blitów |
| `Custom` | tylko bariery; resztę pass nagrywa sam (np. kilka render passów do warstw tablicy) |

Frame Debugger (Okno → Analysis → Frame Debugger) pokazuje graf ostatniej klatki: passy po kolei, odrzucone, tekstury każdego passa i jego czas na GPU.

## Wywoływanie Vulkana z innej biblioteki

Funkcje Vulkana są ładowane osobno dla każdej biblioteki (volk). Pakiet, który sam woła `vk*`, raz przed pierwszym wywołaniem woła `me::render::bindVulkan(context)`, np. przy tworzeniu swojego feature'a albo renderera.
