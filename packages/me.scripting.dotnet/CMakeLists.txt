# Package me.scripting.dotnet: hosts .NET (hostfxr) and runs the game's C# code.
if(NOT ME_WITH_DOTNET)
    return()
endif()
me_add_package(
    TARGET me_scripting
    SOURCES src/DotNetHost.cpp src/ManagedModule.cpp src/ManagedAuth.cpp
    PRIVATE_LINK ${CMAKE_DL_LIBS})
target_compile_definitions(me_scripting PUBLIC ME_WITH_DOTNET=1)
