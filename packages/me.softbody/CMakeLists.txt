# Package me.softbody: cloth, ropes and jelly on the soft bodies of me.physics (me/physics/SoftBodies.h): the components,
# the systems that hold, pose and blow on them, and the vertices the renderer draws (me/rendering/DeformedMesh.h).
me_add_package(
    TARGET me_softbody
    SOURCES
        src/SoftBodyComponents.cpp
        src/SoftBodyModel.cpp
        src/SoftBodySystem.cpp
        src/SoftBodyExports.cpp
        src/SoftBodyPackage.cpp
    RUNTIME_FACTORY createSoftBodyPackage
    EDITOR_TARGET me_softbody_editor
    EDITOR_SOURCES editor/SoftBodyEditor.cpp
    EDITOR_FACTORY createSoftBodyEditor)

if(ME_BUILD_TESTS)
    add_executable(softbody_tests tests/SoftBodyTests.cpp)
    target_link_libraries(softbody_tests PRIVATE me_softbody)
    me_warnings(softbody_tests)
    add_test(NAME softbody_tests COMMAND softbody_tests)
endif()
