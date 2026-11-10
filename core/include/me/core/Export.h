#pragma once
// Symbol visibility for the engine's shared libraries.
//
// The core (me_core) and every package are shared libraries (.dll / .so). Their functions and
// classes are exported automatically (CMake WINDOWS_EXPORT_ALL_SYMBOLS on Windows, default
// visibility on Linux), so ordinary code needs no annotations. Two things still do:
//
//  - ME_EXPORT: C entry points a library must export by name (mePackageEntry, ...).
//  - Global variables shared between libraries. Windows does not export data automatically,
//    so the engine keeps no mutable globals in headers: state lives behind functions
//    (Foo::instance(), sink()), which works everywhere. Follow the same rule in packages.
#if defined(_WIN32)
#define ME_EXPORT __declspec(dllexport)
#else
#define ME_EXPORT __attribute__((visibility("default")))
#endif
