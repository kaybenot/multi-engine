# The C++ demo game exists only to test the engine without .NET (networking, replication,
# RPCs). Real games are written in C# in a game project.
add_library(me_native_demo STATIC native_demo/NativeDemo.cpp)
target_include_directories(me_native_demo PUBLIC native_demo)
target_link_libraries(me_native_demo PUBLIC me_engine)
me_warnings(me_native_demo)

add_executable(engine_tests engine_tests.cpp)
target_link_libraries(engine_tests PRIVATE me_engine me_native_demo me_physics me_profiler)
me_link_modules(engine_tests server)  # headless: the modules a dedicated server has
me_warnings(engine_tests)
add_test(NAME engine_tests COMMAND engine_tests)
