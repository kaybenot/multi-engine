if(NOT ME_WITH_DOTNET)
    return()
endif()
# C# scripting: hosts .NET (hostfxr, loaded at run time) and bridges the engine to the game's
# C# code. Needs nothing at build time; the .NET 8+ runtime at run time.
add_library(me_scripting STATIC src/DotNetHost.cpp src/ManagedModule.cpp)
target_include_directories(me_scripting PUBLIC include)
target_link_libraries(me_scripting PUBLIC me_engine ${CMAKE_DL_LIBS})
target_compile_definitions(me_scripting PUBLIC ME_WITH_DOTNET=1)
me_warnings(me_scripting)
me_register_module(RUNTIME_TARGET me_scripting)
