# Package me.upscaling.fsr: AMD FSR upscaling and frame generation (docs/design/upscaling.md). Only AMD's headers are here
# (third_party/fidelityfx, MIT); its libraries are the package's vendor files, loaded at run time. Built on every desktop
# platform, so that its code is checked everywhere; it runs on Windows.
if(NOT ME_BUILD_GRAPHICS)
    return()
endif()

me_add_package(
    TARGET me_upscaling_fsr
    SOURCES src/FsrLibrary.cpp src/FsrUpscaler.cpp src/FsrFrameGenerator.cpp src/FsrPresenter.cpp src/FsrPackage.cpp
    RUNTIME_FACTORY createFsrPackage)
if(TARGET me_upscaling_fsr)
    target_include_directories(me_upscaling_fsr SYSTEM PRIVATE third_party/fidelityfx)
endif()

# Without a graphics card: the manifest fits the code.
if(ME_BUILD_TESTS)
    add_executable(fsr_tests tests/FsrTests.cpp)
    target_include_directories(fsr_tests PRIVATE src)
    target_include_directories(fsr_tests SYSTEM PRIVATE third_party/fidelityfx)
    target_compile_definitions(fsr_tests PRIVATE ME_PACKAGE_FOLDER="${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(fsr_tests PRIVATE me_upscaling_fsr)
    me_warnings(fsr_tests)
    add_test(NAME fsr_tests COMMAND fsr_tests)
endif()
