# The C++ demo game exists only to test the engine without .NET (networking, replication,
# RPCs). Real games are written in C# in a game project.
add_library(me_native_demo STATIC native_demo/NativeDemo.cpp)
target_include_directories(me_native_demo PUBLIC native_demo)
target_link_libraries(me_native_demo PUBLIC me_core me_netcode)
me_warnings(me_native_demo)

if(ME_PLATFORM_WEB)
    # The web build's tests run in Node.js (cmake/Web.cmake): what does not depend on a window or the desktop.
    # The checks of the sources (dependencies, editor style) run in the desktop builds.
    add_executable(engine_tests engine_tests.cpp collider_tests.cpp)
    target_link_libraries(engine_tests PRIVATE me_core me_netcode me_rendering me_native_demo me_physics me_profiler)
    target_compile_definitions(engine_tests PRIVATE ME_PACKAGES_DIR="${PROJECT_SOURCE_DIR}/packages")
    foreach(t prefab_tests content_package_tests)
        add_executable(${t} ${t}.cpp)
        target_link_libraries(${t} PRIVATE me_core)
    endforeach()
    add_executable(realtime_tests realtime/RealtimeTests.cpp)
    target_link_libraries(realtime_tests PRIVATE me_core me_netcode me_physics me_actions me_interactions me_projectiles)
    target_compile_definitions(realtime_tests PRIVATE ME_PACKAGES_DIR="${PROJECT_SOURCE_DIR}/packages")
    add_executable(game_content_tests game_content_tests.cpp)
    target_link_libraries(game_content_tests PRIVATE me_core me_game_runtime)
    foreach(t engine_tests prefab_tests content_package_tests game_content_tests realtime_tests)
        me_link_packages(${t})
        me_web_node_executable(${t})
        me_warnings(${t})
        add_test(NAME ${t} COMMAND ${ME_WEB_NODE} ${ME_BIN_DIR}/${t}.js)
    endforeach()
    add_test(NAME audio_tests COMMAND ${ME_WEB_NODE} ${ME_BIN_DIR}/audio_tests.js)  # package me.audio
    add_test(NAME physics_tests COMMAND ${ME_WEB_NODE} ${ME_BIN_DIR}/physics_tests.js)  # package me.physics
    add_test(NAME path_joint_tests COMMAND ${ME_WEB_NODE} ${ME_BIN_DIR}/path_joint_tests.js)
    # Benchmarks are for a desktop; linking each into WebAssembly takes 10 to 20 seconds
    foreach(bench animation_bench audio_bench music_bench navigation_bench)
        if(TARGET ${bench})
            set_target_properties(${bench} PROPERTIES EXCLUDE_FROM_ALL ON)
        endif()
    endforeach()
    return()
endif()

# Package manifests against the code (dependency_tests.cpp): every header a package includes belongs to the core
# or to a package its package.json names. It runs at every build, so a new undeclared dependency fails the build;
# the violations known today are listed in dependency_exceptions.txt.
add_executable(dependency_tests dependency_tests.cpp)
target_link_libraries(dependency_tests PRIVATE nlohmann_json::nlohmann_json)
me_warnings(dependency_tests)
add_test(NAME dependency_tests COMMAND dependency_tests ${PROJECT_SOURCE_DIR})
add_custom_target(me_check_dependencies ALL
    COMMAND dependency_tests ${PROJECT_SOURCE_DIR}
    COMMENT "Package manifests against #include (tests/dependency_tests.cpp)"
    VERBATIM)

# The editor's style (editor_style_tests.cpp): colors typed in as IM_COL32 and raw ImGui buttons in editor code may
# not grow in number (tests/editor_style_baseline.txt). It runs at every build, like the dependency check.
add_executable(editor_style_tests editor_style_tests.cpp)
me_warnings(editor_style_tests)
add_test(NAME editor_style_tests COMMAND editor_style_tests ${PROJECT_SOURCE_DIR})
add_custom_target(me_check_editor_style ALL
    COMMAND editor_style_tests ${PROJECT_SOURCE_DIR}
    COMMENT "Editor style: typed-in colors and raw buttons (tests/editor_style_tests.cpp)"
    VERBATIM)

# Engine tests: the core, netcode, physics and the profiler as a dedicated server has them
# (packages found in packages/ and loaded from the build's bin folder, like the editor does).
add_executable(engine_tests engine_tests.cpp collider_tests.cpp)
target_link_libraries(engine_tests PRIVATE me_core me_netcode me_rendering me_native_demo me_physics me_profiler $<TARGET_NAME_IF_EXISTS:me_net_enet>
                                           $<$<PLATFORM_ID:Windows>:dbghelp>)
target_compile_definitions(engine_tests PRIVATE ME_PACKAGES_DIR="${PROJECT_SOURCE_DIR}/packages")
me_link_packages(engine_tests)
me_warnings(engine_tests)
add_test(NAME engine_tests COMMAND engine_tests)

# Prefab instances and nested prefabs (docs/design/nested-prefabs.md): the core only.
add_executable(prefab_tests prefab_tests.cpp)
target_link_libraries(prefab_tests PRIVATE me_core)
me_warnings(prefab_tests)
add_test(NAME prefab_tests COMMAND prefab_tests)

# Curves of keys (docs/design/curves.md): the type, JSON, fields of components in scenes and over the network.
add_executable(curve_tests curve_tests.cpp)
target_link_libraries(curve_tests PRIVATE me_core me_netcode)
target_compile_definitions(curve_tests PRIVATE ME_CURVE_SAMPLES="${CMAKE_CURRENT_SOURCE_DIR}/curves.json")
me_warnings(curve_tests)
add_test(NAME curve_tests COMMAND curve_tests)

# Curves in space (Spline): their kinds, handles, the component.
add_executable(spline_tests spline_tests.cpp)
target_link_libraries(spline_tests PRIVATE me_core me_netcode)
me_warnings(spline_tests)
add_test(NAME spline_tests COMMAND spline_tests)

# Content packages (.mepak) and the virtual file system (docs/design/content-packages.md): the core only.
add_executable(content_package_tests content_package_tests.cpp)
target_link_libraries(content_package_tests PRIVATE me_core)
me_warnings(content_package_tests)
add_test(NAME content_package_tests COMMAND content_package_tests)

# A game build's content put into packages, and what only one map uses (me/runtime/GameContent.h).
add_executable(game_content_tests game_content_tests.cpp)
target_link_libraries(game_content_tests PRIVATE me_core me_game_runtime)
me_warnings(game_content_tests)
add_test(NAME game_content_tests COMMAND game_content_tests)

# The server and the client of a game in a folder whose name no single code page of Windows can write: they start, and say
# in their log what is missing (here: the game)
if(ME_WITH_DOTNET)
    set(_game_programs $<TARGET_FILE:GameServer>)
    if(ME_BUILD_GRAPHICS)
        list(APPEND _game_programs $<TARGET_FILE:GameClient>)
    endif()
    add_test(NAME game_start_tests COMMAND ${CMAKE_COMMAND} "-DPROGRAMS=${_game_programs}" -DBIN_DIR=${ME_BIN_DIR}
        -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/game_start -P ${CMAKE_CURRENT_SOURCE_DIR}/game_start_tests.cmake)
endif()

# The package registry and signed packages (docs/design/package-registry.md): the core only.
add_executable(package_registry_tests package_registry_tests.cpp)
target_link_libraries(package_registry_tests PRIVATE me_core)
me_warnings(package_registry_tests)
add_test(NAME package_registry_tests COMMAND package_registry_tests)
# A package repository from a key to the archive for a release, with the tool publishers use
add_test(NAME package_tool_tests COMMAND ${CMAKE_COMMAND} -DME_PACKAGE=$<TARGET_FILE:me-package>
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/package_tool -P ${CMAKE_CURRENT_SOURCE_DIR}/package_tool_tests.cmake)

# Fast networked interactions (docs/design/realtime-interactions.md): scenario tests with a simulated network
# per client, and the benchmark (run it in Release).
add_executable(realtime_tests realtime/RealtimeTests.cpp)
target_link_libraries(realtime_tests PRIVATE me_core me_netcode me_physics me_actions me_interactions me_projectiles $<$<PLATFORM_ID:Windows>:dbghelp>)
target_compile_definitions(realtime_tests PRIVATE ME_PACKAGES_DIR="${PROJECT_SOURCE_DIR}/packages")
me_link_packages(realtime_tests)
me_warnings(realtime_tests)
add_test(NAME realtime_tests COMMAND realtime_tests)
# The entity/component store's benchmark (run it in Release; numbers in docs/design/ecs.md).
add_executable(ecs_bench ecs_bench.cpp)
target_link_libraries(ecs_bench PRIVATE me_core)
me_warnings(ecs_bench)

add_executable(realtime_bench realtime/RealtimeBench.cpp)
target_link_libraries(realtime_bench PRIVATE me_core me_netcode me_actions me_interactions me_projectiles)
target_compile_definitions(realtime_bench PRIVATE ME_PACKAGES_DIR="${PROJECT_SOURCE_DIR}/packages")
me_link_packages(realtime_bench)
me_warnings(realtime_bench)

# Accounts with .NET: package me.auth's C# behind the netcode (needs the engine's C#: bin/managed).
if(TARGET me_scripting)
    add_executable(managed_auth_tests managed_auth_tests.cpp)
    target_link_libraries(managed_auth_tests PRIVATE me_core me_netcode me_scripting)
    target_compile_definitions(managed_auth_tests PRIVATE ME_MANAGED_DIR="${PROJECT_SOURCE_DIR}/bin/managed")
    me_warnings(managed_auth_tests)
    add_test(NAME managed_auth_tests COMMAND managed_auth_tests)

    # The C# mirrors of the components of every package against the C++ ones (bin/managed too).
    add_executable(managed_components_tests managed_components_tests.cpp)
    target_link_libraries(managed_components_tests PRIVATE me_core me_netcode me_scripting)
    target_compile_definitions(managed_components_tests PRIVATE ME_MANAGED_DIR="${PROJECT_SOURCE_DIR}/bin/managed" ME_PACKAGES_DIR="${PROJECT_SOURCE_DIR}/packages")
    me_link_packages(managed_components_tests)
    me_warnings(managed_components_tests)
    add_test(NAME managed_components_tests COMMAND managed_components_tests)

    # Loading screens shown by C# (bin/managed too).
    add_executable(managed_loading_tests managed_loading_tests.cpp)
    target_link_libraries(managed_loading_tests PRIVATE me_core me_netcode me_scripting)
    target_compile_definitions(managed_loading_tests PRIVATE ME_MANAGED_DIR="${PROJECT_SOURCE_DIR}/bin/managed")
    me_warnings(managed_loading_tests)
    add_test(NAME managed_loading_tests COMMAND managed_loading_tests)
endif()

# The editor's tool registry and MCP server (no window needed).
if(TARGET me_editor)
    add_executable(editor_tools_tests editor_tools_tests.cpp)
    target_link_libraries(editor_tools_tests PRIVATE me_editor me_shadergraph_core)
    target_include_directories(editor_tools_tests PRIVATE ${PROJECT_SOURCE_DIR}/editor/src)
    target_compile_definitions(editor_tools_tests PRIVATE ME_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    me_warnings(editor_tools_tests)
    add_test(NAME editor_tools_tests COMMAND editor_tools_tests)
endif()

# What only "build.bat test" and "./build.sh test" run, because it needs more than this build folder (label "built": the
# C# test programs, which they build first, and the editor with a GPU and a desktop). They run the tests with ctest,
# several at a time: a test uses its own temporary folder, and a fixed port only in engine_tests, which runs by itself.
if(ME_WITH_DOTNET)
    add_test(NAME managed_tests COMMAND dotnet ${PROJECT_SOURCE_DIR}/bin/tests/Engine.Managed.Tests.dll)
    add_test(NAME account_service_tests COMMAND dotnet ${PROJECT_SOURCE_DIR}/bin/tests/AccountService/AccountService.Tests.dll)
    add_test(NAME tutorial_snippets COMMAND dotnet ${PROJECT_SOURCE_DIR}/bin/tests/TutorialSnippets/TutorialSnippets.dll ${PROJECT_SOURCE_DIR})
    set_tests_properties(managed_tests account_service_tests tutorial_snippets PROPERTIES LABELS built WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
    set_tests_properties(tutorial_snippets PROPERTIES COST 60)
    # the C# of me.steam against its stand-in of Steam's library
    if(TARGET fake_steam_api AND TARGET me_steam)
        set_property(TEST managed_tests APPEND PROPERTY ENVIRONMENT "ME_TEST_NATIVE=$<TARGET_FILE:me_steam>;ME_TEST_FAKE_STEAM=$<TARGET_FILE:fake_steam_api>")
    endif()
endif()
if(TARGET editor)
    # undo / redo of every window: the editor opens a new project in the temporary folder, changes a value in each window
    # and checks Ctrl+Z / Ctrl+Y; and the agent mode: the editor in the background (no window) driven through MCP
    # (docs/design/agent-mode.md)
    foreach(t undo agent)
        add_test(NAME editor_${t}_selftest COMMAND editor --self-test ${t} --report ${CMAKE_BINARY_DIR}/${t}-selftest.json)
        set_tests_properties(editor_${t}_selftest PROPERTIES LABELS built RESOURCE_LOCK editor WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
    endforeach()
    set_tests_properties(editor_undo_selftest PROPERTIES COST 200)
endif()
# The longest ones start first (a new build folder has no times yet)
if(TEST terrain_tests)
    set_tests_properties(terrain_tests PROPERTIES COST 100)
endif()
