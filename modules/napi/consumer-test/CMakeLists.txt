# Copyright (c) Ammar Ahmed.
#
# Proves modules/napi's dependency contract by being a SECOND, SEPARATE
# consumer of it.
#
# The assertion this file makes is in what is absent. There is no
# target_include_directories() here, no -I for vendor/quickjs-ng, no reference
# to cpp/vendor. Everything example_addon.c and main.c need arrives through
# the single `target_link_libraries(... rnqjs_napi)` below, via rnqjs_napi's
# PUBLIC include directory. If someone makes modules/napi depend on a header
# it does not export, this target stops compiling.
#
# Built as part of the host build (see the root CMakeLists.txt) and run by
# ctest as `napi_consumer_contract`.

add_executable(rnqjs_napi_consumer
  "${CMAKE_CURRENT_LIST_DIR}/example_addon.c"
  "${CMAKE_CURRENT_LIST_DIR}/main.c"
)

# NODE_GYP_MODULE_NAME is what node-gyp defines for a real addon; NAPI_MODULE
# uses it. Setting it here keeps example_addon.c identical to the source you
# would write for Node.
target_compile_definitions(rnqjs_napi_consumer PRIVATE
  NODE_GYP_MODULE_NAME=example_addon
  BUILDING_NODE_EXTENSION)

target_link_libraries(rnqjs_napi_consumer PRIVATE rnqjs_napi)

set_target_properties(rnqjs_napi_consumer PROPERTIES C_STANDARD 11)

add_test(NAME napi_consumer_contract COMMAND rnqjs_napi_consumer)
