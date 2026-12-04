# Copyright (c) Ammar Ahmed.
#
# This source code is licensed under the MIT license found in the
# LICENSE file in the root directory of this source tree.
#
# The Node-API (node-api / N-API) implementation over QuickJS.
#
# Unlike modules/text-encoding and modules/intl this module does NOT go through
# JSI. Node-API is itself a C API over an engine, so a JSI intermediary would
# add a translation layer with nothing to translate. cpp/vendor/quickjs-api.c
# calls quickjs.h directly.
#
# Consumers:
#   - tests/napi                 (host test harness, runs Node's own suite)
#   - android/CMakeLists.txt     (via the module registry)
#   - react-native-quickjs-napi.podspec
#
# Deliberately NOT done here: nothing in this target references React Native,
# JSI, or libuv. The event loop, async work and threadsafe-function parts of
# node-api (test/node-api in Node's tree) are out of scope; see
# docs/napi-port.md.

cmake_minimum_required(VERSION 3.20)

set(RNQJS_NAPI_DIR "${CMAKE_CURRENT_LIST_DIR}")

add_library(rnqjs_napi STATIC
  "${RNQJS_NAPI_DIR}/cpp/vendor/quickjs-api.c"
)

# PUBLIC: `include/` is the dependency contract -- Node's own js_native_api.h,
# js_native_api_types.h, node_api.h and node_api_types.h, copied verbatim from
# a Node 27.0 checkout. Anything linking rnqjs_napi compiles against exactly the
# headers Node ships, so an addon written for Node needs no source change.
# PRIVATE: the implementation's own headers, which are NOT part of the contract.
target_include_directories(rnqjs_napi
  PUBLIC  "$<BUILD_INTERFACE:${RNQJS_NAPI_DIR}/include>"
          "$<INSTALL_INTERFACE:include>"
  PRIVATE "${RNQJS_NAPI_DIR}/cpp/vendor"
          "${RNQJS_NAPI_DIR}/cpp/compat"
          "${RNQJS_NAPI_DIR}/cpp"
)

# The dual-engine conditionals that used to require __QJS_NG__ were removed
# from cpp/vendor/quickjs-api.c (`unifdef -D__QJS_NG__ -UUSE_MIMALLOC`);
# quickjs-ng is the only supported engine and mimalloc is not used. This makes
# the vendored file a FORK, not a copy -- see docs/napi-port.md.
#
# NAPI_EXPERIMENTAL on the IMPLEMENTATION build (never on an addon build) is
# what Node does too: the library must define every symbol any addon at any
# version level might reference, while an addon sees only the surface its own
# NAPI_VERSION selects. Without this, an addon built with -DNAPI_VERSION=10
# compiles and then fails at load with an unresolved symbol.
# NODE_API_EXPERIMENTAL_NOGC_ENV_OPT_OUT is Node's own documented opt-out
# (js_native_api_types.h:73-80). With NAPI_EXPERIMENTAL alone,
# node_api_basic_env becomes `const napi_env__*`, which is a compile-time
# discipline for "this API is safe to call from a GC finalizer". The vendored
# implementation predates that split and defines e.g. napi_get_last_error_info
# taking a plain napi_env, so enabling it produces ten conflicting-type errors.
# Opting out keeps the two types identical -- the ABI is unchanged, only the
# compile-time checking is given up. Restoring it is tracked in
# docs/napi-parity.md as a known gap, not a silent choice.
# USE_HOST_OBJECT compiles in napi_create_host_object /
# napi_get_host_object_data / napi_is_host_object and the exotic-methods class
# behind them. These are Node's own NAPI_EXPERIMENTAL API, not an extension of
# ours -- include/js_native_api_types.h is diff-identical to Node 27.0's and
# already declares the napi_host_object_*_cb typedefs, so the types were always
# on a consumer's include path while the functions were not compiled at all.
target_compile_definitions(rnqjs_napi PRIVATE
  NAPI_EXPERIMENTAL
  NODE_API_EXPERIMENTAL_NOGC_ENV_OPT_OUT
  USE_HOST_OBJECT)

# Force-include the engine-drift shim so cpp/vendor/quickjs-api.c stays
# byte-identical to the tree it was copied from. See cpp/compat/README.md.
#
# rnqjs_napi.h is force-included for a different reason: it declares the four
# `jsr_*` extension functions, whose DEFINITIONS live part-way down
# cpp/vendor/quickjs-api.c. cpp/rnqjs_napi_ext.inc includes the header at the
# very END of the translation unit, which is too late -- clang reports
#   "attribute declaration must precede definition [-Wignored-attributes]"
# and, more importantly, NAPI_EXTERN's visibility("default") attribute is then
# ignored, so the symbols would be hidden in any build using
# -fvisibility=hidden. Force-including it puts the declarations first.
#
# The SHELL: prefix is load-bearing. CMake de-duplicates identical entries in
# COMPILE_OPTIONS, so listing `-include` twice as separate list items collapses
# to a single `-include a.h b.h`, which clang reads as "one -include plus one
# extra INPUT FILE" and fails with
#   cc: error: cannot specify -o when generating multiple output files
# SHELL: keeps each flag/argument pair together and exempt from de-duplication.
target_compile_options(rnqjs_napi PRIVATE
  "SHELL:-include ${RNQJS_NAPI_DIR}/cpp/compat/qjs_custom_compat.h"
  "SHELL:-include ${RNQJS_NAPI_DIR}/include/rnqjs_napi.h")

target_link_libraries(rnqjs_napi PUBLIC quickjs)

set_target_properties(rnqjs_napi PROPERTIES
  C_STANDARD 11
  POSITION_INDEPENDENT_CODE ON)

# --- the dependency contract, proven ---------------------------------------
#
# consumer-test/ compiles an addon and an embedder that include ONLY the
# public headers and link ONLY this target. Built by default: a contract that
# is opt-in to verify does not stay verified.

add_subdirectory("${RNQJS_NAPI_DIR}/consumer-test" rnqjs_napi_consumer_test)
