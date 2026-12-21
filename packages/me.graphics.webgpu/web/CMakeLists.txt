# The web probe of the renderer (docs/design/rhi.md §13.1): the C++ renderer (RHI, render graph, SceneRenderer at the
# Compat tier, the WebGPU backend) drawing two test scenes with the browser's WebGPU, without C#, networking or a game.
# A target of the web build (cmake/Web.cmake), added by the package's CMakeLists.txt:
#
#   build.bat web / ./build.sh web     ->  build/web/bin/me_web_probe.html (+ .js, .wasm, .data with the shaders)
#
# Serve the folder over http (e.g. python -m http.server -d build/web/bin) and open the page in a browser with WebGPU.
# ?cpu accepts a software adapter (SwiftShader: a browser without a graphics card), ?bench draws without waiting for
# the display, ?scene=many picks the large scene.
add_executable(me_web_probe WebProbe.cpp ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp ${imgui_SOURCE_DIR}/backends/imgui_impl_wgpu.cpp)
target_include_directories(me_web_probe PRIVATE ../src ${PROJECT_SOURCE_DIR}/packages/me.render.universal/src)
target_link_libraries(me_web_probe PRIVATE me_render me_graphics_webgpu me_graphics me_rendering me_imgui SDL3::SDL3)
target_compile_definitions(me_web_probe PRIVATE IMGUI_IMPL_WEBGPU_BACKEND_DAWN)
add_dependencies(me_web_probe me_shaders)
# ASYNCIFY: the backend waits for WebGPU futures (adapter, device, the frame two back, readbacks) with
# wgpuInstanceWaitAny, which in a browser needs the stack to be unwound to the event loop.
target_link_options(me_web_probe PRIVATE
    -sASYNCIFY=1 -sASYNCIFY_STACK_SIZE=65536 -sEXIT_RUNTIME=0
    --preload-file ${ME_SHADER_OUTPUT_DIR}@/shaders)
set_target_properties(me_web_probe PROPERTIES SUFFIX ".html")
me_warnings(me_web_probe)
