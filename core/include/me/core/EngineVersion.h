#pragma once
// The engine's version and its package ABI version. In their own header (not me/core/Version.h, which every package
// includes through me/packages/Package.h) so that raising them rebuilds only the files that use them.
#include <cstdint>

namespace me {

// Version of the engine (core + the packages shipped with it).
inline constexpr const char* kEngineVersion = "0.6.0";

// Version of the binary interface between the core and package libraries. A package library
// built for another value is refused at load time (it must be rebuilt against this engine's
// SDK). Raised whenever a change breaks compiled packages: a changed class layout, a removed
// or changed virtual function, a changed entry point.
inline constexpr uint32_t kPackageAbiVersion = 25;  // 25: culling on the GPU keeps the order of drawing (SceneRenderer); 24: occlusion culling and local light shadows on the GPU (SceneRenderer, VisibilitySystem, ShadowView, ScreenEffects, RenderStats::occluded, LightingPath::splitsGBuffer, LightingPathFrame, rhi::Caps, rhi::CommandList::drawIndexedIndirectCount, RenderingSettings::occlusionCulling); 23: InputState with rumble, on-screen controls and the device used last; 22: reflections per sound and tiled probes (SpatialParams, AcousticBakeResult, AudioEventDesc, AudioSystem), EditorContext::sceneRegion; 21: cameras with a quality of their own (Camera::effects / renderScale, ClientFrame); 20: the mesh arena (SceneRenderer, GpuResources::MeshBuffers::firstVertex / firstIndex, RenderingSettings::meshArenaMB); 19: several people on one screen (ISessionControl, GameSession, PlaySession, ClientFrame::GameViewInput); 18: engine caps became settings (InputState with 16 gamepads and 32 touches, NetworkSettings, MapInstance, EventBus, transports); 17: the host of a local game (IInstanceHost::isHost, ServerHost::setHostConnection); 16: container nodes, flow ports and node-to-node edges on the NodeCanvas (CanvasNode, CanvasPort, CanvasNodeLayout, NodeCanvasHost, NodeCanvas: editor libraries of packages), the scene tool palette (EditorPackage::registerPaletteTools, SceneToolInput fields, EditorContext::scenePalette); 15: signed packages (PackageSettings::requireSigned, PackageRef::publicKey), lighting paths (SceneRenderer, PipelineCache); 14: TimelineView::frameRate (editor libraries of packages); 13: renderer extensions that simulate and draw effects (RendererExtension: beginView, recordSimulation, transparent draws, lights, EffectPlayer; ExtensionInit / ExtensionFrame / ExtensionDraw fields), particles moved from the renderer to me.vfx; 12: package caches on the AssetManager (AssetSlot, ActionLibrary, AnimationAssets, UiAssets, TerrainStore, NavMeshLibrary, AssetLoader::project), ComponentRegistry::stamp, the frame hooks and the split SceneRenderer; 11: world hosts and system phases (me/runtime), the job system, World storage (sparse pages, views); 10: packages in game builds (EditorPackage::buildContent), audio (AudioEmitter::playedAt, AcousticGeometry shapes); 9: animation editing (EditorContext::setScenePreview, EditorPackage::drawAssetInspectorExtras); 8: pipeline cache and warm-up (rhi::Device, RendererExtension::prewarm); 7: undo service (EditorContext::undo); 6: import on a worker (EditorPackage::importsOnWorker); 5: map instances

}  // namespace me
