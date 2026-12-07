#!/bin/sh
# sh clang-launcher.sh CLANG COMPILER ARGS...: run a compile rule with CLANG in place of the build's own C
# compiler. The register VM's executor needs clang; the app's build may use another compiler for
# everything else (C_COMPILER_LAUNCHER of the engine library, desktop/CMakeLists.txt).
clang=$1
shift 2
exec "$clang" "$@"
