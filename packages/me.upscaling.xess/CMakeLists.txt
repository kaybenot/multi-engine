# Package me.upscaling.xess: Intel XeSS Super Resolution and Frame Generation (docs/design/upscaling.md). Only Intel's headers are here
# (third_party/xess, MIT); its library is a vendor file of the package, loaded at run time. Built on every desktop
# platform, so that its code is checked everywhere; it runs on Windows.
if(NOT ME_BUILD_GRAPHICS)
    return()
endif()

me_add_package(
    TARGET me_upscaling_xess
    SOURCES src/XessLibrary.cpp src/XessUpscaler.cpp src/XefgLibrary.cpp src/XessPresenter.cpp src/XessFrameGenerator.cpp src/XessPackage.cpp
    RUNTIME_FACTORY createXessPackage)
if(TARGET me_upscaling_xess)
    target_include_directories(me_upscaling_xess SYSTEM PRIVATE third_party/xess)
endif()

# Without a graphics card: the manifest fits the code.
if(ME_BUILD_TESTS)
    add_executable(xess_tests tests/XessTests.cpp)
    target_include_directories(xess_tests PRIVATE src)
    target_include_directories(xess_tests SYSTEM PRIVATE third_party/xess)
    target_compile_definitions(xess_tests PRIVATE ME_PACKAGE_FOLDER="${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(xess_tests PRIVATE me_upscaling_xess)
    me_warnings(xess_tests)
    add_test(NAME xess_tests COMMAND xess_tests)
endif()
