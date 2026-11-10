# A project package with C++ code, built against the engine's SDK - no engine source needed.
# The editor builds it (Package Manager > Build); by hand:
#   cmake -S Native -B build -DMultiEngine_DIR=<engine>/build/Debug/sdk/cmake && cmake --build build
cmake_minimum_required(VERSION 3.20)
project(HelloPackage CXX)
find_package(MultiEngine REQUIRED)

# Reads ../package.json: the library is com.example.hello.dll, it links what the package depends on
# (MultiEngine::core, MultiEngine::me.netcode) and exports the entry point the engine looks for.
me_add_package(
    TARGET hello
    SOURCES src/HelloPackage.cpp
    RUNTIME_FACTORY createHelloPackage)
