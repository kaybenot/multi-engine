# Package me.upscaling.dlss: NVIDIA DLSS, DLSS Frame Generation and Reflex through Streamline (docs/design/upscaling.md). Only
# Streamline's headers are here (third_party/streamline, MIT); NVIDIA's libraries are the package's vendor files, loaded at
# run time. Built on every desktop platform, so that its code is checked everywhere; it runs on Windows.
if(NOT ME_BUILD_GRAPHICS)
    return()
endif()

me_add_package(
    TARGET me_upscaling_dlss
    SOURCES src/Streamline.cpp src/DlssUpscaler.cpp src/DlssFrameGenerator.cpp src/DlssPackage.cpp
    RUNTIME_FACTORY createDlssPackage)
if(TARGET me_upscaling_dlss)
    target_include_directories(me_upscaling_dlss SYSTEM PRIVATE third_party/streamline)
endif()

# Without a graphics card: the manifest fits the code.
if(ME_BUILD_TESTS)
    add_executable(dlss_tests tests/DlssTests.cpp)
    target_include_directories(dlss_tests PRIVATE src)
    target_include_directories(dlss_tests SYSTEM PRIVATE third_party/streamline)
    target_compile_definitions(dlss_tests PRIVATE ME_PACKAGE_FOLDER="${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(dlss_tests PRIVATE me_upscaling_dlss)
    me_warnings(dlss_tests)
    add_test(NAME dlss_tests COMMAND dlss_tests)
endif()
