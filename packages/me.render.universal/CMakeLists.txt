# Package me.render.universal: the default render pipeline (me_render). Only the game client
# and the editor have it - the dedicated server never does.
if(NOT ME_BUILD_GRAPHICS)
    return()
endif()

me_add_package(
    TARGET me_render
    SOURCES
        src/SceneRenderer.cpp
        src/SceneRendererInit.cpp
        src/SceneRendererPipelines.cpp
        src/LeanPipelines.cpp
        src/SceneRendererAssets.cpp
        src/SceneRendererTargets.cpp
        src/SceneRendererDraw.cpp
        src/SurfaceLights.cpp
        src/ProbeLights.cpp
        src/ProbeGrid.cpp
        src/SceneRendererShadows.cpp
        src/SceneRendererWarmup.cpp
        src/ShaderWarmup.cpp
        src/GameWarmup.cpp
        src/LoadingPicture.cpp
        src/ScreenArt.cpp
        src/StartScreen.cpp
        src/ClusteredForward.cpp
        src/Shadows.cpp
        src/WorldView.cpp
        src/GameFrame.cpp
        src/ClientFrame.cpp
        src/RendererFeatures.cpp
        src/ManagedFeatures.cpp
        src/PostProcess.cpp
        src/Sky.cpp
        src/ReflectionProbes.cpp
        src/ProbeSides.cpp
        src/Decals.cpp
        src/Fog.cpp
        src/Clouds.cpp
        src/LensLight.cpp
        src/ScreenEffects.cpp
        src/DepthOfField.cpp
        src/MotionBlur.cpp
        src/ScreenSpaceGI.cpp
        src/ProbeScreen.cpp
        src/RendererExtension.cpp
        src/LightingPath.cpp
        src/TexturePreview.cpp
        src/GpuDriven.cpp
        src/MeshArena.cpp
        src/SurfaceUv.cpp
        src/TextureTable.cpp
        src/Upscaler.cpp
        src/TextureUpload.cpp
        src/TextureStreamer.cpp
        src/TextureWants.cpp
        src/UiTexturePass.cpp
    EDITOR_TARGET me_render_editor
    EDITOR_SOURCES editor/ReflectionProbeEditor.cpp editor/DecalEditor.cpp
    EDITOR_FACTORY createRenderEditor)

# --- shaders -> one SPIR-V file per entry point: the grid (scene.slang) and the default
# material (default.slang, built on the shader library in shaders/lib that shader graphs use too).
# Packages drawing through renderer extensions compile their own (me_add_package_rendering).
me_add_shaders(me_shaders ${CMAKE_CURRENT_SOURCE_DIR}/shaders
    scene:gridVS:vertex scene:gridPS:fragment default:vsMain:vertex default:psMain:fragment default:psGBuffer:fragment
    defaultclip:vsMain:vertex defaultclip:psMain:fragment defaultclip:psShadow:fragment
    defaultemissive:vsMain:vertex defaultemissive:psMain:fragment
    error:vsMain:vertex error:psMain:fragment ghost:vsMain:vertex ghost:psMain:fragment
    fullscreen:vsFullscreen:vertex fullscreen:psCopy:fragment fullscreen:psGrayscale:fragment
    fullscreen:psInvert:fragment fullscreen:psSepia:fragment fullscreen:psVignette:fragment shadowdebug:psShadowDebug:fragment
    skinning:csSkin:compute skinning:csSkinShapes:compute lightclusters:csLightClusters:compute culling:csCull:compute culling:csCullLate:compute
    cullemit:csCullEmit:compute cullcompactmark:csCompactMark:compute cullcompact:csCompact:compute occlusion:csOcclusionPyramid:compute occlusion:csOcclusionPyramidMS:compute occlusion:csShadowPyramid:compute
    post:csHistogram:compute post:csExposure:compute post:csBloomDown:compute post:csBloomUp:compute
    post:csLut:compute post:vsPost:vertex post:psUber:fragment post:psEncode:fragment
    post:psFxaa:fragment post:psSmaaEdges:fragment post:psSmaaWeights:fragment post:psSmaaBlend:fragment
    taa:csCameraMotion:compute taa:csTaa:compute taa:csTaaShared:compute taa:csTaaGlow:compute motion:vsMotion:vertex motion:vsShapeMotion:vertex motion:psMotion:fragment
    sky:csTransmittance:compute sky:csMultiScattering:compute sky:csSkyView:compute
    sky:vsSky:vertex sky:psSky:fragment sky:psAerialPerspective:fragment
    skycube:csSkyFaces:compute skycube:csSkyPrefilter:compute skycube:csSkyHarmonics:compute
    skycube:csAerialPerspective:compute
    reflectionprobe:csProbeFace:compute reflectionprobe:csProbeMip:compute reflectionprobe:csProbePrefilter:compute
    decal:csDecalMap:compute decal:csDecalMip:compute
    fog:csInject:compute fog:csIntegrate:compute fogapply:vsFog:vertex fogapply:psFog:fragment
    cloudnoise:csShapeNoise:compute cloudnoise:csDetailNoise:compute
    clouds:csClouds:compute clouds:csCloudShadows:compute clouds:csCloudAmbient:compute clouds:vsClouds:vertex clouds:psClouds:fragment
    lens:csShaftMask:compute lens:csShaftBlur:compute lens:psShafts:fragment
    lens:csFlareVisibility:compute lens:vsFlare:vertex lens:psFlare:fragment lens:psFlareApply:fragment
    prepass:psPrepass:fragment surfacelight:psSurfaceLight:fragment surfacelight:csLightSources:compute screenfx:csGTAO:compute screenfx:csAOBlur:compute screenfx:csSSR:compute reflections:csReflections:compute reflections:csReflectionsFilter:compute smoothness:csKnownNormals:compute smoothness:csSmoothness:compute
    motionblur:csBlurVelocity:compute motionblur:csBlurSpread:compute motionblurapply:psMotionBlur:fragment
    dof:csDofPrepare:compute dof:csDofSpread:compute dof:csDofBokeh:compute dof:csDofGaussian:compute dofapply:psDepthOfField:fragment doffocus:csDofFocus:compute
    shadowfx:csDepthRange:compute shadowfx:csContactShadows:compute
    screenpyramid:csDepthPyramid0:compute screenpyramid:csDepthPyramid1:compute
    screenhistory:csColorHistory0:compute screenhistory:csColorHistory1:compute
    ssgi:csSsgiSurfaces:compute ssgi:csSsgiTrace:compute ssgi:csSsgiTemporal:compute ssgi:csSsgiFilter:compute ssgi:csSsgiStabilize:compute ssgi:csSsgiLedges:compute:full
    ssgivolume:csSsgiVolumeTiles:compute:full ssgivolume:csSsgiVolumeReduce:compute:full ssgivolume:csSsgiVolume:compute:full
    ssgimemory:csSsgiMemoryForget:compute:full probescreen:csProbeScreen:compute:full
    msaa:psResolvePrepass:fragment msaa:psResolveLights:fragment msaa:psFarDepth:fragment msaa:psResolve:fragment
    uitexture:vsUi:vertex uitexture:psUi:fragment uimask:vsUiMask:vertex uimask:psUiMask:fragment
    debugview:csViewArray:compute debugview:csViewArrayUint:compute debugview:csView3D:compute debugview:csViewMS:compute debugview:csDiffArray:compute)
add_dependencies(me_render me_shaders)

# CPU parts of the renderer that need no GPU (shadow planning). Not on the web: they need the desktop's packages
# (me.shadergraph) and slangc at run time.
if(ME_BUILD_TESTS AND NOT ME_PLATFORM_WEB)
    add_executable(render_tests tests/RenderTests.cpp)
    target_include_directories(render_tests PRIVATE src ${PROJECT_SOURCE_DIR}/packages/me.terrain/render ${PROJECT_SOURCE_DIR}/packages/me.vegetation/render ${PROJECT_SOURCE_DIR}/packages/me.water/render
                                                     ${PROJECT_SOURCE_DIR}/packages/me.vfx/render ${PROJECT_SOURCE_DIR}/packages/me.render.deferred/src
                                                     ${PROJECT_SOURCE_DIR}/editor/src)  # StandardLitGraph.h
    # the packages drawing through renderer extensions (water and effects have GPU tests here)
    # me_shadergraph_core: a shader graph made and compiled by the test (per-entity material values)
    target_link_libraries(render_tests PRIVATE me_render me_render_deferred me_terrain me_vegetation me_water me_vfx me_shadergraph_core me_mesh_unwrap me_texture_compression)
    target_compile_definitions(render_tests PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}" ME_TEST_SLANGC="${ME_SLANGC}"
                                                    ME_TEST_SHADER_LIB="${ME_SHADER_LIB_DIR}")
    add_dependencies(render_tests me_shaders)
    me_warnings(render_tests)
    add_test(NAME render_tests COMMAND render_tests)

    # Benchmark of the renderer (docs/design/rhi-benchmark.md): fixed scenes at 1920x1080, CPU and
    # GPU time per pass. Not a test (needs a GPU and takes a while): run it by hand.
    add_executable(render_bench tests/RenderBench.cpp)
    target_include_directories(render_bench PRIVATE src ${PROJECT_SOURCE_DIR}/packages/me.terrain/render ${PROJECT_SOURCE_DIR}/packages/me.water/render
                                                     ${PROJECT_SOURCE_DIR}/packages/me.vfx/render ${PROJECT_SOURCE_DIR}/packages/me.render.deferred/src
                                                     ${PROJECT_SOURCE_DIR}/editor/src)  # SurfaceGraphs.h
    target_link_libraries(render_bench PRIVATE me_render me_render_deferred me_terrain me_water me_vfx me_profiler me_shadergraph_core)
    target_compile_definitions(render_bench PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}" ME_TEST_SLANGC="${ME_SLANGC}"
                                                    ME_TEST_SHADER_LIB="${ME_SHADER_LIB_DIR}")
    # --live (package me.livelight, which comes after this one)
    target_link_libraries(render_bench PRIVATE $<TARGET_NAME_IF_EXISTS:me_livelight>)
    target_compile_definitions(render_bench PRIVATE $<$<TARGET_EXISTS:me_livelight>:ME_LIVE_LIGHT>)
    target_include_directories(render_bench PRIVATE ${PROJECT_SOURCE_DIR}/packages/me.livelight/render)
    add_dependencies(render_bench me_shaders)
    me_warnings(render_bench)
    # Screen-space GI against the path tracer in scenes that are hard for it (docs/design/ssgi.md, section 20). Run by hand
    # too. The packages it needs come after this one: only where they are part of the build.
    if(EXISTS ${PROJECT_SOURCE_DIR}/packages/me.raytracing)
        add_executable(ssgi_quality tests/SsgiQuality.cpp)
        target_include_directories(ssgi_quality PRIVATE src ${PROJECT_SOURCE_DIR}/packages/me.render.deferred/src ${PROJECT_SOURCE_DIR}/packages/me.livelight/render)
        target_link_libraries(ssgi_quality PRIVATE me_render me_render_deferred me_raytracing $<TARGET_NAME_IF_EXISTS:me_livelight>)
        target_compile_definitions(ssgi_quality PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}" $<$<TARGET_EXISTS:me_livelight>:ME_LIVE_LIGHT>)
        add_dependencies(ssgi_quality me_shaders)
        me_warnings(ssgi_quality)
    endif()
    # Frame Debugger coverage (docs/design/profiler-frame-debugger.md §5.8): every pass, resource and
    # pipeline of every effect readable by the debugger. Needs a GPU; build.bat test runs it.
    add_executable(frame_capture_tests tests/FrameCaptureTests.cpp)
    target_include_directories(frame_capture_tests PRIVATE src ${PROJECT_SOURCE_DIR}/packages/me.terrain/render ${PROJECT_SOURCE_DIR}/packages/me.water/render
                                                     ${PROJECT_SOURCE_DIR}/packages/me.vfx/render ${PROJECT_SOURCE_DIR}/packages/me.render.deferred/src)
    target_link_libraries(frame_capture_tests PRIVATE me_render me_render_deferred me_terrain me_water me_vfx)
    target_compile_definitions(frame_capture_tests PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")
    add_dependencies(frame_capture_tests me_shaders)
    me_warnings(frame_capture_tests)

    # The pipeline cache and the shader warm-up (docs/design/pipeline-cache.md): the cache file without
    # a GPU; with one, the cache between runs and the warm-up's coverage of render_bench's scenes.
    add_executable(pipeline_cache_tests tests/PipelineCacheTests.cpp)
    target_include_directories(pipeline_cache_tests PRIVATE src ${PROJECT_SOURCE_DIR}/packages/me.terrain/render ${PROJECT_SOURCE_DIR}/packages/me.water/render
                                                      ${PROJECT_SOURCE_DIR}/packages/me.vfx/render ${PROJECT_SOURCE_DIR}/packages/me.render.deferred/src)
    target_link_libraries(pipeline_cache_tests PRIVATE me_render me_render_deferred me_terrain me_water me_vfx)
    target_compile_definitions(pipeline_cache_tests PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")
    add_dependencies(pipeline_cache_tests me_shaders)
    add_test(NAME pipeline_cache_tests COMMAND pipeline_cache_tests)
    me_warnings(pipeline_cache_tests)

    # --rhi=webgpu: the WebGPU backend (package me.graphics.webgpu) when it is built
    if(TARGET me_graphics_webgpu)
        foreach(t render_tests render_bench frame_capture_tests pipeline_cache_tests)
            target_link_libraries(${t} PRIVATE me_graphics_webgpu)
            target_compile_definitions(${t} PRIVATE ME_WEBGPU_BACKEND)
        endforeach()
    endif()
endif()

