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

add_library(quickjs STATIC
  "${QUICKJS_DIR}/quickjs.c"
  "${QUICKJS_DIR}/libregexp.c"
  "${QUICKJS_DIR}/libunicode.c"
  "${QUICKJS_DIR}/dtoa.c"
)

target_include_directories(quickjs PUBLIC "${QUICKJS_DIR}")
target_compile_definitions(quickjs PRIVATE _GNU_SOURCE)

if(QJS_REGVM)
  # Production packaging stays on the stack VM for now. Failing here is the
  # point: a register-VM Android or iOS artifact would be unusable if it were
  # shipped by accident, because its bytecode is not loadable by the shipping
  # engine and vice versa.
  if(ANDROID OR CMAKE_SYSTEM_NAME STREQUAL "iOS")
    message(FATAL_ERROR
      "QJS_REGVM=ON is not supported for Android or iOS yet.\n"
      "Production builds are stack-only for now; host builds may set "
      "QJS_REGVM=ON freely.")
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

  # The register VM's default executor is the threaded dispatch plus the record
  # call path; the engine's header defaults turn both on for a Clang register
  # build (see `engine/quickjs-ng/quickjs.c`). They are exposed here so a
  # configure can opt back into the single-step interpreter. `QJS_AOT=ON` needs
  # the threaded dispatch.
  option(QJS_REGVM_THREAD "Threaded dispatch for the register VM" ON)
  option(QJS_REGVM_RECORD "Record call path for the register VM" ON)
  if(NOT QJS_REGVM_THREAD)
    target_compile_definitions(quickjs PUBLIC QJS_REGVM_THREAD=0)
  endif()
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
# register-VM build. Generated AOT code and the AOT profiler work on 16-byte
# values, so with either of them it is off.
set(_qjs_nb64 OFF)
if(QJS_REGVM AND NOT QJS_AOT AND NOT QJS_AOT_PROFILE AND CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(_qjs_nb64 ON)
endif()
option(QJS_NAN_BOXING64 "Hold a JavaScript value in one 64-bit word" ${_qjs_nb64})
if(QJS_NAN_BOXING64)
  if(QJS_AOT OR QJS_AOT_PROFILE)
    message(FATAL_ERROR "QJS_NAN_BOXING64=ON cannot be combined with QJS_AOT=ON or QJS_AOT_PROFILE=ON")
  endif()
  target_compile_definitions(quickjs PUBLIC QJS_NAN_BOXING64=1)
endif()

# Ahead-of-time compilation of the register VM (`QJS_AOT=1`). The generator
# (`tools/aot/qjsaot`) turns a profiled bundle into one C translation unit,
# which is linked into the engine and bound lazily by bytecode digest.
# QJS_AOT_UNIT names that generated unit; with no unit the engine still builds
# (the table is a weak symbol) and simply runs everything through the
# interpreter. The unit runs in the shipping executor (the threaded dispatch
# plus the record call path), whose activation record the generated code is
# entered against.
option(QJS_AOT "Build the register VM with an AOT unit" OFF)
set(QJS_AOT_UNIT "" CACHE FILEPATH "Generated AOT unit (aot_unit.c) to link into quickjs")
if(QJS_AOT)
  if(NOT QJS_REGVM)
    message(FATAL_ERROR "QJS_AOT=ON requires QJS_REGVM=ON")
  endif()
  if(DEFINED QJS_REGVM_THREAD AND NOT QJS_REGVM_THREAD)
    message(FATAL_ERROR "QJS_AOT=ON requires QJS_REGVM_THREAD=ON")
  endif()
  # The debugger option is declared further down this file, so at this point it
  # may not exist yet and `if(QUICKJS_ENABLE_DEBUGGER)` is false even when it is
  # on. Reading it from the cache (defaulting to its declared default of ON)
  # makes the refusal fire on the configuration that actually breaks.
  set(_qjs_dbg "${QUICKJS_ENABLE_DEBUGGER}")
  if(NOT DEFINED _qjs_dbg OR _qjs_dbg STREQUAL "")
    set(_qjs_dbg ON)
  endif()
  if(_qjs_dbg)
    message(FATAL_ERROR "QJS_AOT=ON cannot be combined with QUICKJS_ENABLE_DEBUGGER=ON: the parser emits a debugger trap per statement when a debugger is attached, which changes the register bytecode and its digest, so a unit built with the debugger on binds against a different program than the one that runs. AOT is release-only. Configure with -DQUICKJS_ENABLE_DEBUGGER=OFF.")
  endif()
  target_compile_definitions(quickjs PUBLIC QJS_AOT=1)
  if(APPLE AND NOT QJS_AOT_UNIT)
    # With no unit the engine's weak references to the unit's symbols stay undefined, which Apple's linker accepts only when told to.
    target_link_options(quickjs INTERFACE "LINKER:-undefined,dynamic_lookup")
  endif()
  if(QJS_AOT_UNIT)
    if(NOT EXISTS "${QJS_AOT_UNIT}")
      message(FATAL_ERROR "QJS_AOT_UNIT does not exist: ${QJS_AOT_UNIT}")
    endif()
    target_sources(quickjs PRIVATE "${QJS_AOT_UNIT}")
    # No lifetime markers in the unit: with them, clang joins the exits of a
    # region in shared blocks and keeps every value an exit reads alive through
    # the region's loops (see tools/aot/ccsplit).
    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
      set_source_files_properties("${QJS_AOT_UNIT}" PROPERTIES
        COMPILE_OPTIONS "-Xclang;-disable-lifetime-markers")
    endif()
    # The unit includes quickjs-aot-layout.h, which qjsaot writes next to it.
    get_filename_component(QJS_AOT_UNIT_DIR "${QJS_AOT_UNIT}" DIRECTORY)
    target_include_directories(quickjs PRIVATE "${QJS_AOT_UNIT_DIR}")

    # The engine refers to the unit's `qjs_aot_table` WEAKLY, so that a build
    # with no unit still links. A weak undefined reference does not pull its
    # archive member out of a static library, and the unit is one member of
    # libquickjs.a: the linker leaves it out, the weak reference stays null, and
    # the binary silently runs the interpreter with the unit compiled but never
    # bound. Nothing warns and the exit status is 0.
    #
    # Naming the symbol undefined on the link line forces the member in. It is
    # set only when a unit is actually configured, because an unresolved `-u`
    # is a hard link error -- which is the right way for the no-unit case to
    # stay correct rather than to become a warning nobody reads.
    # The flag differs per toolchain, and the Apple and MSVC forms are not
    # optional: iOS and Android are product targets. `-u` takes the symbol name
    # as the linker sees it, which carries a leading underscore on Mach-O.
    if(MSVC)
      set(_qjs_aot_force_unit "/INCLUDE:qjs_aot_table")
    elseif(APPLE)
      set(_qjs_aot_force_unit "-Wl,-u,_qjs_aot_table")
    else()
      set(_qjs_aot_force_unit "-Wl,-u,qjs_aot_table")
    endif()
    set_property(TARGET quickjs APPEND PROPERTY
      INTERFACE_LINK_OPTIONS "${_qjs_aot_force_unit}")
  endif()
endif()

# The AOT profiler (`QJS_AOT_PROFILE=1`). It records per-function op counts,
# loop trip counts, per-register type sets, property-site shapes and call
# targets, and dumps them at teardown to the file named by `QJS_AOT_PROFILE_OUT`.
# The hooks live in the shipping executor (the threaded dispatch plus the record
# call path) and are gated by that file being named, so with no
# `QJS_AOT_PROFILE_OUT` the interpreter runs unchanged.
option(QJS_AOT_PROFILE "Build the register VM with the AOT profiler" OFF)
if(QJS_AOT_PROFILE)
  if(NOT QJS_REGVM)
    message(FATAL_ERROR "QJS_AOT_PROFILE=ON requires QJS_REGVM=ON")
  endif()
  target_compile_definitions(quickjs PUBLIC QJS_AOT_PROFILE=1)
endif()

# ThinLTO across the engine and the AOT unit (`QJS_AOT_LTO=ON`), off by default.
#
# The generated unit calls the engine's runtime stubs on every slow path, IC
# miss and generic operation. Compiled as separate objects those calls are
# opaque, so a stub is never inlined and never specialised for the call site
# that reaches it. ThinLTO puts the engine and the unit in one module at link
# time: `qjs_aot_step` and `qjs_aot_set_reg_p` disappear into their callers
# entirely, and the unit's calls to engine helpers drop by about two thirds.
# Measured on the four kit kernels, that is 6.1% fewer instructions and 5.3%
# fewer cycles in geomean, with no kernel slower (see .local/specs/PGO-LTO.md).
#
# RECOMMENDED for release builds and CI. It needs clang and lld; GCC's LTO is
# a different beast and is refused rather than silently ignored.
#
# The two flags this tree depends on for correct measurements are added to the
# LINK command as well as the compile command. LTO defers code generation to
# the link, so a flag given only at compile time never reaches the backend --
# a link without -mbranches-within-32B-boundaries produces a binary that runs
# 2.2% slower on the same instruction count, which is exactly the JCC erratum
# this tree pins that flag to prevent.
option(QJS_AOT_LTO "Build the engine and the AOT unit with ThinLTO" OFF)
if(QJS_AOT_LTO)
  # check_c_compiler_flag() is also used further down for the non-LTO case; the
  # module has to be included before the first use, and this option comes first.
  include(CheckCCompilerFlag)
  if(NOT QJS_AOT)
    message(FATAL_ERROR
      "QJS_AOT_LTO=ON requires QJS_AOT=ON: ThinLTO is here to let the generated "
      "unit and the engine see each other, which needs a unit to link.")
  endif()
  if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR
      "QJS_AOT_LTO=ON requires clang (found ${CMAKE_C_COMPILER_ID}).")
  endif()
  if(NOT CMAKE_C_COMPILER_VERSION VERSION_GREATER_EQUAL 13)
    message(FATAL_ERROR
      "QJS_AOT_LTO=ON requires clang 13 or newer (found "
      "${CMAKE_C_COMPILER_VERSION}).")
  endif()

  # The engine and the unit are both bitcode until the link.
  set_target_properties(quickjs PROPERTIES INTERPROCEDURAL_OPTIMIZATION TRUE)
  target_compile_options(quickjs PRIVATE -flto=thin)

  # An archive of bitcode needs the plugin at link time and, for a static
  # library, "thin" archives so the linker can see the members.
  set_property(TARGET quickjs APPEND PROPERTY
    INTERFACE_LINK_OPTIONS -flto=thin -fuse-ld=lld)

  # The measurement flags, repeated where LTO's code generation actually runs.
  # -ffp-contract=off is not decoration: it is what keeps floating-point
  # results identical between the LTO and non-LTO builds.
  set_property(TARGET quickjs APPEND PROPERTY
    INTERFACE_LINK_OPTIONS -ffp-contract=off)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|i[3-6]86)$"
     AND NOT CMAKE_OSX_ARCHITECTURES MATCHES "arm64")
    check_c_compiler_flag(-mbranches-within-32B-boundaries QJS_HAVE_JCC_ALIGN)
    if(QJS_HAVE_JCC_ALIGN)
      set_property(TARGET quickjs APPEND PROPERTY
        INTERFACE_LINK_OPTIONS -mbranches-within-32B-boundaries)
    else()
      message(FATAL_ERROR
        "QJS_AOT_LTO=ON needs -mbranches-within-32B-boundaries on x86: without "
        "it on the link command the JCC erratum costs up to 2% cycles at an "
        "identical instruction count, and the measurements this option exists "
        "to serve are meaningless.")
    endif()
  endif()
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
