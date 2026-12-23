# The QuickJS engine for react-native-gpui (docs/js-engines.md in that repo):
# everything is compiled from source in the app's build.
#
#   rnqjs_engine   SHARED  the engine and its Node-API layer. Shared, because a
#                          stock `.node` addon resolves its napi_* imports from
#                          the process (on Windows, from the DLL the executable
#                          forwards them to).
#   the JSI glue           the runtime, the module registry, QuickJSInstance and
#                          the Node-API host, compiled by core into its modules
#                          archive with React Native's headers.

get_filename_component(RNQJS_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(QUICKJS_DIR "${RNQJS_ROOT}/engine/quickjs-ng")
set(RNQJS_NAPI_DIR "${RNQJS_ROOT}/modules/napi")
if(NOT EXISTS "${QUICKJS_DIR}/quickjs.c")
  message(FATAL_ERROR
    "@react-native-quickjs/quickjs: engine sources not found at ${QUICKJS_DIR}")
endif()

file(READ "${RNQJS_ROOT}/package.json" _rnqjs_package_json)
string(JSON RNQJS_VERSION GET "${_rnqjs_package_json}" version)

# The app's options: the "react-native-quickjs" key of its package.json, read
# by the script Android and iOS use as well. react-native-gpui's core passes
# the app's root as RN_GPUI_PROJECT_ROOT; the build's own source tree is the
# fallback outside it.
if(DEFINED RN_GPUI_PROJECT_ROOT)
  set(_rnqjs_app_root "${RN_GPUI_PROJECT_ROOT}")
else()
  set(_rnqjs_app_root "${CMAKE_SOURCE_DIR}")
endif()
find_program(RNQJS_NODE node REQUIRED)
execute_process(
  COMMAND "${RNQJS_NODE}" "${RNQJS_ROOT}/scripts/app-config.js"
          "${_rnqjs_app_root}" --format lines
  OUTPUT_VARIABLE _rnqjs_app_config
  ERROR_VARIABLE _rnqjs_app_config_error
  RESULT_VARIABLE _rnqjs_app_config_rc)
if(NOT _rnqjs_app_config_rc EQUAL 0)
  message(FATAL_ERROR "${_rnqjs_app_config_error}")
endif()
# The app's feature flags, as an overrides class GpuiQuickJSEngine.cpp installs.
set(RNQJS_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/rnqjs-generated")
file(MAKE_DIRECTORY "${RNQJS_GENERATED_DIR}")
execute_process(
  COMMAND "${RNQJS_NODE}" "${RNQJS_ROOT}/scripts/app-config.js"
          "${_rnqjs_app_root}" --format feature-flags-header
  OUTPUT_VARIABLE _rnqjs_feature_flags
  ERROR_VARIABLE _rnqjs_app_config_error
  RESULT_VARIABLE _rnqjs_app_config_rc)
if(NOT _rnqjs_app_config_rc EQUAL 0)
  message(FATAL_ERROR "${_rnqjs_app_config_error}")
endif()
file(CONFIGURE OUTPUT "${RNQJS_GENERATED_DIR}/AppFeatureFlagsOverrides.h"
  CONTENT "${_rnqjs_feature_flags}" @ONLY)
# Options are read at configure time; editing them reconfigures.
if(EXISTS "${_rnqjs_app_root}/package.json")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${_rnqjs_app_root}/package.json")
endif()

string(REGEX MATCH "VM=([a-z]+)" _ "${_rnqjs_app_config}")
set(RNQJS_APP_VM "${CMAKE_MATCH_1}")
string(REGEX MATCH "DEFINES=([^\n]*)" _ "${_rnqjs_app_config}")
set(RNQJS_APP_DEFINES "${CMAKE_MATCH_1}")
string(REGEX MATCH "DEBUGGER=([a-z]+)" _ "${_rnqjs_app_config}")
set(RNQJS_APP_DEBUGGER "${CMAKE_MATCH_1}")
string(REGEX MATCH "\nAOT=([a-z]+)" _ "${_rnqjs_app_config}")
set(RNQJS_APP_AOT "${CMAKE_MATCH_1}")
string(REGEX MATCH "AOT_UNIT_DIR=([^\n]*)" _ "${_rnqjs_app_config}")
set(RNQJS_AOT_UNIT_DIR "${CMAKE_MATCH_1}")

# Ahead-of-time compilation ("aot" in the app's options), release builds only:
# "profile" builds the engine with its profiler, "compile" links the unit the
# bundle step generated (desktop/bundle.js) into the engine.
if(NOT RNQJS_APP_AOT STREQUAL "off" AND CMAKE_BUILD_TYPE STREQUAL "Debug")
  message(STATUS "react-native-quickjs: \"aot.mode\" is \"${RNQJS_APP_AOT}\"; debug builds run without AOT")
  set(RNQJS_APP_AOT "off")
endif()
if(RNQJS_APP_AOT STREQUAL "profile")
  execute_process(
    COMMAND "${RNQJS_NODE}" "${RNQJS_ROOT}/scripts/app-config.js"
            "${_rnqjs_app_root}" --format aot-profile-banner
    ERROR_VARIABLE _rnqjs_aot_banner
    RESULT_VARIABLE _rnqjs_aot_rc)
  if(NOT _rnqjs_aot_rc EQUAL 0)
    message(FATAL_ERROR "${_rnqjs_aot_banner}")
  endif()
  # Indented lines are printed as they are; CMake rewraps the others.
  string(REPLACE "\n" "\n  " _rnqjs_aot_banner "  ${_rnqjs_aot_banner}")
  message(WARNING "\n${_rnqjs_aot_banner}")
elseif(RNQJS_APP_AOT STREQUAL "compile")
  set(RNQJS_AOT_UNIT "${RNQJS_AOT_UNIT_DIR}/aot_unit.c")
  if(NOT EXISTS "${RNQJS_AOT_UNIT}")
    message(FATAL_ERROR
      "react-native-quickjs: \"aot.mode\" is \"compile\" but no AOT unit was generated "
      "(${RNQJS_AOT_UNIT}). The release bundle step generates it: build with "
      "`run-desktop --release`.")
  endif()
  if(RNQJS_APP_DEBUGGER STREQUAL "true")
    message(FATAL_ERROR
      "react-native-quickjs: \"aot.mode\": \"compile\" cannot be combined with "
      "\"debugger\": true; AOT builds have no debugger interface.")
  endif()
  # The unit may change without the options changing (a new bundle or profile).
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${RNQJS_AOT_UNIT}")
endif()
# The generator builds the engine layout with the debugger interface off; an
# AOT engine is built the same way or refuses the unit.
if(RNQJS_APP_AOT STREQUAL "compile")
  set(RNQJS_DEBUGGER_INTERFACE 0)
else()
  set(RNQJS_DEBUGGER_INTERFACE 1)
endif()

# --- the engine and Node-API ----------------------------------------------
add_library(rnqjs_engine SHARED
  "${QUICKJS_DIR}/quickjs.c"
  "${QUICKJS_DIR}/libregexp.c"
  "${QUICKJS_DIR}/libunicode.c"
  "${QUICKJS_DIR}/dtoa.c"
  "${RNQJS_NAPI_DIR}/cpp/vendor/quickjs-api.c")
target_include_directories(rnqjs_engine
  PUBLIC "${QUICKJS_DIR}" "${RNQJS_NAPI_DIR}/include"
  PRIVATE "${RNQJS_NAPI_DIR}/cpp/vendor" "${RNQJS_NAPI_DIR}/cpp/compat"
          "${RNQJS_NAPI_DIR}/cpp")
if(RNQJS_APP_VM STREQUAL "register")
  # The register VM's executor relies on clang extensions. When the app's build
  # compiles C with another compiler, the engine library alone is compiled with
  # clang (a compiler launcher swaps it in); the rest of the build is unchanged.
  if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
    if(WIN32)
      message(FATAL_ERROR
        "\"vm\": \"register\" needs clang (found ${CMAKE_C_COMPILER_ID})")
    endif()
    find_program(RNQJS_CLANG NAMES clang clang-22 clang-21 clang-20 clang-19 clang-18 clang-17)
    if(NOT RNQJS_CLANG)
      message(FATAL_ERROR
        "\"vm\": \"register\" needs clang, and none was found (the build's C "
        "compiler is ${CMAKE_C_COMPILER_ID}). Install clang (for example "
        "`sudo apt install clang`) or set RNQJS_CLANG to its path.")
    endif()
    set_target_properties(rnqjs_engine PROPERTIES
      C_COMPILER_LAUNCHER "sh;${CMAKE_CURRENT_LIST_DIR}/clang-launcher.sh;${RNQJS_CLANG}")
    message(STATUS "react-native-quickjs: the engine is compiled with ${RNQJS_CLANG}")
  endif()
  target_compile_definitions(rnqjs_engine PUBLIC QJS_REGVM=1)
  # One 64-bit word per value. It changes quickjs.h, so everything that
  # includes it takes the definition, and the AOT generator is built with it
  # too (scripts/aot/build.js).
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    target_compile_definitions(rnqjs_engine PUBLIC QJS_NAN_BOXING64=1)
  endif()
endif()
# The debugger interface is compiled in as on Android and iOS; it costs nothing
# until a debugger attaches.
target_compile_definitions(rnqjs_engine PUBLIC JS_ENABLE_DEBUGGER=${RNQJS_DEBUGGER_INTERFACE})
if(RNQJS_APP_AOT STREQUAL "profile")
  target_compile_definitions(rnqjs_engine PUBLIC QJS_AOT_PROFILE=1)
elseif(RNQJS_APP_AOT STREQUAL "compile")
  target_compile_definitions(rnqjs_engine PUBLIC QJS_AOT=1)
  target_sources(rnqjs_engine PRIVATE "${RNQJS_AOT_UNIT}")
  target_include_directories(rnqjs_engine PRIVATE "${RNQJS_AOT_UNIT_DIR}")
  # Floating-point results equal the interpreter's: no fused multiply-add.
  set_source_files_properties("${RNQJS_AOT_UNIT}" PROPERTIES COMPILE_OPTIONS "-ffp-contract=off;-w")
  # The unit calls the engine's stubs with clang's preserve_most convention,
  # keeping live values in registers such as r10 across the call. In a shared
  # library those calls go through the PLT, and a lazily bound PLT entry runs
  # the dynamic linker's resolver on its first call, which preserves only the
  # argument registers. Binding every symbol at load time leaves the PLT entry
  # a jump that touches r11 alone, which preserve_most allows.
  if(NOT APPLE AND NOT WIN32)
    target_link_options(rnqjs_engine PRIVATE "LINKER:-z,now")
  endif()
endif()
target_compile_definitions(rnqjs_engine
  PRIVATE _GNU_SOURCE BUILDING_QJS_SHARED
          NAPI_EXPERIMENTAL NODE_API_EXPERIMENTAL_NOGC_ENV_OPT_OUT USE_HOST_OBJECT
  INTERFACE USING_QJS_SHARED)
set_source_files_properties("${RNQJS_NAPI_DIR}/cpp/vendor/quickjs-api.c"
  PROPERTIES COMPILE_OPTIONS
    "-include;${RNQJS_NAPI_DIR}/cpp/compat/qjs_custom_compat.h;-include;${RNQJS_NAPI_DIR}/include/rnqjs_napi.h")
set_target_properties(rnqjs_engine PROPERTIES
  C_STANDARD 11
  OUTPUT_NAME rnquickjs
  # The JSI glue reaches engine functions quickjs.h does not mark for export.
  WINDOWS_EXPORT_ALL_SYMBOLS ON
  MACOSX_RPATH ON
  INSTALL_NAME_DIR "@rpath"
  BUILD_WITH_INSTALL_NAME_DIR ON)
if(MSVC)
  target_compile_options(rnqjs_engine PRIVATE /std:c11 /experimental:c11atomics)
endif()
if(WIN32)
  # <sys/queue.h> for the Node-API layer.
  target_include_directories(rnqjs_engine PRIVATE "${RNQJS_NAPI_DIR}/cpp/compat/win32")
else()
  # PUBLIC: the glue loads libraries too (the ICU loader, Node-API addons).
  target_link_libraries(rnqjs_engine PRIVATE m PUBLIC ${CMAKE_DL_LIBS})
  # The thread flags themselves, not Threads::Threads: react-native-gpui's
  # prebuilt runtime defines a Threads::Threads that links all of its core.
  find_package(Threads REQUIRED)
  target_link_libraries(rnqjs_engine PRIVATE ${CMAKE_THREAD_LIBS_INIT})
endif()

# packaging copies the library next to the executable (desktop/runtime-files.js),
# which finds it where this build left it.
set(RNQJS_DESKTOP_LIB_DIR
  "${CMAKE_CURRENT_LIST_DIR}/build/lib/$<IF:$<CONFIG:Debug>,debug,release>")
add_custom_command(TARGET rnqjs_engine POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "${RNQJS_DESKTOP_LIB_DIR}"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "$<TARGET_FILE:rnqjs_engine>" "${RNQJS_DESKTOP_LIB_DIR}")

# --- the JSI glue -----------------------------------------------------------
set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_SOURCES
  "${RNQJS_ROOT}/src/bytecode/QuickJSBytecode.cpp"
  "${RNQJS_ROOT}/src/module/QuickJSCompat.cpp"
  "${RNQJS_ROOT}/src/module/QuickJSModule.cpp"
  "${RNQJS_ROOT}/src/runtime/QuickJSRuntime.cpp"
  "${RNQJS_ROOT}/src/runtime/QuickJSRuntimeFactory.cpp"
  "${RNQJS_ROOT}/src/runtime/QuickJSInstance.cpp"
  "${CMAKE_CURRENT_LIST_DIR}/GpuiQuickJSEngine.cpp"
  "${CMAKE_CURRENT_LIST_DIR}/QuickJSNodeApiHost.cpp"
  "${CMAKE_CURRENT_LIST_DIR}/QuickJSNodeAddons.cpp")
set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_INCLUDE_DIRS
  "${RNQJS_ROOT}/src/bytecode"
  "${RNQJS_ROOT}/src/module"
  "${RNQJS_ROOT}/src/runtime"
  "${QUICKJS_DIR}"
  "${RNQJS_NAPI_DIR}/include"
  "${CMAKE_CURRENT_LIST_DIR}"
  "${RNQJS_GENERATED_DIR}")
set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_DEFINITIONS
  "RNQJS_VERSION=\"${RNQJS_VERSION}\""
  USING_QJS_SHARED
  JS_ENABLE_DEBUGGER=${RNQJS_DEBUGGER_INTERFACE}
  NAPI_EXPERIMENTAL
  NODE_API_EXPERIMENTAL_NOGC_ENV_OPT_OUT
  RNQJS_BYTECODE_LAZY=0
  ${RNQJS_APP_DEFINES})
if(RNQJS_APP_VM STREQUAL "register")
  set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_DEFINITIONS QJS_REGVM=1)
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_DEFINITIONS QJS_NAN_BOXING64=1)
  endif()
endif()
if(RNQJS_APP_AOT STREQUAL "profile")
  set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_SOURCES
    "${RNQJS_ROOT}/src/runtime/QuickJSAotProfile.cpp")
  set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_DEFINITIONS
    QJS_AOT_PROFILE=1 RNQJS_AOT_PROFILE=1)
elseif(RNQJS_APP_AOT STREQUAL "compile")
  set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_DEFINITIONS QJS_AOT=1)
endif()
set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_DEPS rnqjs_engine)

# --- Chrome DevTools Protocol -----------------------------------------------
# React Native DevTools, in debug builds (the app's "debugger" option forces it
# either way), as on Android and iOS. The protocol core is C and needs only the
# engine, so it is built into the engine library; the React side joins the glue.
if(RNQJS_APP_AOT STREQUAL "compile")
  set(RNQJS_ENABLE_CDP OFF)
elseif(RNQJS_APP_DEBUGGER STREQUAL "true")
  set(RNQJS_ENABLE_CDP ON)
elseif(RNQJS_APP_DEBUGGER STREQUAL "false")
  set(RNQJS_ENABLE_CDP OFF)
elseif(CMAKE_BUILD_TYPE STREQUAL "Debug")
  set(RNQJS_ENABLE_CDP ON)
else()
  set(RNQJS_ENABLE_CDP OFF)
endif()
if(RNQJS_ENABLE_CDP)
  target_sources(rnqjs_engine PRIVATE "${RNQJS_ROOT}/modules/cdp/quickjs-cdp.c")
  set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_SOURCES
    "${RNQJS_ROOT}/modules/cdp/react/QuickJSInspector.cpp")
  set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_INCLUDE_DIRS
    "${RNQJS_ROOT}/modules/cdp" "${RNQJS_ROOT}/modules/cdp/react")
  set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_DEFINITIONS
    RNQJS_ENABLE_CDP=1)
endif()

# --- QuickJS modules ----------------------------------------------------------
# Every QuickJS module the app depends on (a package declaring
# reactNativeQuickJSModule) with a desktop/ directory adds its sources to the
# glue above, and the registry names each module's install function so the
# linker keeps it.
execute_process(
  COMMAND "${RNQJS_NODE}" "${RNQJS_ROOT}/scripts/app-config.js"
          "${_rnqjs_app_root}" --format modules
  OUTPUT_VARIABLE _rnqjs_module_dirs
  ERROR_VARIABLE _rnqjs_app_config_error
  RESULT_VARIABLE _rnqjs_app_config_rc)
if(NOT _rnqjs_app_config_rc EQUAL 0)
  message(FATAL_ERROR "${_rnqjs_app_config_error}")
endif()
string(REPLACE "\n" ";" _rnqjs_module_dirs "${_rnqjs_module_dirs}")
set(_rnqjs_registry_args "")
foreach(_rnqjs_module_dir IN LISTS _rnqjs_module_dirs)
  if(_rnqjs_module_dir STREQUAL "")
    continue()
  endif()
  if(NOT EXISTS "${_rnqjs_module_dir}/desktop/CMakeLists.txt")
    message(WARNING
      "QuickJS module ${_rnqjs_module_dir} has no desktop/ build; it is not "
      "installed on desktop")
    continue()
  endif()
  get_filename_component(_rnqjs_module_name "${_rnqjs_module_dir}" NAME)
  add_subdirectory("${_rnqjs_module_dir}/desktop"
    "rnqjs-modules/${_rnqjs_module_name}")
  list(APPEND _rnqjs_registry_args --dir "${_rnqjs_module_dir}")
endforeach()
if(_rnqjs_registry_args)
  execute_process(
    COMMAND "${RNQJS_NODE}" "${RNQJS_ROOT}/scripts/generate-module-registry.js"
            ${_rnqjs_registry_args}
            --out "${RNQJS_GENERATED_DIR}/QuickJSGeneratedModules.cpp" --quiet
    RESULT_VARIABLE _rnqjs_registry_rc)
  if(NOT _rnqjs_registry_rc EQUAL 0)
    message(FATAL_ERROR "generating the QuickJS module registry failed")
  endif()
  set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_SOURCES
    "${RNQJS_GENERATED_DIR}/QuickJSGeneratedModules.cpp")
  set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_DEFINITIONS
    RNQJS_GENERATED_MODULES=1)
endif()
