# A project package with an audio effect and an instrument in C++, built against the engine's SDK.
# The editor builds it (Package Manager > Build); by hand:
#   cmake -S Native -B build -DMultiEngine_DIR=<engine>/build/Release/sdk/cmake && cmake --build build
cmake_minimum_required(VERSION 3.20)
project(AudioGainPackage CXX)
find_package(MultiEngine REQUIRED)

# Reads ../package.json: the library is com.example.audiogain.dll, it links me.audio (a dependency of the package)
# and exports the entry point the engine looks for.
me_add_package(
    TARGET audiogain
    SOURCES src/GainPackage.cpp src/BellInstrument.cpp
    RUNTIME_FACTORY createAudioGainPackage)
