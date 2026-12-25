# Copyright (c) Ammar Ahmed.
#
# This source code is licensed under the MIT license found in the
# LICENSE file in the root directory of this source tree.
#
# Defines the `quickjs` static library.
#
# It compiles engine/quickjs-ng, the submodule: our fork of quickjs-ng (branch develop; see engine/README.md). The same directory ships
# in the npm package.
#
# Upstream's own CMakeLists is deliberately not used: it also declares qjs,
# qjsc and api-test, none of which link for Android or iOS, and we want direct
# control over the compile flags. The source list below mirrors upstream's
# `qjs_sources`; keep it in sync when bumping the submodule.

# The experimental register VM (`QJS_REGVM=1`), off by default.
#
# One binary contains one VM, so this is a build-wide fork rather than a runtime
# switch: build one variant per build directory, from this same source tree.
#
#   cmake -B build            # stack VM (default)
#   cmake -B build-regvm -DQJS_REGVM=ON   # register VM
#
# When OFF the flag defines nothing at all, so the compile command line -- and
# therefore the objects and binaries -- are exactly what they were before this
# option existed; adding a `QJS_REGVM=0` define in the off case would put the
# flag into every compile line for no benefit. The engine's `#if QJS_REGVM`
# reads an undefined macro as 0.
option(QJS_REGVM "Build the experimental register VM engine" OFF)

set(QUICKJS_DIR "${CMAKE_CURRENT_LIST_DIR}/../engine/quickjs-ng")

if(NOT EXISTS "${QUICKJS_DIR}/quickjs.c")
  message(FATAL_ERROR
    "${QUICKJS_DIR} is missing.\n"
    "Run: git submodule update --init --recursive")
endif()

# How the engine is built beyond its VM: compiled code, WebAssembly, switches of
# the sources. An app's options as one line (`native` of scripts/app-config.js),
# for a host build for example:
#   -DQJS_REGVM=ON "-DRNQJS_ENGINE_OPTIONS=JIT=true|JIT_BASELINE=true"
set(RNQJS_ENGINE_OPTIONS "" CACHE STRING "Engine options, KEY=VALUE separated by |")
set(RNQJS_APP_ROOT "" CACHE PATH "The app, whose package.json has the options")
include("${CMAKE_CURRENT_LIST_DIR}/quickjs-jit.cmake")
rnqjs_engine_plan(OPTIONS "${RNQJS_ENGINE_OPTIONS}" APP_ROOT "${RNQJS_APP_ROOT}"
  OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/rnqjs-aot")
if((RNQJS_PLAN_COMPILER OR RNQJS_PLAN_AHEAD) AND NOT QJS_REGVM)
  message(FATAL_ERROR "Compiled code and WebAssembly need QJS_REGVM=ON")
endif()
if(NOT RNQJS_PLAN_DEBUGGER)
  set(QUICKJS_ENABLE_DEBUGGER OFF)
endif()

add_library(quickjs STATIC
  "${QUICKJS_DIR}/quickjs.c"
  "${QUICKJS_DIR}/libregexp.c"
  "${QUICKJS_DIR}/libunicode.c"
  "${QUICKJS_DIR}/dtoa.c"
)

target_include_directories(quickjs PUBLIC "${QUICKJS_DIR}")
target_compile_definitions(quickjs PRIVATE _GNU_SOURCE)

if(QJS_REGVM)
  option(QJS_REGVM_MOBILE "Accept the register VM in an Android or iOS build" OFF)
  # Production packaging stays on the stack VM for now. Failing here is the
  # point: a register-VM Android or iOS artifact would be unusable if it were
  # shipped by accident, because its bytecode is not loadable by the shipping
  # engine and vice versa.
  if((ANDROID OR CMAKE_SYSTEM_NAME STREQUAL "iOS") AND NOT QJS_REGVM_MOBILE)
    message(FATAL_ERROR
      "QJS_REGVM=ON is not supported for Android or iOS yet.\n"
      "Production builds are stack-only for now; host builds may set "
      "QJS_REGVM=ON freely. To try it anyway set QJS_REGVM_MOBILE=ON "
      "(for an app: the environment variable RNQJS_REGISTER_VM_MOBILE=1).")
  endif()
  # The register VM's executor is written for clang: it relies on
  # `__attribute__((always_inline))` being honoured across translation-unit
  # boundaries and on statement expressions. GCC rejects the AOT build outright
  # (implicit declarations inside the interpreter), so the failure would appear
  # as a wall of errors in the engine rather than as a configure refusal.
  if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    message(FATAL_ERROR
      "QJS_REGVM=ON requires clang (found GNU ${CMAKE_C_COMPILER_VERSION}). "
      "Configure with -DCMAKE_C_COMPILER=clang.")
  endif()
  target_compile_definitions(quickjs PUBLIC QJS_REGVM=1)

  # The register VM runs on its threaded handlers. The record call path is on by
  # default in a Clang register build (see `engine/quickjs-ng/quickjs.c`).
  option(QJS_REGVM_RECORD "Record call path for the register VM" ON)
  if(NOT QJS_REGVM_RECORD)
    target_compile_definitions(quickjs PUBLIC QJS_REGVM_RECORD=0)
  endif()

  # Every handler keeps its own dispatch jump, which the processor predicts by
  # its address: merged tails would share one. A handler starts a 32-byte block
  # of its own, so that its speed does not depend on what is linked before it.
  if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    set_property(SOURCE "${QUICKJS_DIR}/quickjs.c" APPEND PROPERTY
      COMPILE_OPTIONS "-mllvm" "-enable-tail-merge=false" "-falign-functions=32")
  endif()
endif()

# One 64-bit word per value (`QJS_NAN_BOXING64=1`) instead of a 16-byte struct.
# It changes quickjs.h, so the definition is public. On by default in a 64-bit
# register-VM build. Compiled code needs it.
set(_qjs_nb64 OFF)
if(QJS_REGVM AND CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(_qjs_nb64 ON)
endif()
option(QJS_NAN_BOXING64 "Hold a JavaScript value in one 64-bit word" ${_qjs_nb64})
if(QJS_NAN_BOXING64)
  target_compile_definitions(quickjs PUBLIC QJS_NAN_BOXING64=1)
endif()

# Lazy JSON parsing was removed (engine patch 0600): JSON.parse is always
# eager, and RNQJS_JSON_LAZY_DEFAULT is no longer read.

# The maths functions are in libSystem on Apple and in a separate libm
# elsewhere, so a macOS host build links clean while Linux fails at the link
# step on round, floor, pow and friends. Detected rather than assumed, the way
# quickjs-ng's own CMakeLists does it.
find_library(QUICKJS_M_LIBRARY m)
if(QUICKJS_M_LIBRARY)
  target_link_libraries(quickjs PUBLIC m)
endif()

find_package(Threads)
target_link_libraries(quickjs PUBLIC ${CMAKE_DL_LIBS} ${CMAKE_THREAD_LIBS_INIT})

# The debugger interface added by engine/patches/0003. It costs nothing at
# runtime with no trace handler installed, because the per-statement traps are
# emitted at parse time only when there is one. PUBLIC because embedders
# calling the JS_* debugger entry points must see the value the engine was
# built with.
option(QUICKJS_ENABLE_DEBUGGER "Compile in the engine-level debugger interface" ON)
if(QUICKJS_ENABLE_DEBUGGER)
  target_compile_definitions(quickjs PUBLIC JS_ENABLE_DEBUGGER=1)
else()
  target_compile_definitions(quickjs PUBLIC JS_ENABLE_DEBUGGER=0)
endif()

# "aot", "jit", "wasm" and "engine" of the app's options.
rnqjs_engine_apply(quickjs)

# The GC stress mode (engine/patches/0619), for test configures only: forced
# young collections at allocations, between jobs and at interrupt polls, with an
# unrecorded young root fatal. Nothing of it is compiled without the option.
option(QJS_GC_STRESS "Build the engine with the GC stress mode (testing only)" OFF)
if(QJS_GC_STRESS)
  target_compile_definitions(quickjs PRIVATE QJS_GC_STRESS=1)
endif()

# The interpreter recurses on the native stack: one JavaScript call is one
# JS_CallInternal frame. Unoptimized that frame is around 10 KB, so on React
# Native's roughly 1 MB JavaScript thread only about 80 JavaScript calls fit --
# far too few for React to render, and a debug app comes up blank with nothing
# in the log but "Maximum call stack size exceeded". Optimized the same frame is
# a small fraction of that.
#
# So an app build compiles the engine optimized whatever the app itself is
# built as. It is a dependency rather than the code an app author steps
# through, and -g is kept, so a stack trace through it still resolves.
#
# Host builds are left alone: they are this project's own tests, they run on a
# far larger stack than a React Native JavaScript thread, and the third-party
# JSI conformance suite measures stack-overflow behaviour that this changes.
if(ANDROID AND NOT MSVC)
  target_compile_options(quickjs PRIVATE $<$<CONFIG:Debug>:-O2>)
endif()

set_target_properties(quickjs PROPERTIES
  C_STANDARD 11
  C_STANDARD_REQUIRED ON
  POSITION_INDEPENDENT_CODE ON
)

# Upstream builds cleanly, but not warning-free under React Native's flags.
# MSVC rejects these outright -- `cl` reads -Wn as the numeric warning level
# and stops with D8021 -- and it is only reached by the bytecode compiler,
# which is built for Windows too.
if(MSVC)
  # engine/patches/0005 stores the debug-trace arming flag in an `_Atomic bool`,
  # because it is written from a thread other than the one running JavaScript.
  # MSVC treats _Atomic as C11 it does not implement by default, and the first
  # error cascades into a hundred more. quickjs-ng passes the same flag.
  target_compile_options(quickjs PRIVATE /experimental:c11atomics)
else()
  target_compile_options(quickjs PRIVATE
    -Wno-unused-parameter
    -Wno-unused-variable
    -Wno-sign-compare
    -Wno-implicit-fallthrough
  )
endif()

# x86: keep branches off 32-byte boundaries. On Skylake-family cores (JCC
# erratum) handler placement alone moved Octane rows by up to 16% at identical
# instruction counts.
include(CheckCCompilerFlag)
if(NOT MSVC AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|i[3-6]86)$"
   AND NOT CMAKE_OSX_ARCHITECTURES MATCHES "arm64")
  # clang takes the flag directly; GCC passes it to the GNU assembler.
  check_c_compiler_flag(-mbranches-within-32B-boundaries QJS_HAVE_BRANCH_ALIGN)
  check_c_compiler_flag(-Wa,-mbranches-within-32B-boundaries QJS_HAVE_AS_BRANCH_ALIGN)
  if(QJS_HAVE_BRANCH_ALIGN)
    target_compile_options(quickjs PRIVATE -mbranches-within-32B-boundaries)
  elseif(QJS_HAVE_AS_BRANCH_ALIGN)
    target_compile_options(quickjs PRIVATE -Wa,-mbranches-within-32B-boundaries)
  endif()
endif()
