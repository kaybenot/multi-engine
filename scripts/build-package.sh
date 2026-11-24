#!/usr/bin/env bash
# Multi Engine - builds the native (C++) code of one package against the engine's SDK
# (the Linux counterpart of build-package.bat; same arguments):
#   build-package.sh <source> <build> <output> <Debug|Release> <sdk cmake folder>
set -euo pipefail
SRC="$1"; BLD="$2"; OUT="$3"; CONFIG="$4"; SDK="$5"
GEN=()
command -v ninja >/dev/null 2>&1 && GEN=(-G Ninja)
cmake -S "$SRC" -B "$BLD" "${GEN[@]}" -DCMAKE_BUILD_TYPE="$CONFIG" -DMultiEngine_DIR="$SDK" -DME_BIN_DIR="$OUT" -DME_LIB_DIR="$BLD/lib"
cmake --build "$BLD" --config "$CONFIG"
