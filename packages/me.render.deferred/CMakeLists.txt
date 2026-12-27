# Package me.render.deferred: the render path Deferred of the Universal Render Pipeline, a lighting path
# (me/render/LightingPath.h) the renderer uses while this package is loaded (docs/design/deferred-rendering.md).
# Only the game client and the editor have it - the dedicated server never renders.
if(NOT ME_BUILD_GRAPHICS)
    return()
endif()

me_add_package(
    TARGET me_render_deferred
    SOURCES src/DeferredLighting.cpp src/DeferredPackage.cpp
    RUNTIME_FACTORY createDeferredPackage)

# the lighting pass (the G-buffer stages are the materials' own: psGBuffer, shaders/lib/me_gbuffer.slang)
me_add_shaders(me_render_deferred_shaders ${CMAKE_CURRENT_SOURCE_DIR}/shaders
    deferred:vsDeferred:vertex deferred:psDeferredLighting:fragment
    deferred:vsDeferredMsaa:vertex deferred:psDeferredLightingMsaa:fragment
    deferredleaves:psDeferredLighting:fragment deferredleaves:psDeferredLightingMsaa:fragment)
add_dependencies(me_render_deferred me_render_deferred_shaders)

# Without a GPU: the G-buffer packing, the lighting path's registration and choice, the render path setting.
if(ME_BUILD_TESTS)
    add_executable(deferred_tests tests/DeferredTests.cpp)
    target_include_directories(deferred_tests PRIVATE src)
    target_link_libraries(deferred_tests PRIVATE me_render_deferred)
    me_warnings(deferred_tests)
    add_test(NAME deferred_tests COMMAND deferred_tests)
endif()
