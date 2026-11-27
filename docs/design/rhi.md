# Wieloplatformowy renderer: warstwa RHI, poziomy Full i Compat, backend WebGPU

Status: **etap 2 zrobiony** (etap 0: rozpoznanie i projekt; etap 1: Vulkan 1.2 z rozszerzeniami; etap 2: warstwa RHI z backendem Vulkana, cały renderer na RHI). Dotyczy: `me.graphics`, `me.render.universal`, `me.terrain`, `me.water`, `me.vfx`, `me.shadergraph`, `me.ui`, edytora i `runtime/client`. Pomiary: [rhi-benchmark.md](rhi-benchmark.md).

## 1. Cel i dwie osie

Renderer ma działać na szerokiej gamie sprzętu, a tam, gdzie działa dziś (Vulkan 1.3), nie może zwolnić.

1. **Backend** (kto wykonuje polecenia): `Vulkan` albo `WebGPU` (Dawn: D3D12, D3D11, Metal, Vulkan, OpenGL ES; później przeglądarka).
2. **Poziom** (jak renderer wiąże zasoby i które efekty są dostępne): `Full` (tylko Vulkan) i `Compat` (Vulkan 1.1+ i WebGPU).

Dozwolone kombinacje: Vulkan + Full, Vulkan + Compat, WebGPU + Compat. Backend i poziom wybiera się raz, przy starcie.

## 2. Stan obecny (sprawdzony w kodzie)

### 2.1. Czego renderer naprawdę używa z Vulkana 1.2 / 1.3

`VulkanContext` wymaga Vulkana 1.3 i włącza: `dynamicRendering`, `synchronization2`, `timelineSemaphore`, `bufferDeviceAddress`, `descriptorIndexing`, opcjonalnie `depthClamp` i `shaderInt64`. Użycie w kodzie (grep po funkcjach, flagach i shaderach):

| Funkcja | Używana? | Gdzie |
|---|---|---|
| dynamic rendering (`vkCmdBeginRendering`) | tak | `RenderGraph.cpp` (passy Raster), `SceneRenderer.cpp` (cienie: kafelki atlasu i kaskady), `AppWindow.cpp` (UI na swapchainie), pipeline'y tworzone z `VkPipelineRenderingCreateInfo` |
| synchronization2 (`vkCmdPipelineBarrier2`, `vkQueueSubmit2`, `vkCmdWriteTimestamp2`) | tak | `RenderGraph.cpp`, `VulkanContext.cpp`, ręczne bariery w `SceneRenderer`, `Sky`, `PostProcess`, `Vfx`, `TerrainRenderer` |
| buffer device address | **tylko VFX** | `me.vfx/render/Vfx.cpp`: wskaźnik na wierzchołki siatki dla bloku „Position: Mesh” (`me_vfx.slang`: `float*` z `uint64_t`), wymaga też `shaderInt64` |
| descriptor indexing (bindless) | **nie** | żaden layout nie ma `UPDATE_AFTER_BIND` / `PARTIALLY_BOUND`, żaden shader nie ma tablic tekstur bez rozmiaru |
| timeline semaphores | **nie** | włączane, ale nigdzie nie tworzone; synchronizacja klatek to płoty (`VkFence`) i binarne semafory |
| `depthClamp` | opcjonalnie | cienie kaskad (gdy brak: bez clampu) |

Shadery silnika (75 plików `.spv`, Slang → SPIR-V 1.5) wymagają tylko możliwości `Shader` i `ImageQuery` oraz `SPV_KHR_storage_buffer_storage_class`. SPIR-V 1.5 działa na Vulkanie 1.2; na 1.1 potrzebny jest SPIR-V 1.3 (`-profile spirv_1_3` w Slangu). Shadery VFX Graph z blokiem „Position: Mesh” wymagają `Int64` i `PhysicalStorageBufferAddresses`.

### 2.2. Model wiązania zasobów dzisiaj

To, co zadanie opisuje jako „Compat” (wiązanie per materiał / per pass, obiekty przez offset / instancing), **jest dzisiejszym modelem**:

- set 0: dane klatki (`MEFrame`, dynamiczny UBO z offsetem w pierścieniu klatki), światła i klastry (storage buffers), mapy cieni, niebo, mgła, AO, SSR (stałe sloty 0..19),
- set 1: materiał (dynamiczny UBO z wartościami + tekstury jako combined image samplers w stałych slotach z Shader Graph),
- dane obiektu (`SceneInstance`, 64 B): atrybuty wierzchołka z krokiem per instancja (lokacje 4..7), offset przez `firstInstance` w `vkCmdDrawIndexed`; pierścień klatki to jeden trwale zmapowany bufor na ramkę w locie,
- push constants: VFX, skinning, niebo, post-processing (małe parametry passów),
- pule deskryptorów per ramka, resetowane na początku ramki (bez zwalniania pojedynczych zestawów).

Ten model mapuje się prawie 1:1 na WebGPU (bind groups z dynamicznymi offsetami, bufory wierzchołków z `stepMode: instance`, `firstInstance` w rysowaniu). Różnice to: combined image samplers (WGSL ma osobno teksturę i sampler), push constants (WebGPU ich nie ma) i BDA w VFX.

**Wniosek dla projektu:** poziom Full nie ma dziś osobnego modelu danych. Full = dzisiejszy model + funkcje, których Compat nie ma (BDA w VFX, depth clamp, pełne efekty). Nie dodaję bindless tylko po to, żeby Full „był inny”: nic go nie wymaga, a byłaby to nowa funkcja z ryzykiem dla wydajności, nie przeniesienie. Bindless / GPU-driven rendering jako przyszła funkcja tylko-Full jest w „Otwartych sprawach” (§12).

### 2.3. Inwentaryzacja Vulkana poza `me.graphics`

Liczby to wiersze z danym rodzajem użycia (grep, stan przed etapem 2):

| Plik | pipeline | deskryptory | bariery | kopie / clear | compute | draw | zasoby (VMA, obrazy, sampler) | zapytania | dynamic rendering | ImGui |
|---|---|---|---|---|---|---|---|---|---|---|
| `me.render.universal/src/SceneRenderer.cpp` | 8 | 101 | 9 | 7 | 1 | 7 | 10 | 12 | 4 | |
| `me.vfx/render/Vfx.cpp` (w chwili pomiaru `me.render.universal/src/Vfx.cpp`) | 3 | 45 | 5 | 14 | 7 | 2 | 1 | | | |
| `me.render.universal/src/PostProcess.cpp` | 6 | 30 | 4 | 6 | 7 | 3 | 5 | | | |
| `me.render.universal/src/Clouds.cpp` | 4 | 41 | 4 | 1 | 4 | 1 | 3 | | | |
| `me.render.universal/src/Fog.cpp` | 3 | 27 | 2 | 1 | 2 | 1 | 3 | | | |
| `me.render.universal/src/ScreenEffects.cpp` | | 14 | 2 | 2 | 2 | 5 | 4 | | | |
| `me.render.universal/src/Sky.cpp` | 2 | 6 | 3 | 2 | 1 | 2 | 8 | | | |
| `me.terrain/render/TerrainRenderer.cpp` | 2 | 24 | 19 | 5 | | 2 | 4 | | | |
| `me.water/render/WaterRenderer.cpp` | 4 | 31 | | 2 | 3 | 2 | 4 | | | |
| `editor/src/Thumbnails.cpp` | | | 8 | 3 | | | 3 | | | 2 |
| `editor/src/Screenshot.cpp` | | | 2 | 1 | | | 1 | | | |
| `editor/src/EditorApp.cpp` | | 1 | | | | | | | | 3 |
| `me.shadergraph/editor/Preview.cpp`, `ShaderGraphModule.cpp` | | 4 | | | | | | | | 5 |
| `me.vfx/editor/VfxPreview.cpp` | | 2 | | | | | | | | 3 |
| `me.ui/src/UiRender.cpp` | | 1 | | | | | | | | 1 |
| `me.render.universal/tests/RenderTests.cpp`, `RenderBench.cpp` | | | 4 | 2 | | | 2 | | | |

Natywne typy Vulkana w publicznym API C++:

- `me/render/VulkanContext.h`, `RenderGraph.h`: `VkFormat` w `RGTextureDesc`, `VkCommandBuffer`, `VkImage`, `VkImageView`, `VkBuffer`, `VkDeviceSize` w `RGContext`, `RGImportedTexture` / `RGImportedBuffer` / `RGTextureState` (layout, stage, access),
- `me/render/AppWindow.h`: `endFrame(function<void(VkCommandBuffer, uint32_t)>)`, `sceneTexture(VkImageView) -> VkDescriptorSet`,
- `me/render/SceneRenderer.h`: `render(VkCommandBuffer, ...)`, `kColorFormat` / `kHdrFormat` / `kDepthFormat` (`VkFormat`), `pipelineLayout()`, `pipelineFor() -> VkPipeline`, `colorView()`, `colorImage()`, `textureView() -> VkImageView`,
- `me/render/RendererExtension.h`: `ExtensionInit::frameSetLayout`, `ExtensionDraw::frameSet`, `ExtensionShadowDraw::cmd / casterSet / depthFormat`,
- `me/render/RendererFeature.h`: `RenderContext::createTexture(..., VkFormat)`,
- `me/editor/EditorPackage.h`: `renderOffscreen(VkCommandBuffer, uint32_t)`,
- `me/ui/UiRender.h` (prywatnie: mapa `VkImageView -> VkDescriptorSet` dla ImGui).

API C# renderer features (`DrawRenderers`, `Blit`, `FullScreen`, ...) nie ma typów Vulkana i zostaje bez zmian.

## 3. Interfejs RHI

Przestrzeń nazw `me::rhi`, nagłówki w `me.graphics/include/me/rhi/`. Semantyka Vulkana: jawne bariery (liczy je RenderGraph), gotowe pipeline'y, zestawy zasobów, jawne load / store. Backend Vulkana mapuje 1:1, backend WebGPU ignoruje albo emuluje to, czego nie ma.

### 3.1. Obiekty

| Typ RHI | Vulkan | WebGPU |
|---|---|---|
| `Device` (fabryka, kolejka, `defer`, `immediate`) | `VkDevice` + VMA + kolejka | `WGPUDevice` + `WGPUQueue` |
| `Swapchain` (w `Device`) | `VkSwapchainKHR` | `WGPUSurface` (configure) |
| `Buffer` (+ trwałe mapowanie dla `HostVisible`) | `VkBuffer` + `VmaAllocation` | `WGPUBuffer` + kopia CPU zapisywana `wgpuQueueWriteBuffer` przy wysłaniu |
| `Texture`, `TextureView` | `VkImage`, `VkImageView` | `WGPUTexture`, `WGPUTextureView` |
| `Sampler` | `VkSampler` | `WGPUSampler` |
| `ShaderModule` | `VkShaderModule` (SPIR-V) | `WGPUShaderModule` (WGSL) |
| `ResourceSetLayout`, `PipelineLayout` | `VkDescriptorSetLayout`, `VkPipelineLayout` (+ zakresy push constants) | `WGPUBindGroupLayout` (układ z refleksji Slanga), `WGPUPipelineLayout` |
| `ResourceSet` (z `ResourceSetPool`: trwała albo per klatka) | `VkDescriptorSet` | `WGPUBindGroup` (tworzony przy pierwszym użyciu po zmianie) |
| `GraphicsPipeline`, `ComputePipeline` | `VkPipeline` | `WGPURenderPipeline`, `WGPUComputePipeline` |
| `QueryPool` (znaczniki czasu GPU) | `VkQueryPool` | `WGPUQuerySet` (gdy adapter ma `timestamp-query`) |
| `CommandList` | strumień poleceń tłumaczony na `VkCommandBuffer` | strumień tłumaczony na `WGPUCommandEncoder` |

Uchwyty (`rhi::Buffer`, `rhi::Texture`, ...) to 32-bitowe indeksy z generacją do tablic backendu: POD, ten sam rozmiar na każdym backendzie, kopiowanie i porównanie bez kosztu. Formaty (`rhi::Format`), użycia (`rhi::TextureUsage`, `rhi::BufferUsage`) i stany (`rhi::ResourceState`: layout + etapy + dostęp, bity równe bitom Vulkana) to własne typy; dla Vulkana tłumaczenie to rzutowanie albo tablica.

### 3.2. Lista poleceń i brak narzutu na draw

**Wybrana metoda: lista poleceń jako strumień POD, tłumaczony przez backend jednym wywołaniem.**

- `rhi::CommandList` to klasa konkretna (bez metod wirtualnych). Każda metoda (`bindPipeline`, `bindSets`, `bindVertexBuffers`, `bindIndexBuffer`, `pushConstants`, `drawIndexed`, `dispatch`, `copy*`, `barriers`, `beginRendering` / `endRendering`, `writeTimestamp`) dopisuje kilkadziesiąt bajtów do bufora wielokrotnego użytku (pamięć zostaje między klatkami: brak alokacji w nagrywaniu klatki po rozgrzaniu).
- Backend tłumaczy listę jednym wywołaniem wirtualnym na pass (`Device::record(CommandList&, NativeCommands)`), w ciasnej pętli `switch` po typie polecenia. W pętli nie ma wywołań wirtualnych ani `if (backend)`; dla Vulkana każde polecenie to dokładnie jedno wywołanie `vkCmd*` (te same, co dziś).
- Gorące pętle (opaque, prepass, cienie, VFX) nie zmieniają kształtu: dalej robią to, co dziś (sortowanie, łączenie instancji, pomijanie powtórzonych wiązań), tylko zamiast `vkCmd*` piszą do listy.
- Koszt na polecenie: zapis i odczyt ~32–64 B w pamięci podręcznej procesora. Dla porównania: dzisiejsze nagranie sceny „many” (6000 obiektów, 49 draw calls) to ~3 ms CPU, z czego wywołania `vkCmd*` to ułamek; reszta to przygotowanie (culling, sortowanie, plan cieni), którego zmiana nie dotyczy.
- Furtka tylko-Vulkan: `CommandList::native(fn, user)` zapisuje wywołanie funkcji z natywnym `VkCommandBuffer` w kolejności strumienia. Używają jej tylko miejsca jawnie oznaczone jako Vulkan-only (lista w §9).

Odrzucone: (a) metody wirtualne na liście poleceń (narzut na każdy draw, zabronione), (b) szablony gorących pętli per backend (backend WebGPU jest w osobnej, wyłączalnej bibliotece, a szablony wymagałyby jego nagłówków w rendererze), (c) `if (backend)` w metodach (rozgałęzienie na każdy draw).

### 3.3. Upload i odczyt

- Pierścień klatki (`rhi::FrameRing`): rezerwacja `ptr + offset` w buforze per ramka w locie. Vulkan: trwale zmapowana pamięć jak dziś (zero dodatkowych kopii). WebGPU: kopia CPU zapisywana raz na klatkę (`wgpuQueueWriteBuffer` zajętego zakresu) przed wysłaniem.
- Odczyty (ekspozycja, statystyki VFX): bufory `Readback` czytane z opóźnieniem kilku klatek (tak jak dziś). WebGPU: `wgpuBufferMapAsync` z tym samym opóźnieniem; nic nie czeka synchronicznie.
- `Device::immediate()` (jednorazowe wgrania przy tworzeniu zasobów) zostaje; WebGPU: `wgpuQueueWriteTexture` / `WriteBuffer` bez czekania.

## 4. RenderGraph na RHI

Graf się nie zmienia logicznie: dalej sam liczy bariery, aliasuje tekstury tymczasowe, rozpoczyna i kończy passy rasterowe z deklarowanymi celami, mierzy czas passów.

- `RGTextureDesc::format` to `rhi::Format`, `RGContext::cmd` to `rhi::CommandList&`, `RGContext::view()` zwraca `rhi::TextureView`.
- Bariery: graf zapisuje `rhi::Barrier` (stan przed i po: layout, etapy, dostęp). Vulkan z sync2 → `vkCmdPipelineBarrier2` (jak dziś); Vulkan bez sync2 → `vkCmdPipelineBarrier` z etapami zredukowanymi do flag 1.0 (backend, nie graf); WebGPU → pomijane (WebGPU synchronizuje sam).
- Passy rasterowe: graf zapisuje `beginRendering(opis celów)`. Vulkan z dynamic rendering → `vkCmdBeginRendering`; bez → `VkRenderPass` + `VkFramebuffer` z pamięci podręcznej kluczowanej opisem passa (formaty, liczba próbek, load / store, widoki); WebGPU → `beginRenderPass`.
- Passy `Custom` z własnym rysowaniem do warstw (cienie) używają tego samego `beginRendering` w liście, zamiast własnego `vkCmdBeginRendering`.
- Pomiar GPU: `writeTimestamp` w liście; Vulkan jak dziś, WebGPU przez `timestamp-query` (gdy brak: bez czasów passów).

## 5. Poziomy Full i Compat

| | Full | Compat |
|---|---|---|
| Backend | Vulkan 1.3 albo 1.2 z `VK_KHR_dynamic_rendering` + `VK_KHR_synchronization2` + `bufferDeviceAddress` | Vulkan 1.1+ albo WebGPU |
| Model wiązania | dzisiejszy (§2.2) | ten sam układ setów; push constants emulowane w WebGPU dynamicznym UBO; tekstura + sampler osobno w WGSL |
| Dane obiektów | atrybuty per instancja + `firstInstance` | to samo (WebGPU wspiera `firstInstance` w rysowaniu bezpośrednim) |
| VFX „Position: Mesh” | wskaźnik BDA na wierzchołki | bufory siatki podpięte jako storage buffer (set 3, wiązania 16 / 17), wariant shadera |
| Synchronizacja | sync2, dynamic rendering | Vulkan: klasyczne bariery i `VkRenderPass` w backendzie; WebGPU: brak barier |
| Efekty | wszystkie | uproszczenia drogich efektów (§5.1) |

Ścieżka Full jest osobnym wariantem tam, gdzie się różni (VFX), i nie jest upraszczana, żeby dzielić kod z Compat.

**Wybór poziomu** (`VulkanContext::init`): Full, gdy urządzenie ma Vulkana 1.3 albo 1.2 z `VK_KHR_dynamic_rendering`, `VK_KHR_synchronization2` i `bufferDeviceAddress`; inaczej Compat (Vulkan 1.1+). `--tier=compat` (albo `ContextSettings::tier`) wymusza Compat na każdym urządzeniu, `--tier=full` odrzuca urządzenia bez Full. Compat na urządzeniu, które ma dynamic rendering i synchronization2, używa ich (te same polecenia co Full); bez nich backend robi `VkRenderPass` + `VkFramebuffer` z pamięci podręcznej i klasyczne bariery. Do testów: `ME_VULKAN_MAX_API=1.1|1.2` (urządzenie widziane jako starsze) i `ME_VULKAN_LEGACY=1` (ścieżki 1.1 na każdym urządzeniu). Poziom, powód i ścieżki trafiają do logu (`client.log`): `Vulkan: <karta> (Vulkan 1.1.0, tier Compat: missing for the Full tier: Vulkan 1.2; render passes, classic barriers)`.

### 5.1. Co robi każda funkcja na Compat

Limity są w jednym miejscu, `SceneRenderer::tierLimits` (dla `QualityLevel` i `ShadowSettings`), stosowane w `setQuality` / `setShadowSettings` i do wartości domyślnych w `init` (od etapu 6); `quality()` zwraca to, co renderer naprawdę rysuje.

| Funkcja | Full | Compat | Powód |
|---|---|---|---|
| Oświetlenie clustered forward, cienie PCF / PCSS | pełne | pełne, maks. 2 kaskady słońca | koszt kaskad rośnie z liczbą obiektów; słabsze GPU |
| Chmury wolumetryczne | jak w ustawieniach | jakość ≤ 1 (mniej kroków, niższa rozdzielczość) | najdroższy pass sceny „outdoor” |
| Mgła wolumetryczna | jak w ustawieniach | kafelki ≥ 16 px, ≤ 32 plastry | jw. |
| GTAO, SSR | jak w ustawieniach | wyłączone (bez prepassu głębi i normalnych, gdy nic go nie potrzebuje) | compute w pełnej rozdzielczości |
| Woda | jak w ustawieniach | jakość ≤ 1 | FFT |
| VFX | pełne | pełne; „Position: Mesh” przez podpięte bufory siatki | BDA |
| TAA, MSAA, post-processing, DOF, motion blur, UI, teren, Shader Graph, renderer features | pełne | pełne | tanie albo wymagane do poprawnego obrazu |

**Deklaracja poziomu.** Każdy typ rozszerzenia renderera (`ExtensionType::tier`: teren, woda, VFX) i każdy typ renderer feature (`FeatureType::tier`: Full Screen Pass, Render Objects, cechy z C#) mówi, od jakiego poziomu działa: `rhi::Tier::Compat` (każde urządzenie) albo `rhi::Tier::Full` (na Compat pomijany: rozszerzenie z wpisem w logu, feature z błędem w Project Settings > Rendering). Wszystkie dzisiejsze typy działają na Compat.

**C#**: `Graphics.Backend` (`None` / `Vulkan` / `WebGPU`), `Graphics.Tier` (`Full` / `Compat`), `Graphics.TierReason`, `Graphics.BackendReason` (etap 5), `Graphics.Adapter`, `Graphics.ApiVersion` (tylko odczyt; `me.rendering`, ustawiane przez `me.graphics` po utworzeniu urządzenia, `GraphicsInfo` w C++).

**Edytor**: Preferences > Graphics > „Compat tier preview” (`EditorSettings::compatPreview`, po ponownym uruchomieniu) tworzy urządzenie edytora jako Compat: widok sceny, widok gry i podglądy rysują z limitami Compat. `--tier=…` w wierszu poleceń edytora ma pierwszeństwo.

## 6. Warianty shaderów

- Jedno źródło Slang, warianty przez makra `ME_TIER_COMPAT` i `ME_BACKEND_WEBGPU` (0 / 1, `shaders/lib/me_tier.slang`, dołączane przez `me_core.slang`). Bez kopiowania kodu.
- Wyjścia budowania (`me_add_shaders` w `cmake/Packages.cmake`): `<plik>.<wejście>.spv` (Full, jak dotąd) i `<plik>.<wejście>.compat.spv` (Compat na Vulkanie: `-profile spirv_1_3 -D ME_TIER_COMPAT=1`) dla **każdego** shadera (75 + 75). Z `ME_WITH_WEBGPU` dochodzi trzeci wariant, `<plik>.<wejście>.wgsl` (`-target wgsl -D ME_TIER_COMPAT=1 -D ME_BACKEND_WEBGPU=1`). Renderer ładuje plik przez `rhi::shaderFileSuffix(caps)` (`.spv`, `.compat.spv` albo `.wgsl`). Tekst WGSL podróżuje w tych samych `std::vector<uint32_t>` co SPIR-V, dopełniony zerami (`rhi::ShaderCode`).
- Shader Graph i VFX Graph kompilują w edytorze oba warianty (równolegle) i zapisują je w jednym pliku: `CompiledShader::compatVertexSpirv / compatFragmentSpirv / compatShadowSpirv` (oznaczona sekcja `CMPT` na końcu `.shader`, stare pliki nadal się wczytują) i `EffectSystem::initSpirvCompat / updateSpirvCompat` (klucze `initCompat` / `updateCompat` w `.vfxc`). Etap 4 dodał trzeci wariant: `CompiledShader::wgslVertex / wgslFragment / wgslShadow` (sekcja `WGSL`) i `EffectSystem::initWgsl / updateWgsl` (klucze `initWgsl` / `updateWgsl`). Na urządzeniu Compat renderer bierze warianty Compat (`useCompatStages`), na WebGPU warianty WGSL (`useWebGpuStages`); asset bez nich nie jest rysowany, a log mówi, żeby go zaimportować ponownie (edytor robi to sam, bo biblioteka shaderów jest nowsza od skompilowanych assetów). Teren i woda to shadery silnika (`me_add_shaders`).
- **Pochodne w Slangu.** Slang 2026.21 podnosi wersję SPIR-V shadera fragmentów, który używa `ddx` / `ddy` / `fwidth` (i nie ma `discard`), do 1.4, czego Vulkan 1.1 nie wczyta, mimo `-profile spirv_1_3`. Na Compat `me_tier.slang` zastępuje je makrami na `OpDPdx` / `OpDPdy` / `OpFwidth` (SPIR-V 1.0, `spirv_asm`). Wersję pilnują testy: `render_tests` (każdy `.compat.spv` silnika ≤ 1.3 i każdy shader ma wariant), `shadergraph_tests` (każdy node w obu wariantach), `vfx_graph_tests` (każdy blok i szablon w obu wariantach).
- **VFX „Position: Mesh” bez BDA.** Na Compat `vfxSampleMesh` czyta `StructuredBuffer<float> vfxMeshVertices` (set 3, wiązanie 16) i `StructuredBuffer<uint> vfxMeshIndices` (17); `vfxMeshInfo[4].x / .z` to początek siatki w tych buforach (w floatach / w indeksach) zamiast adresów. System z „Position: Mesh” ma po jednej kopii swojego setu na klatkę w locie, z buforami siatki tej klatki (siatka encji, w tym zeskinowana w tej klatce, może się zmieniać). Bufory wierzchołków i indeksów siatek dostają na Compat użycie `Storage`.
- **WGSL ze Slanga (etap 4).** Zmiany w źródłach, wszystkie pod `ME_BACKEND_WEBGPU` albo bez wpływu na SPIR-V:
  - tekstury storage tylko do zapisu: `ME_WRITE_TEXTURE(Texture2D)<float4>` + `.Store()` (WGSL ma `read_write` tylko dla kilku formatów 32-bitowych; dziewięć deklaracji w post, sky, skycube, clouds, fog, taa, screenfx, cloudnoise, waterfft),
  - odczyt teksela z łączonego `Sampler2D`: `ME_LOAD` (wynik Slanga dla `.Load` na łączonym samplerze jest błędny: współrzędne brane z samplera); WebGPU próbkuje środek teksela na danym mipie, co daje tę samą wartość. Samo próbkowanie jest w miejscu wywołania (z funkcji pochodzi tylko współrzędna): walidacja Dawna łączy każdą teksturę z każdym samplerem, z którym próbkuje ją funkcja, przez wszystkie jej wywołania, więc wspólna funkcja próbkująca (dawne `meLoad`) parowała głębię z samplerem z filtrowaniem innej pary i potok był odrzucany (`csContactShadows`: głębia w `tex0`, normalne w `tex1`),
  - tekstury wielopróbkowe: `ME_MS_TEXTURE` (`Texture2DMS`), mapy cieni: `ME_DEPTH_TEXTURE` (`texture_depth_*`, wymagane przez porównanie), odczyt głębi w PCSS przez `Load` (WGSL chce całkowitego mipa),
  - atomiki: `RWStructuredBuffer<Atomic<uint>>` dla liczników VFX (`VFX_COUNTER*`), koszy świateł VFX i histogramu ekspozycji; histogram na WebGPU dodaje wprost do bufora (FXC odrzuca atomiki na tablicy `groupshared` pochodzące z WGSL),
  - limit 32 KB pamięci grupy: harmoniki nieba w 28 floatach na wątek (`float3` w tablicy WGSL zajmuje 16 B),
  - pochodne: `me_tier.slang` nie podmienia ich na WebGPU; funkcje wektorowe na skalarach w node'ach Shader Graph (`dot`, `normalize`, `reflect`, `refract`, `faceforward`) mają przeciążenia; `refract` normalizuje wejście bez dzielenia przez stałe zero.
- **Poprawki WGSL w backendzie** (`packages/me.graphics.webgpu/src/WgslFixup.h`, przy tworzeniu modułu, wspólne dla shaderów silnika, grafów i efektów): wiązanie RHI *b* → WGSL *2b*, sampler łączonej pary → *2b + 1* (Slang daje mu *b + 1*, co zderza się z kolejnym zasobem); `var<immediate>` → blok uniform w grupie 0, wiązanie 999; odwrócenie osi Y pozycji zwracanej przez każdy `@vertex` (w Vulkanie Y przestrzeni clip rośnie w dół, w WebGPU w górę: po odwróceniu bufor ramki widzi to samo co w Vulkanie, łącznie z kierunkiem nawijania); `@interpolate` tylko przy `@location`; `textureSample` → `textureSampleLevel(..., 0)` w modułach bez etapu fragmentów; dyrektywa `diagnostic(off, derivative_uniformity)` (SPIR-V pozwala na pochodne w niejednorodnym przepływie). Z tych samych deklaracji backend czyta, jakich zasobów używa każdy moduł.

## 7. Wybór backendu

Przy starcie klienta: Vulkan Full → Vulkan Compat → WebGPU (D3D12 → D3D11 → Vulkan przez Dawn) → czytelny komunikat, czego gra potrzebuje. Wybór robi raz `AppWindow::init` (`packages/me.graphics/src/AppWindow.cpp`); potem renderer widzi tylko `rhi::Device`.

- **Kolejność.** `ContextSettings::backend` mówi, które API spróbować najpierw (Auto i Vulkan: Vulkan; WebGPU: WebGPU), a `backendFallback`, czy po porażce spróbować drugiego. Każda próba dostaje nowe, ukryte okno: okno Vulkana wymaga `SDL_WINDOW_VULKAN`, którego SDL nie utworzy bez sterownika Vulkana (`vulkan-1.dll`), a nieudana próba może zostawić na oknie swoją powierzchnię. Wewnątrz Vulkana poziom wybiera `VulkanContext` (Full, gdy urządzenie ma wszystko, inaczej Compat; §5). Wewnątrz WebGPU `WebGpuDevice` próbuje D3D12, D3D11 i Vulkana przez Dawn, tylko z kartą grafiki: adapter programowy (WARP, Microsoft Basic Render Driver) wybiera wyłącznie `--rhi=webgpu-warp`, bo gra rysowana przez procesor nie nadaje się do grania i lepszy jest jasny komunikat.
- **Skąd wybór** (ostatni wygrywa): Project Settings → Rendering → Graphics API i Full tier (`RenderingSettings::graphicsApi`, `fullTier`; tylko buildy gry), wybór gracza (`"graphics.api"` w `prefs.json` gracza, C# `GraphicsSettings.SetApi` i `Session.Restart`), `--rhi` / `--tier`. Ustawienia projektu i gracza są preferencją: gdy wybrane API nie działa, klient bierze drugie. API podane w `--rhi` działa albo kończy się komunikatem (do testów). `--tier=full` wyklucza WebGPU (ma tylko Compat). Klient czyta `prefs.json` sam, zanim powstanie okno (`playerPrefsFile` w `runtime/client/main.cpp` liczy to samo miejsce co `PrefsLocation` w C#).
- **Co widać.** `client.log`: każde API, które nie ruszyło, i dlaczego (`graphics: Vulkan cannot run here: ...`), potem `graphics: <API> on <karta>, tier <poziom> (<powód poziomu>); chosen by: <powód API>`. Nakładka F3 w kliencie pokazuje to samo (API, kartę, powód poziomu, powód API, czas GPU). C#: `Graphics.Backend`, `Graphics.Tier`, `Graphics.TierReason`, `Graphics.BackendReason`, `GraphicsSettings.IsApiAvailable` (czy build ma WebGPU, żeby menu gry pokazało tę opcję tylko wtedy).
- **Brak obu API.** Jeden komunikat (okno SDL i `client.log`): co każde API zgłosiło i czego gra potrzebuje (karta z Vulkanem 1.1+, a z pakietem WebGPU także karta z Direct3D 12 albo Direct3D 11 na poziomie funkcji 11).
- **Edytor** rysuje zawsze Vulkanem (dowolny poziom, bez przejścia na WebGPU): jego okno powstaje przed załadowaniem pakietów projektu. Podgląd Compat: Preferencje → Grafika → Podgląd poziomu Compat (§5). Klienci gry z innym API: Build Settings → Grafika klientów (każdy klient Build And Run z własnym `--rhi` / `--tier`, np. jeden na Vulkanie Full, drugi na WebGPU D3D11, na jednym serwerze).
- **Build gry** dołącza `webgpu_dawn.dll` (10,8 MB), `me.graphics.webgpu.dll` i pliki `.wgsl` tylko z włączonym pakietem (lista bibliotek pakietu w `package.json`). Żaden plik builda nie importuje `vulkan-1.dll` (volk i SDL ładują go w czasie działania), więc gra z pakietem startuje na Windows bez Vulkan Runtime; sprawdzone `dumpbin /dependents` na wszystkich 236 plikach .exe / .dll builda i uruchomieniem klienta z `SDL_VULKAN_LIBRARY` wskazującym nieistniejący plik (to samo, co widzi SDL bez `vulkan-1.dll`).
- **Testy:** `webgpu_tests` (część 4): bez Vulkana wybór automatyczny daje WebGPU D3D12 z powodem; `--rhi=vulkan` bez Vulkana kończy się komunikatem bez próby WebGPU; `--tier=full` bez Vulkana podaje oba powody; WebGPU jako pierwszy wybór; `--rhi=webgpu-d3d11`; błędne flagi.

### 7.1. Backend WebGPU (etap 4)

Pakiet `me.graphics.webgpu` (opcjonalny; `ME_WITH_WEBGPU`, Windows). `AppWindow` rozmawia z API przez `WindowBackend` (`me/render/WindowBackend.h`): urządzenie, swapchain i renderer ImGui. Vulkan jest wbudowany w `me.graphics`, WebGPU rejestruje pakiet przy załadowaniu (`registerWebGpuBackend`).

- **Dawn**: oficjalne wydanie google/dawn `v20261113.214538` (statyczna biblioteka Release, `/MD`). `cmake/Dependencies.cmake` robi z niej `webgpu_dawn.dll` z samym C API (eksporty z pliku `.def` generowanego z `webgpu.h`), więc biblioteka Release działa z buildami Debug silnika: przez granicę DLL przechodzą tylko funkcje C.
- **Adaptery**: D3D12 (domyślny), D3D11, Vulkan, WARP (`webgpu-warp`: adapter WARP z `IDXGIFactory4::EnumWarpAdapter`, wskazany po LUID, bo Dawn nie zwraca go jako adaptera zapasowego). Ścieżki wyszukiwania DLL (`d3dcompiler_47.dll`, `vulkan-1.dll`) i LUID przekazuje struktura C o układzie `dawn::native::DawnInstanceDescriptor` / `RequestAdapterOptionsLUID` (te typy są w C++ API Dawna). Shadery D3D kompiluje FXC (przełącznik `use_dxc` wyłączony: DXC nie ma w Windows).
- **Bufory**: Upload: kopia na procesorze z `MEM_WRITE_WATCH`; przed submitem idą strony zapisane od poprzedniego (`GetWriteWatch`). Readback: bufor `MapRead | CopyDst` (wypełniany kopiami), mapowany i kopiowany po zakończeniu submitu; kopie tekstura → bufor z wierszami niewyrównanymi do 256 B idą przez bufor pośredni i są rozpraszane na procesorze.
- **Zestawy zasobów** to zmienne rekordy. Układy grup i potoki powstają przy pierwszym rysowaniu z refleksji WGSL i z tego, co jest podpięte: typ próbkowania tekstury (głębia, 32-bitowy float bez filtrowania), rodzaj samplera; sampler z filtrowaniem przy teksturze bez filtrowania dostaje kopię bez filtrowania. Grupy wiązań są w pamięci podręcznej rekordu zestawu do jego następnej zmiany. Moduły i dane układu potoku są przez potok trzymane (renderer niszczy moduły zaraz po utworzeniu potoku).
- **Push constants**: `maxImmediateSize` to 64 B, a silnik wysyła do 128 B, więc blok push jest uniformem w grupie 0 z dynamicznym przesunięciem w pierścieniu (3 segmenty: 2 klatki w locie + listy natychmiastowe, po 4 MB).
- **Zasady użycia WebGPU, których Vulkan nie ma**, obsługuje backend: argumenty pośrednie z bufora zapisywanego jako storage są kopiowane (przed `dispatchIndirect`, a dla `drawIndirect` przed rozpoczęciem passa); wiązanie read-only bufora, który ten sam potok zapisuje, dostaje wariant modułu z `read_write`; nakładające się wiązania storage do zapisu w jednej grupie dostają osobne bufory-atrapy. W rendererze zmieniły się dwie rzeczy: prefiltr nieba czyta widok samego mipa 0 (nie widok mipów, które zapisuje), a chmury czytają harmoniki, które zapisują, przez własne wiązanie.
- **Polecenia**: bariery i układy obrazów nic nie robią; `updateBuffer` i `fillBuffer` z wartością ≠ 0 idą przez bufor pośredni i kopię (w kolejności listy); czyszczenia poza passem to passy z `loadOp = clear` (tekstury 3D przez `depthSlice`); `clearAttachments` (kafelki atlasu cieni) to trójkąt z głębią w wewnętrznym potoku. Znaczniki czasu grafu idą do `timestampWrites` sąsiedniego passa (lista jest indeksowana przed tłumaczeniem), więc obejmują jego pracę; D3D11 nie ma zapytań czasu.
- **Ograniczenia**: MSAA tylko 1 i 4 próbki (`Caps::msaaSampleCounts`), brak koloru obramowania samplera (`ClampToBorder` → `ClampToEdge`), `mipLodBias` pomijany; pula znaczników czasu ma najwyżej 4096 zapytań (limit `GPUQuerySet`, `Caps::maxTimestampQueries` = 4095 z zapasowym): graf renderowania nie powiększa puli ponad to, a passy ponad nią nie mają czasów (wcześniej pula 11965 zapytań była błędna i unieważniała każdy bufor poleceń z jej znacznikami).

## 8. Zmiany w publicznym API C++

Dla renderer features i rozszerzeń pisanych w C++ z surowym Vulkanem:

| Było | Jest |
|---|---|
| `VkCommandBuffer` w `RGContext::cmd`, `ExtensionShadowDraw::cmd`, `SceneRenderer::render`, `AppWindow::endFrame`, `EditorPackage::renderOffscreen` | `rhi::CommandList&` |
| `VkFormat` w `RGTextureDesc`, `RenderContext::createTexture`, stałe formatów `SceneRenderer` | `rhi::Format` |
| `VkImage` / `VkImageView` / `VkBuffer` z `RGContext` | `rhi::Texture` / `rhi::TextureView` / `rhi::Buffer` |
| `VkDescriptorSetLayout` / `VkDescriptorSet` w `ExtensionInit` / `ExtensionDraw` | `rhi::ResourceSetLayout` / `rhi::ResourceSet` |
| `VkPipeline` / `VkPipelineLayout` z `SceneRenderer` | `rhi::GraphicsPipeline` / `rhi::PipelineLayout` |
| `AppWindow::sceneTexture(VkImageView) -> VkDescriptorSet` | `AppWindow::uiTexture(rhi::TextureView) -> ImTextureID` |
| `VulkanContext` | `rhi::Device` (natywne uchwyty: `rhi::vulkan::native(device)`, tylko w miejscach Vulkan-only) |

Kod z surowym Vulkanem przenosi się mechanicznie (nazwy poleceń są te same). Przykłady w `Samples~/RendererFeatures` i strona pakietu dostają nową wersję.

## 9. Miejsca Vulkan-only

Stan po etapie 2: `grep -rE "vk[A-Z]|Vk[A-Z]|VK_[A-Z]"` po `packages`, `editor`, `runtime`, `core`, `tests` zwraca tylko:

| Plik | Dlaczego |
|---|---|
| `me.graphics/include/me/render/VulkanContext.h`, `src/VulkanContext.cpp`, `src/VulkanDevice.cpp`, `src/VmaImpl.cpp` | backend Vulkana (urządzenie, swapchain, VMA, tłumaczenie listy poleceń) |
| `me.graphics/src/AppWindow.cpp`, `include/me/render/AppWindow.h` (prywatne pole formatu swapchaina) | jedyne miejsce integracji Dear ImGui z backendem (`imgui_impl_vulkan`; UI nagrywane przez `CommandList::native`, tekstury UI przez `uiAddTexture` / `uiRemoveTexture`) |
| `me.graphics/include/me/rhi/CommandList.h` | tylko komentarz przy `native()` |

Renderer (`me.render.universal`), teren, woda, VFX, Shader Graph, UI gry, edytor (podglądy, miniatury, zrzuty ekranu), klient i testy nie wołają Vulkana. Nie ma dziś kodu oznaczonego jako Vulkan-only poza backendem; furtką dla takiego kodu jest `CommandList::native()` + natywne uchwyty `VulkanContext` (strona pakietu `me.graphics`).

## 10. Plan migracji

| Etap | Zakres | Zmiana zachowania |
|---|---|---|
| 0 | ten dokument, inwentaryzacja, `render_bench`, punkt odniesienia | brak |
| 1 | `VulkanContext` przyjmuje 1.2 z rozszerzeniami KHR; aliasy funkcji KHR; dokładny komunikat, czego brakuje; nie włącza nieużywanych funkcji | klient działa na Vulkanie 1.2 |
| 2 | RHI + backend Vulkan; wszystkie moduły na RHI; testy obrazem | brak (ten sam obraz, te same czasy) |
| 3 | Compat w backendzie Vulkana (`VkRenderPass`, klasyczne bariery, SPIR-V 1.3) i w rendererze (§5.1); `--tier`; profil Khronos | nowy poziom |
| 4 | pakiet `me.graphics.webgpu` (Dawn), Slang → WGSL, ImGui przez `imgui_impl_wgpu`; testy na D3D12 / D3D11 / Vulkan / WARP | nowy backend |
| 5 | łańcuch wyboru (§7), ustawienie projektu i gracza, nakładka F3, klienci Build And Run z wybranym API, build gry z Dawn tylko z pakietem | klient przechodzi na WebGPU, gdy Vulkan nie działa |
| 6 | próba Emscripten: renderer C++ w przeglądarce (§13.1), rozpoznanie web i mobile (§13.2, §13.3) | renderer stosuje limity Compat także do wartości domyślnych |
| 7 | pełne pomiary, testy obrazem wszystkich kombinacji, dwóch klientów na różnych API na jednym serwerze, podręcznik „Obsługiwany sprzęt i poziomy grafiki” | brak |

## 11. Pomiar

Program `render_bench` (`packages/me.render.universal/tests/RenderBench.cpp`): cztery stałe sceny w 1920×1080 (prosta; 6000 obiektów 49 siatek + 400 świateł, w tym 24 z cieniami; teren 1025² + ocean + chmury wolumetryczne + mgła wolumetryczna + GTAO + SSR; efekty VFX z projektu MultiShowcase), czas CPU nagrania klatki (`SceneRenderer::render`) i czas GPU każdego passa. Zapisuje też ostatnią klatkę każdej sceny (obrazy wzorcowe do testów obrazem). `--tier=compat` mierzy poziom Compat na tej samej karcie (ścieżkę 1.1: `ME_VULKAN_MAX_API=1.1`). Metoda i wyniki: [rhi-benchmark.md](rhi-benchmark.md).

## 12. Otwarte sprawy

- **Stabilny pomiar GPU na tej maszynie.** Karta zmienia taktowanie z obciążeniem (P0 1725 MHz ↔ P3 855 MHz przy lekkich scenach), więc czasy GPU tej samej sceny różnią się między przebiegami nawet 2×. Bez zablokowania taktowania (`nvidia-smi -lgc`, wymaga uprawnień administratora; ustawienie systemowe, którego nie zmieniam) cel ±2% GPU jest sprawdzalny tylko porównaniem A/B naprzemiennie w jednej sesji, z wieloma przebiegami. Propozycja: przed etapem 7 zablokować taktowanie na czas pomiaru.
- **Bindless / GPU-driven rendering jako funkcja Full.** Nie istnieje dziś (§2.2). Jeśli kiedyś będzie potrzebny (bardzo duże sceny), wejdzie jako osobny model danych tylko dla Full, z własnym wariantem shaderów.
- **Warstwy walidacji i Profiles** (rozwiązane w etapie 3): Vulkan SDK jest zainstalowany (`D:\Apps\VulkanSDK`, `VK_LAYER_PATH` na `Bin`). Etap 3 sprawdzony z walidacją na: Vulkanie 1.3 (Full), `ME_VULKAN_MAX_API=1.1` i warstwie Khronos Profiles z profilem `VP_LUNARG_desktop_baseline_2022` (Vulkan 1.1.139, bez dynamic rendering, synchronization2 i BDA). Polecenia w [rhi-benchmark.md](rhi-benchmark.md).
- **Istniejąca porażka `render_tests --gpu` (Full):** test GTAO przy krawędzi bryły (dziś `RenderTests.cpp:1167`; kontakt 0.176 przy 0.175 bez AO) nie przechodzi także na niezmienionym punkcie odniesienia (commit bc946cb), więc nie jest skutkiem tych prac. Na Compat ten test sprawdza, że GTAO nie działa. `build.bat test` nie uruchamia testów GPU.
- **Zestawy zasobów: brak rozróżnienia „pula pełna” / inny błąd.** `Device::allocateSet` zwraca pusty uchwyt w obu przypadkach. Kod z pulami per klatka tworzy najwyżej jedną nową pulę na próbę przydziału, a gdy przydział z nowej puli też się nie uda, zgłasza błąd (bez pętli). Wystarcza; gdyby był potrzebny powód, `allocateSet` może zwracać kod błędu.
- **`AppWindow` trzymał backend Vulkana przez wartość** (rozwiązane w etapie 4): API jest teraz za `WindowBackend` (§7.1), wybrane przy starcie.
- **Compat sprawdzony bez prawdziwej karty Vulkan 1.1.** Testy idą na RTX 3070 widzianej jako 1.1 (`ME_VULKAN_MAX_API`, warstwa Profiles). Sterowniki starych kart mogą mieć własne błędy (np. w `VkRenderPass` z `initialLayout == finalLayout`). Propozycja: uruchomić `render_tests --gpu --validation` na komputerze ze starszą kartą (Intel HD 4000–5000, GeForce 600–700) przed wydaniem.
- **Gry zbudowane przed etapem 3** mają w `shaders/` tylko warianty Full i skompilowane grafy bez sekcji Compat: na urządzeniu Compat nie wystartują (brak `.compat.spv`) albo nie narysują materiałów. Wystarczy zbudować grę ponownie. Projekty w edytorze odświeżają się same (biblioteka shaderów jest nowsza od skompilowanych grafów i efektów, więc edytor kompiluje je ponownie).
- **Renderer features z C# nie deklarują poziomu.** Zawsze `Compat` (rysują materiałami i siatkami, więc działają wszędzie). Jeśli kiedyś feature z C# będzie potrzebował czegoś tylko z Full, dojdzie atrybut na klasie.
- **Ostrzeżenia walidacji o nieużytych wyjściach** (`Output ... Location 12 / 7 / 8 ... no corresponding Input`) dotyczą par vertex/fragment, w których fragment nie czyta wszystkich wyjść (materiały, efekty). Są na Full i na Compat od początku; to ostrzeżenia wydajności, nie błędy.
- **Nazwa sterownika na Vulkanie 1.1.** `Caps::driver` pochodzi z `VkPhysicalDeviceDriverProperties` (rdzeń 1.2), więc na urządzeniu 1.1 jest pusta (log i `render_bench` pokazują sam numer API). Można ją czytać z `VK_KHR_driver_properties`, gdy urządzenie ma to rozszerzenie; tylko informacyjne.
- **WebGPU: koszt CPU tłumaczenia przy VFX.** Scena `vfx` kosztuje na WebGPU ok. 1,5 ms CPU wobec 0,44 ms na Vulkanie Compat (symulacja to setki małych dispatchy: każdy `dispatchIndirect` kończy pass compute, bo argumenty trzeba skopiować, a grupy wiązań są wyszukiwane przy każdej zmianie zestawu). Do zrobienia, gdy WebGPU stanie się ścieżką, na której gra długo działa: argumenty pośrednie kopiowane zbiorczo przed passem tam, gdzie nie zależą od dispatchy w nim, tablica grup wiązań zamiast wyszukiwania liniowego.
- **WebGPU: zgodność z układem pól Dawna.** `DawnInstanceDescriptor` i `RequestAdapterOptionsLUID` to struktury C++ Dawna, a backend podaje je jako struktury C o tym samym układzie. Przy zmianie wersji Dawna trzeba sprawdzić `dawn/native/DawnNative.h` i `D3DBackend.h` (test: `webgpu_tests` musi znaleźć D3D11, Vulkan i WARP).
- **WebGPU: Upload bez `MEM_WRITE_WATCH`** (poza Windows, np. Emscripten) wysyła przed każdym submitem cały bufor. Na innych platformach trzeba śledzić zapisy jawnie (`Device::flush` wszędzie, gdzie renderer pisze do mapowanej pamięci).
- **WebGPU: edytor** (rozstrzygnięte w etapie 5): edytor rysuje Vulkanem, a podgląd Compat i klienci Build And Run z wybranym API wystarczają do sprawdzania gry na WebGPU (§7). WebGPU jako zapas samego edytora (komputer twórcy bez Vulkana) wymagałby rejestracji backendu przed oknem, czyli ładowania pakietu przed otwarciem projektu, oraz WGSL dla podglądów edytora (miniatury, Shader Graph, VFX). Propozycja, jeśli będzie potrzebne: wbudować rejestrację backendu WebGPU w edytor (edytor zawsze ma Dawn), nie w pakiet projektu.
- **Wybór gracza czytany z `prefs.json` w C++.** Klient liczy położenie pliku tak samo jak `PrefsLocation` w C# (`runtime/client/main.cpp`, `playerPrefsFile`), bo okno powstaje przed skryptami. Zmiana miejsca Prefs w C# wymaga tej samej zmiany w kliencie. Propozycja na później: jedno miejsce (C++ podaje ścieżkę do C# przy starcie).
- **Ekran logowania a test dwóch klientów** (rozwiązane w etapie 7): test przeszedł na kopii MultiShowcase bez me.auth (rhi-benchmark.md, etap 7). Automatyczny test tego scenariusza na projekcie z logowaniem wymagałby trybu `dev` w buildzie testowym (`--allow-dev` na serwerze i cichego logowania `dev` po stronie klienta, którego dziś nie ma).
- **Full: CPU sceny vfx na granicy tolerancji.** Nagrywanie sceny z setkami małych dispatchy symulacji cząstek kosztuje +2,5% do +4,2% CPU wobec punktu odniesienia (0,40 → 0,41–0,42 ms; pozostałe sceny i GPU w tolerancji). Źródło: zapis poleceń do listy RHI i jej tłumaczenie (etap 2) zamiast bezpośrednich wywołań Vulkana. Propozycja: polecenie wsadowe RHI dla serii dispatchy symulacji jednego efektu (jedno polecenie z tablicą argumentów zamiast osobnych Bind + Push + Dispatch), sprawdzone pomiarem przy zablokowanym taktowaniu karty.
- **Przeglądarka: czekanie na GPU przez Asyncify.** Backend WebGPU czeka synchronicznie na przyszłości WebGPU (§13.1); w przeglądarce działa to tylko z `-sASYNCIFY`. Propozycja: `beginFrame` bez czekania i odczyty kończone callbackami (opis w §13.1), albo JSPI.
- **Przeglądarka: obejście emdawnwebgpu dla `timestampWrites`.** Pula zapytań ma jedno zapytanie więcej, a brakujący indeks passa trafia do niego (`completeTimestamps` w `WebGpuCommands.cpp`), bo emdawnwebgpu przekazuje „undefined” jako liczbę. Do usunięcia, gdy emdawnwebgpu będzie pomijać takie pole.
- **GTAO a WebGPU w przeglądarce.** `csGTAO` próbkuje teksturę, którą układ grupy oznacza jako bez filtrowania, samplerem z filtrowaniem z innej pary; desktopowy Dawn ma `float32-filterable`, a przeglądarka w próbie odrzuciła potok. Na Compat GTAO jest wyłączone, więc nie ma to dziś skutku. Gdyby GTAO miało działać na WebGPU, shader powinien czytać głębię przez `ME_LOAD` (bez samplera). Prawdopodobna przyczyna to ta sama, co w `csContactShadows` (wspólna funkcja próbkująca `meLoad`, §6), usunięta w `ME_LOAD`; w przeglądarce nie sprawdzone ponownie.

## 13. Platformy

### 13.1. Próba w przeglądarce (etap 6)

`packages/me.graphics.webgpu/web` (budowanie: `build.bat web`, wymaga emsdk i shaderów `.wgsl` z wcześniejszego builda). Renderer C++ zbudowany Emscriptenem 7.0.0 z emdawnwebgpu z tego samego wydania Dawna co backend desktopowy (`cmake/DependenciesWeb.cmake`). W próbie są: core (13 plików), `me.rendering`, format efektów VFX, RHI (z kontrolą obiektów `RhiDebug`, biblioteką potoków i przechwytywaniem klatki Frame Debuggera, bez jego powtórek i bez plików cache potoków) i graf renderowania, cały `SceneRenderer` na poziomie Compat i backend WebGPU bez zmian w architekturze. Lista plików w `web/CMakeLists.txt` jest osobna od buildu desktopowego, więc nowy plik, którego używa renderer albo RHI, trzeba tam dopisać (`build.bat web` kończy się wtedy błędem linkera). Nie ma C#, sieci, systemu pakietów, `WorldView` ani okna `AppWindow`. Okno i wejście daje port SDL3 Emscriptena, a obraz sceny idzie przez ImGui (`ImGui::Image`), jak w kliencie gry. Sceny `simple` i `many` z `render_bench`; `?bench` w adresie rysuje klatki bez czekania na odświeżenie ekranu, `?scene=many` wybiera scenę, a `window.meProbe` podaje czasy stronie.

Wyniki (Chromium 156, RTX 3070, canvas 1280×720, `?bench`, średnia z 30 klatek, 0 błędów WebGPU):

| scena | klatka | CPU: `SceneRenderer::render` | CPU: tłumaczenie na WebGPU | GPU (znaczniki czasu) |
|---|---|---|---|---|
| simple | 1.93 ms | 0.09 ms | 0.26 ms | 0.67 ms |
| many (6000 obiektów, 400 świateł) | 6.98 ms | 3.95 ms | 0.38 ms | 4.50 ms |

Rozmiar: `me_web_probe.wasm` 3.0 MB (1.05 MB po gzip), `.js` 232 KB, `.data` z 75 shaderami WGSL 0.5 MB (bez `--closure`).

Co trzeba było zmienić (zrobione, desktop bez zmian zachowania):

- powierzchnia z elementu `#canvas`, jeden adapter przeglądarki zamiast łańcucha D3D12 / D3D11 / Vulkan, bez przełączników Dawna (`DawnTogglesDescriptor`), bez `wgpuSurfacePresent` (przeglądarka pokazuje canvas po zakończeniu zadania klatki);
- tekstura canvasu brana w `endFrame`, po nagraniu i przetłumaczeniu klatki, nie w `beginFrame`: żyje tylko do końca zadania, w którym ją wzięto, a każde czekanie backendu (Asyncify) kończy zadanie. Cele widoku tworzone w klatce czyszczą się przez `immediate()`, więc tekstura z `beginFrame` była niszczona, a przeglądarka odrzucała całą pierwszą klatkę razem z tablicami nieba liczonymi raz (czarny obraz, 1 błąd WebGPU);
- `depthClearValue` zawsze skończone: przeglądarka odrzuca NaN, którym `webgpu.h` oznacza „bez wartości” (natywny Dawn go ignoruje, gdy głębia nie jest czyszczona);
- `timestampWrites` z obydwoma indeksami: emdawnwebgpu przekazuje „undefined” (`0xFFFFFFFF`) jako liczbę, więc brakująca strona trafia do zapasowego zapytania puli, którego nikt nie czyta;
- nazwa karty: przeglądarka jej nie podaje (prywatność), więc `Caps::adapterName` to producent i architektura (np. `nvidia ampere`);
- błąd ogólny znaleziony przez próbę: `SceneRenderer` stosował ograniczenia poziomu Compat dopiero w `setQuality()` / `setShadowSettings()`, więc kod, który ich nie wołał, dostawał na Compat domyślną jakość z GTAO. Teraz `init()` ogranicza też wartości domyślne. Przeglądarka to wykryła, bo odrzuciła potok `csGTAO` (otwarta sprawa niżej).

Założenia RHI i Compat sprawdzone pod kątem przeglądarki:

- **Wątki.** Renderer i backend nie tworzą wątków; próba działa bez `-pthread` (bez `SharedArrayBuffer` i nagłówków COOP / COEP). Wątki potoków biblioteki RHI (`PipelineLibrary.cpp`) w buildzie bez pthreads nie powstają: zadanie wykonuje się w miejscu zlecenia (backend WebGPU w przeglądarce i tak żadnego nie zleca). Nic nie blokuje.
- **Czekanie na GPU.** Backend czeka synchronicznie (`wgpuInstanceWaitAny`): na adapter i urządzenie, w `beginFrame` na klatkę sprzed dwóch, na odczyty (bufory Readback, znaczniki czasu), w `immediate()` i `waitIdle()`. W przeglądarce to działa tylko z `-sASYNCIFY` (próba go używa), co kosztuje rozmiar i narzut każdego czekania. To jedyne założenie, które trzeba zmienić przed grą w przeglądarce: `beginFrame` sprawdza zakończenie klatki bez czekania (przyszłości WebGPU z callbackiem `AllowProcessEvents`, a gdy klatka nie jest gotowa, pętla oddaje sterowanie przeglądarce), odczyty i znaczniki czasu są gotowe, gdy przyjdzie ich callback (renderer już dziś bierze je z opóźnieniem 2 klatek), a `immediate()` zostaje na czas ładowania. Alternatywa bez przebudowy: JSPI zamiast Asyncify, gdy będzie w przeglądarkach, na które gra celuje. Szacunek: kilka dni w backendzie, bez zmian w rendererze.
- **Mapowanie buforów.** RHI daje stale zmapowane bufory Upload; backend trzyma ich kopię w pamięci wasm. Bez `MEM_WRITE_WATCH` (tylko Windows) wysyła przed submitem cały bufor, co przy dużych buforach Upload jest drogie. Wymaga to jawnego `Device::flush` po zapisie w rendererze (otwarta sprawa z etapu 4); działa już teraz, tylko wolniej.
- **Ładowanie plików.** Renderer czyta shadery przez `std::ifstream`; w próbie leżą w systemie plików Emscriptena (`--preload-file`). Gra potrzebuje asynchronicznego pobierania assetów: `AssetDatabase` czyta dziś synchronicznie z dysku, więc w przeglądarce assety mapy muszą być pobrane (fetch, pamięć podręczna w OPFS albo IndexedDB), zanim mapa się załaduje.
- **Rozmiar.** 1 MB wasm po kompresji za cały renderer; nie blokuje.

### 13.2. Co jeszcze do gry w przeglądarce

| Część | Co | Szacunek |
|---|---|---|
| Backend: czekanie | jak wyżej, bez Asyncify | dni |
| Klient C# | Gameplay C# jest dziś hostowany przez `me.scripting.dotnet` (hostfxr, CoreCLR). W przeglądarce .NET działa jako WebAssembly (Mono, `browser-wasm`); silnik C++ trzeba zlinkować w ten sam moduł (natywne biblioteki .NET dla wasm), a interfejs `NativeApi` przenieść z wskaźników funkcji CoreCLR na wywołania w obrębie modułu. Bez JIT, więc kod gry kompilowany AOT. | tygodnie do miesięcy, największa część |
| Sieć | ENet / UDP nie istnieje w przeglądarce. Transport klienta przez WebTransport (datagramy, najbliżej obecnego modelu kanałów niezawodnych i zawodnych; serwer potrzebuje HTTP/3) albo WebSocket (TCP, prostszy, opóźnienia przy stratach). `me.net` ma transport za interfejsem (`EnetTransport`), więc to nowa implementacja po obu stronach. | tygodnie |
| Assety | pobieranie po HTTP, pamięć podręczna, kompresja tekstur zależna od urządzenia (BC na desktopie; ASTC / ETC2 na mobilnych przeglądarkach) | tygodnie |
| Okno, wejście | port SDL3 działa (próba) | dni (pełny ekran, blokada kursora, gamepad) |
| Dźwięk | `me.audio` przez Web Audio (zależnie od biblioteki dźwięku) | do sprawdzenia |

### 13.3. Mobile

- **Android, Vulkan.** Większość urządzeń ma Vulkan 1.1, więc poziom Compat jest ścieżką główną. Full na urządzeniach z Vulkanem 1.3 i buffer device address (nowsze, wyższej klasy). Backend Vulkana obsługuje oba poziomy bez zmian. Brakuje: buildu (NDK, Gradle, SDL3 na Androidzie), obrotu ekranu (`preTransform` swapchainu), cyklu życia aplikacji (utrata powierzchni w tle) i hosta C# (.NET na Androidzie przez Mono z AOT). Szacunek: tygodnie na sam renderer, więcej z C# i siecią.
- **GPU kafelkowe** (praktycznie wszystkie mobilne). RenderGraph ma już jawne `load` / `store` każdego załącznika, a to jest najważniejsze: pass, który nie potrzebuje poprzedniej zawartości, ma `Clear` / `DontCare`, a głębia, której nikt potem nie czyta, `store = None`. Do zrobienia: przegląd passów pod tym kątem (dziś część zapisuje głębię „na wszelki wypadek”), załączniki tymczasowe (`VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT`, w RHI flaga tekstury „transient”), łączenie sąsiednich passów o tym samym rozmiarze w jeden render pass z subpassami albo `VK_KHR_dynamic_rendering_local_read` (np. nieprzezroczyste + przezroczyste + rozwiązanie MSAA). Na Compat mniej efektów pełnoekranowych (już jest) to też mniej przepustowości.
- **iOS.** Nie ma natywnego Vulkana; drogi: WebGPU przez Dawn z backendem Metal (ten sam backend WebGPU silnika, poziom Compat; Dawn buduje się na iOS) albo MoltenVK (Vulkan na Metalu; Full wymagałby funkcji, których MoltenVK nie ma w całości). Rekomendacja: Dawn, bo ten sam kod co przeglądarka i Windows bez Vulkana. C# na iOS tylko AOT (bez JIT i bez hostfxr), czyli ten sam problem co w przeglądarce.
