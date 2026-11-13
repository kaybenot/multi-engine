# Package me.render.universal: the default render pipeline (me_render). Only the game client
# and the editor have it - the dedicated server never does.
if(NOT ME_BUILD_GRAPHICS)
    return()
endif()

me_add_package(
    TARGET me_render
    SOURCES
        src/SceneRenderer.cpp
        src/ClusteredForward.cpp
        src/Shadows.cpp
        src/WorldView.cpp
        src/RendererFeatures.cpp
        src/ManagedFeatures.cpp
        src/PostProcess.cpp
        src/Sky.cpp
        src/Fog.cpp
        src/Clouds.cpp
        src/Water.cpp
        src/Terrain.cpp
        src/ScreenEffects.cpp
        src/Vfx.cpp)

# --- shaders -> one SPIR-V file per entry point: the grid (scene.slang) and the default
# material (default.slang, built on the shader library in shaders/lib that shader graphs use too)
file(GLOB _shader_lib CONFIGURE_DEPENDS ${ME_SHADER_LIB_DIR}/*.slang)
set(_spv_outputs)
foreach(entry scene:gridVS:vertex scene:gridPS:fragment default:vsMain:vertex default:psMain:fragment
              fullscreen:vsFullscreen:vertex fullscreen:psCopy:fragment fullscreen:psGrayscale:fragment
              fullscreen:psInvert:fragment fullscreen:psSepia:fragment fullscreen:psVignette:fragment
              skinning:csSkin:compute
              post:csHistogram:compute post:csExposure:compute post:csBloomDown:compute post:csBloomUp:compute
              post:csLut:compute post:vsPost:vertex post:psUber:fragment post:psEncode:fragment
              post:psFxaa:fragment post:psSmaaEdges:fragment post:psSmaaWeights:fragment post:psSmaaBlend:fragment
              taa:csCameraMotion:compute taa:csTaa:compute motion:vsMotion:vertex motion:psMotion:fragment
              sky:csTransmittance:compute sky:csMultiScattering:compute sky:csSkyView:compute
              sky:vsSky:vertex sky:psSky:fragment sky:psAerialPerspective:fragment
              skycube:csSkyFaces:compute skycube:csSkyPrefilter:compute skycube:csSkyHarmonics:compute
              skycube:csAerialPerspective:compute
              fog:csInject:compute fog:csIntegrate:compute fogapply:vsFog:vertex fogapply:psFog:fragment
              cloudnoise:csShapeNoise:compute cloudnoise:csDetailNoise:compute
              clouds:csClouds:compute clouds:csCloudShadows:compute clouds:csCloudAmbient:compute clouds:vsClouds:vertex clouds:psClouds:fragment
              waterfft:csWaterRows:compute waterfft:csWaterColumns:compute waterfft:csWaterNormals:compute
              water:vsWater:vertex water:psWater:fragment water:vsUnderwater:vertex water:psUnderwater:fragment
              terrain:vsTerrain:vertex terrain:psTerrain:fragment terrain:psTerrainPrepass:fragment terrain:psTerrainShadow:fragment
              prepass:psPrepass:fragment screenfx:csGTAO:compute screenfx:csAOBlur:compute screenfx:csSSR:compute
              screenfx:psDepthOfField:fragment screenfx:psMotionBlur:fragment
              msaa:psResolvePrepass:fragment msaa:psFarDepth:fragment msaa:psResolve:fragment
              vfx:csReset:compute vfx:csBegin:compute vfx:csEventArgs:compute vfx:csFinalize:compute
              vfx:csSortKeys:compute vfx:csBitonicStep:compute vfx:csLightBin:compute)
    string(REPLACE ":" ";" _parts ${entry})
    list(GET _parts 0 _file)
    list(GET _parts 1 _entry)
    list(GET _parts 2 _stage)
    set(_src ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${_file}.slang)
    set(_out ${ME_SHADER_OUTPUT_DIR}/${_file}.${_entry}.spv)
    add_custom_command(
        OUTPUT ${_out}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${ME_SHADER_OUTPUT_DIR}
        COMMAND ${ME_SLANGC} ${_src} -I ${ME_SHADER_LIB_DIR} -target spirv -fvk-use-entrypoint-name -entry ${_entry} -stage ${_stage} -o ${_out}
        DEPENDS ${_src} ${_shader_lib}
        COMMENT "slangc ${_file}.slang (${_entry})"
        VERBATIM)
    list(APPEND _spv_outputs ${_out})
endforeach()
add_custom_target(me_shaders DEPENDS ${_spv_outputs})
add_dependencies(me_render me_shaders)

# CPU parts of the renderer that need no GPU (shadow planning)
if(ME_BUILD_TESTS)
    add_executable(render_tests tests/RenderTests.cpp)
    target_include_directories(render_tests PRIVATE src)
    target_link_libraries(render_tests PRIVATE me_render)
    target_compile_definitions(render_tests PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")
    add_dependencies(render_tests me_shaders)
    me_warnings(render_tests)
    add_test(NAME render_tests COMMAND render_tests)
endif()

