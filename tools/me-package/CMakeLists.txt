# me-package: signing keys, signing and checking packages, release archives and registry entries
# (docs/design/package-registry.md). Needs only the core, so it is built for the dedicated server too.
add_executable(me-package main.cpp)
target_link_libraries(me-package PRIVATE me_core)
me_warnings(me-package)
