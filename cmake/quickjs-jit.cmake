# Copyright (c) Ammar Ahmed.
#
# This source code is licensed under the MIT license found in the
# LICENSE file in the root directory of this source tree.
#
# What the engine is built with, from the options of the app ("aot", "jit",
# "wasm", "engine" and "debugger", see scripts/app-config.js). Included by
# cmake/quickjs.cmake (Android, host builds) and desktop/CMakeLists.txt.
#
# Machine code can be made in two places. In the app, by the engine's compiler:
# while it trains ("aot.mode": "profile"), for "jit", and for WebAssembly modules
# as they are loaded. Or beforehand: the code `aot pull` saved and the modules in
# "wasm.modules" are assembler files, the units, linked into the app. An engine
# that needs no compiler is built without it (QJS_JIT_AHEAD).
#
#   rnqjs_engine_plan(OPTIONS <text> APP_ROOT <dir> OUT_DIR <dir>)
#       Decides all of it for the target of this build and makes the units, at
#       configure time. <text> is what app-config.js gives as `native`. Stops the
#       configuration when saved code cannot be used, and configures again when
#       it changes. Sets:
#         RNQJS_PLAN_DEBUGGER   whether the engine has the debugger interface
#         RNQJS_PLAN_DEFINES    what everything that includes quickjs.h needs
#         RNQJS_PLAN_HOST_DEFINES, RNQJS_PLAN_HOST_SOURCES   for the runtime in src/
#
#   rnqjs_engine_apply(<target>)
#       Builds an engine target that way.

# The unit is an assembler file. A language can only be enabled at file scope.
if(NOT WIN32)
  enable_language(ASM)
endif()

set(RNQJS_AOT_SCRIPTS "${CMAKE_CURRENT_LIST_DIR}/../scripts/aot")
set(RNQJS_JIT_ENGINE_DIR "${CMAKE_CURRENT_LIST_DIR}/../engine/quickjs-ng")

function(rnqjs_jit_supported out)
  set(ok ON)
  if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR WIN32)
    set(ok OFF)
  elseif(ANDROID)
    if(NOT ANDROID_ABI MATCHES "^(arm64-v8a|x86_64)$")
      set(ok OFF)
    endif()
  elseif(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|aarch64|arm64)$")
    set(ok OFF)
  endif()
  set(${out} ${ok} PARENT_SCOPE)
endfunction()

# What scripts/aot/jit.js calls the target.
function(rnqjs_jit_target out)
  if(ANDROID)
    set(name "android-${ANDROID_ABI}")
  else()
    set(cpu "${CMAKE_SYSTEM_PROCESSOR}")
    if(APPLE AND CMAKE_OSX_ARCHITECTURES)
      set(cpu "${CMAKE_OSX_ARCHITECTURES}")
    endif()
    if(cpu MATCHES "^(aarch64|arm64)$")
      set(cpu arm64)
    elseif(cpu MATCHES "^(x86_64|AMD64|amd64)$")
      set(cpu x64)
    else()
      message(FATAL_ERROR
        "react-native-quickjs: compiled code is made for one processor at a time (this build is for \"${cpu}\")")
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
      set(name "ios-${cpu}")
    elseif(APPLE)
      set(name "darwin-${cpu}")
    else()
      set(name "linux-${cpu}")
    endif()
  endif()
  set(${out} "${name}" PARENT_SCOPE)
endfunction()

function(rnqjs_jit_node out script)
  find_program(RNQJS_NODE NAMES node REQUIRED)
  # CMake leaves the compilers of the target in the environment; the scripts
  # build tools for this machine (RNQJS_HOST_CC names another compiler for that).
  execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env --unset=CC --unset=CXX
      "${RNQJS_NODE}" "${RNQJS_AOT_SCRIPTS}/${script}" ${ARGN}
    OUTPUT_VARIABLE text
    ERROR_VARIABLE error
    RESULT_VARIABLE rc
    OUTPUT_STRIP_TRAILING_WHITESPACE)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "${error}")
  endif()
  if(error)
    message(STATUS "${error}")
  endif()
  set(${out} "${text}" PARENT_SCOPE)
endfunction()

# The unit `script` makes (jit.js, wasm.js), or "" when the app wants none here.
function(rnqjs_jit_unit out script)
  cmake_parse_arguments(A "" "APP_ROOT;TARGET;OUT_DIR" "" ${ARGN})
  # The files the unit is made from, missing ones too: saving code for a target
  # that had none configures again as well.
  rnqjs_jit_node(inputs ${script} inputs --project "${A_APP_ROOT}" --target "${A_TARGET}")
  string(REPLACE "\n" ";" inputs "${inputs}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${inputs})
  rnqjs_jit_node(unit ${script} unit --project "${A_APP_ROOT}" --target "${A_TARGET}" --out "${A_OUT_DIR}")
  set(${out} "${unit}" PARENT_SCOPE)
endfunction()

# Compiled code hands registers to the interpreter in the order of clang's
# preserve_none calls. An older clang ignores the attribute with a warning, and
# the app would crash in its first compiled function.
function(rnqjs_jit_check_compiler)
  set(cc "${CMAKE_C_COMPILER}")
  if(RNQJS_CLANG AND NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
    set(cc "${RNQJS_CLANG}") # desktop/CMakeLists.txt compiles the engine with it
  endif()
  set(probe "${CMAKE_CURRENT_BINARY_DIR}/rnqjs-preserve-none.c")
  file(WRITE "${probe}"
    "#if defined(__has_attribute)\n#if __has_attribute(preserve_none) && __has_attribute(musttail)\nrnqjs_yes\n#endif\n#endif\n")
  set(for_target "")
  if(CMAKE_C_COMPILER_TARGET)
    set(for_target "--target=${CMAKE_C_COMPILER_TARGET}")
  endif()
  execute_process(COMMAND "${cc}" ${for_target} -E "${probe}" OUTPUT_VARIABLE text ERROR_QUIET)
  if(NOT text MATCHES "rnqjs_yes")
    if(ANDROID)
      set(hint " On Android use NDK 28 or newer (ndkVersion in android/build.gradle).")
    endif()
    message(FATAL_ERROR
      "react-native-quickjs: \"aot\", \"jit\" and \"wasm\" need clang 19 or newer; ${cc} "
      "(${CMAKE_C_COMPILER_VERSION}) has no preserve_none calls.${hint}")
  endif()
endfunction()

macro(rnqjs_engine_plan)
  _rnqjs_engine_plan(${ARGN})
  foreach(_v DEBUGGER DEFINES HOST_DEFINES HOST_SOURCES AOT COMPILER AHEAD BASELINE WASM CFLAGS UNIT WASM_UNIT ID)
    set(RNQJS_PLAN_${_v} "${_plan_${_v}}")
  endforeach()
endmacro()

function(_rnqjs_engine_plan)
  cmake_parse_arguments(A "" "OPTIONS;APP_ROOT;OUT_DIR" "" ${ARGN})
  foreach(key AOT JIT JIT_BASELINE WASM WASM_COMPILE WASM_SIMD WASM_GC WASM_GUARD WASM_MODULES DEBUGGER DEFINES CFLAGS)
    set(O_${key} "")
  endforeach()
  set(O_AOT off)
  string(REPLACE "|" ";" items "${A_OPTIONS}")
  foreach(item IN LISTS items)
    if(item MATCHES "^([A-Z_]+)=(.*)$")
      set(O_${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
    endif()
  endforeach()

  # A debug build has the debugger, and compiles nothing.
  if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    if(NOT O_AOT STREQUAL "off" OR O_JIT STREQUAL "true")
      message(STATUS "react-native-quickjs: debug builds run in the interpreter, without \"aot\" and \"jit\"")
    endif()
    set(O_AOT off)
    set(O_JIT false)
    set(O_WASM_COMPILE false)
  endif()
  if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(O_JIT false)
    set(O_WASM_COMPILE false)
    set(O_WASM_GUARD false)
  endif()
  if(NOT O_AOT STREQUAL "off" OR O_JIT STREQUAL "true" OR O_WASM STREQUAL "true")
    rnqjs_jit_supported(ok)
    if(NOT ok)
      set(where "${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR}")
      if(ANDROID)
        set(where "${ANDROID_ABI}")
      endif()
      if(NOT O_AOT STREQUAL "off" AND NOT ANDROID)
        message(FATAL_ERROR
          "react-native-quickjs: the engine has no compiler for this system (${where}). Set \"aot.mode\" to \"off\".")
      endif()
      message(WARNING
        "react-native-quickjs: \"aot\", \"jit\" and \"wasm\" are not there for ${where}: JavaScript is "
        "interpreted, and there is no WebAssembly")
      set(O_AOT off)
      set(O_JIT false)
      set(O_WASM false)
    endif()
  endif()

  set(unit "")
  set(wasm_unit "")
  if(O_AOT STREQUAL "compile" OR (O_WASM STREQUAL "true" AND O_WASM_MODULES STREQUAL "true"))
    rnqjs_jit_target(name)
    if(O_AOT STREQUAL "compile")
      rnqjs_jit_unit(unit jit.js APP_ROOT "${A_APP_ROOT}" TARGET "${name}" OUT_DIR "${A_OUT_DIR}")
      if(NOT unit)
        set(O_AOT off)
      endif()
    endif()
    if(O_WASM_MODULES STREQUAL "true")
      rnqjs_jit_unit(wasm_unit wasm.js APP_ROOT "${A_APP_ROOT}" TARGET "${name}" OUT_DIR "${A_OUT_DIR}")
    endif()
  endif()

  set(compiler OFF)
  if(O_AOT STREQUAL "profile" OR O_JIT STREQUAL "true" OR (O_WASM STREQUAL "true" AND O_WASM_COMPILE STREQUAL "true"))
    set(compiler ON)
  endif()
  set(ahead OFF)
  if(NOT compiler AND (O_AOT STREQUAL "compile" OR O_WASM STREQUAL "true"))
    set(ahead ON)
  endif()

  # Compiled JavaScript belongs to an engine without the debugger interface.
  set(debugger ON)
  if(compiler OR O_AOT STREQUAL "compile" OR O_DEBUGGER STREQUAL "false")
    set(debugger OFF)
  endif()

  string(REPLACE "," ";" defines "${O_DEFINES}")
  string(REPLACE " " ";" cflags "${O_CFLAGS}")
  set(host "")
  set(sources "")
  set(id "")
  if(compiler OR ahead)
    list(APPEND defines QJS_AOT=1 QJS_JIT=1)
    if(ahead)
      list(APPEND defines QJS_JIT_AHEAD=1)
    endif()
    if(O_WASM STREQUAL "true")
      foreach(key SIMD GC GUARD)
        set(${key} 0)
        if(O_WASM_${key} STREQUAL "true")
          set(${key} 1)
        endif()
      endforeach()
      list(APPEND defines QJS_WASM=1 QJS_WASM_SIMD=${SIMD} QJS_WASM_GC=${GC} QJS_WASM_GUARD=${GUARD})
    endif()
    # Compiled code is tied to the engine it was made with by this number, which
    # is the same in the build that trains and the build that ships.
    set(project "")
    if(A_APP_ROOT)
      set(project --project "${A_APP_ROOT}")
    endif()
    rnqjs_jit_node(id jit.js engine-id ${project})
  endif()
  if(compiler)
    set(jit 0)
    if(O_JIT STREQUAL "true")
      set(jit 1)
    endif()
    list(APPEND host RNQJS_JIT=${jit})
  endif()
  if(O_AOT STREQUAL "profile")
    list(APPEND host RNQJS_AOT_CODE=1)
  elseif(O_AOT STREQUAL "compile")
    list(APPEND host RNQJS_AOT_UNIT=1)
  endif()
  if(NOT O_AOT STREQUAL "off")
    set(src "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/runtime")
    set(sources "${src}/QuickJSAotCode.cpp" "${src}/QuickJSAotSession.cpp")
  endif()

  set(_plan_DEBUGGER ${debugger} PARENT_SCOPE)
  set(_plan_DEFINES "${defines}" PARENT_SCOPE)
  set(_plan_HOST_DEFINES "${host}" PARENT_SCOPE)
  set(_plan_HOST_SOURCES "${sources}" PARENT_SCOPE)
  set(_plan_AOT ${O_AOT} PARENT_SCOPE)
  set(_plan_COMPILER ${compiler} PARENT_SCOPE)
  set(_plan_AHEAD ${ahead} PARENT_SCOPE)
  set(_plan_BASELINE OFF PARENT_SCOPE)
  if(O_JIT STREQUAL "true" AND O_JIT_BASELINE STREQUAL "true")
    set(_plan_BASELINE ON PARENT_SCOPE)
  endif()
  set(_plan_WASM "${O_WASM}" PARENT_SCOPE)
  set(_plan_CFLAGS "${cflags}" PARENT_SCOPE)
  set(_plan_UNIT "${unit}" PARENT_SCOPE)
  set(_plan_WASM_UNIT "${wasm_unit}" PARENT_SCOPE)
  set(_plan_ID "${id}" PARENT_SCOPE)
endfunction()

# The baseline is made of the interpreter's own handlers: the engine is compiled
# a second time with holes for operands, and a tool of this machine writes its
# handlers out as a table (jit/tplgen.c), from an object file of the target.
# Without a compiler for this machine there is no baseline, and functions are
# interpreted until they are hot.
function(rnqjs_jit_templates target)
  find_program(RNQJS_HOST_CC NAMES clang cc gcc)
  if(APPLE OR NOT RNQJS_HOST_CC)
    message(STATUS "react-native-quickjs: no baseline code (it takes a C compiler for this machine, and ELF)")
    return()
  endif()
  set(dir "${RNQJS_JIT_ENGINE_DIR}")
  set(out "${CMAKE_CURRENT_BINARY_DIR}/rnqjs-jit-tpl")
  file(MAKE_DIRECTORY "${out}")
  add_custom_command(OUTPUT "${out}/tplgen"
    COMMAND "${RNQJS_HOST_CC}" -O1 -w -o "${out}/tplgen" "${dir}/jit/tplgen.c"
    DEPENDS "${dir}/jit/tplgen.c" "${dir}/jit/tpl.h"
    VERBATIM)
  add_library(${target}_tpl OBJECT "${dir}/quickjs.c")
  # The same source is part of the engine: its other options are set on the file.
  target_compile_definitions(${target}_tpl PRIVATE "$<TARGET_PROPERTY:${target},COMPILE_DEFINITIONS>" QJS_JIT_TPL=1)
  target_include_directories(${target}_tpl PRIVATE "${dir}")
  get_target_property(launcher ${target} C_COMPILER_LAUNCHER)
  if(launcher)
    set_target_properties(${target}_tpl PROPERTIES C_COMPILER_LAUNCHER "${launcher}")
  endif()
  # The last -O wins. Nothing may be on that adds to a function's start or end.
  target_compile_options(${target}_tpl PRIVATE -O2 -w -fpie -mcmodel=small -fomit-frame-pointer -ffunction-sections
    -fdata-sections -fno-jump-tables -fno-stack-protector -fno-lto -fno-sanitize=all -g0)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" OR ANDROID_ABI STREQUAL "x86_64")
    target_compile_options(${target}_tpl PRIVATE -fcf-protection=none)
  endif()
  add_custom_command(OUTPUT "${out}/quickjs-jit-tpl.h"
    COMMAND "${out}/tplgen" $<TARGET_OBJECTS:${target}_tpl> > "${out}/quickjs-jit-tpl.h"
    DEPENDS "${out}/tplgen" ${target}_tpl $<TARGET_OBJECTS:${target}_tpl>
    VERBATIM)
  add_custom_target(${target}_tpl_header DEPENDS "${out}/quickjs-jit-tpl.h")
  add_dependencies(${target} ${target}_tpl_header)
  target_include_directories(${target} PRIVATE "${out}")
endfunction()

function(rnqjs_engine_apply target)
  set(dir "${RNQJS_JIT_ENGINE_DIR}")
  target_compile_definitions(${target} PUBLIC ${RNQJS_PLAN_DEFINES})
  target_compile_options(${target} PRIVATE ${RNQJS_PLAN_CFLAGS})
  if(NOT RNQJS_PLAN_COMPILER AND NOT RNQJS_PLAN_AHEAD)
    return()
  endif()
  if(NOT EXISTS "${dir}/quickjs-jit.h")
    message(FATAL_ERROR "react-native-quickjs: \"aot\", \"jit\" and \"wasm\" need an engine with the JIT; ${dir} has none.")
  endif()
  rnqjs_jit_check_compiler()

  if(RNQJS_PLAN_COMPILER)
    file(GLOB sources CONFIGURE_DEPENDS "${dir}/quickjs-jit-*.c")
  else()
    # What it takes to run code: the rest is the compiler.
    set(sources "${dir}/quickjs-jit-mem.c" "${dir}/quickjs-jit-ins.c" "${dir}/quickjs-jit-regexp.c")
  endif()
  if(RNQJS_PLAN_WASM STREQUAL "true")
    list(APPEND sources "${dir}/quickjs-wasm-parse.c" "${dir}/quickjs-wasm-build.c" "${dir}/quickjs-wasm-code.c")
    if(RNQJS_PLAN_COMPILER)
      list(APPEND sources "${dir}/quickjs-wasm-opt.c")
    endif()
  endif()
  target_sources(${target} PRIVATE ${sources} ${RNQJS_PLAN_UNIT} ${RNQJS_PLAN_WASM_UNIT})
  target_compile_definitions(${target} PRIVATE
    "QJS_JIT_BUILD_ID=\"${RNQJS_PLAN_ID}\"" "QJS_WASM_BUILD_ID=\"${RNQJS_PLAN_ID}\"")
  if(RNQJS_PLAN_COMPILER AND RNQJS_PLAN_BASELINE)
    rnqjs_jit_templates(${target})
  endif()

  # In a shared library a unit is one of the objects; in a static one it is a
  # member that the final link has to be told to take: the engine refers to it
  # weakly, so that it links without one, and a weak reference takes no member
  # out of a library. The app would run in the interpreter, with nothing said.
  # Naming the symbol on the link line takes it in. In Mach-O the name has one
  # more underscore.
  get_target_property(type ${target} TYPE)
  if(type STREQUAL "SHARED_LIBRARY")
    set(scope PRIVATE)
  else()
    set(scope INTERFACE)
  endif()
  set(underscore "")
  if(APPLE)
    set(underscore "_")
    # The engine's weak references to units that are not there stay undefined.
    target_link_options(${target} ${scope} "LINKER:-undefined,dynamic_lookup")
  endif()
  if(RNQJS_PLAN_UNIT)
    target_link_options(${target} ${scope} "LINKER:-u,${underscore}qjs_jit_unit")
  endif()
  if(RNQJS_PLAN_WASM_UNIT)
    target_link_options(${target} ${scope} "LINKER:-u,${underscore}qjs_wasm_unit")
  endif()
endfunction()
