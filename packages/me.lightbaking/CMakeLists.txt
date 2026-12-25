# Package me.lightbaking: the scene of a map as light travels through it, for whatever bakes light (docs/design/light-baking.md).
if(NOT ME_BUILD_GRAPHICS)
    return()
endif()

me_add_package(
    TARGET me_lightbaking
    SOURCES src/BakeScene.cpp src/LightBakingPackage.cpp
    RUNTIME_FACTORY createLightBakingPackage)

if(ME_BUILD_TESTS)
    add_executable(lightbaking_tests tests/BakeSceneTests.cpp)
    target_link_libraries(lightbaking_tests PRIVATE me_lightbaking me_terrain)
    target_compile_definitions(lightbaking_tests PRIVATE ME_SHADER_DIR="${ME_SHADER_OUTPUT_DIR}")
    me_warnings(lightbaking_tests)
    add_test(NAME lightbaking_tests COMMAND lightbaking_tests)
endif()
