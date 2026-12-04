# Android build for react-native-quickjs-napi.
#
# This module has no Android platform layer: node-api is pure C over the
# engine and calls nothing on the Java side. So unlike modules/text-encoding
# and modules/intl there is no `<snake>_platform` shared library, no JNI, and
# no Kotlin bridge on the call path -- NapiPackage exists only so the package
# can be autolinked into an app.
#
# What this file does provide is the CONSUMABLE TARGET. Another module's
# android/CMakeLists.txt reaches it like this:
#
#   add_subdirectory(
#     "${REACT_NATIVE_QUICKJS_DIR}/modules/napi" rnqjs_napi_build)
#   target_link_libraries(my_addon rnqjs_napi)
#
# `rnqjs_napi` carries its own PUBLIC include directory, so that one line is
# the whole dependency declaration -- see ../consumer-test, which is compiled
# exactly that way and proves it.

cmake_minimum_required(VERSION 3.20)
project(rnqjs_napi_android)

if(NOT DEFINED REACT_NATIVE_QUICKJS_DIR)
  set(REACT_NATIVE_QUICKJS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../.."
      CACHE PATH "Path to the react-native-quickjs package")
endif()

# The engine target `quickjs` must already exist (the app's main build defines
# it via cmake/quickjs.cmake). Failing loudly beats linking a second engine.
if(NOT TARGET quickjs)
  message(FATAL_ERROR
    "rnqjs_napi requires the `quickjs` target. Add react-native-quickjs's "
    "cmake/quickjs.cmake before this directory.")
endif()

add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/.." rnqjs_napi_shared)

# Hand the target name up so a parent scope can name it. add_subdirectory
# creates a child scope; without PARENT_SCOPE the name expands to nothing and
# the consumer silently links no module at all.
if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  set(RNQJS_MODULE_NAME rnqjs_napi PARENT_SCOPE)
  set(REACT_NATIVE_QUICKJS_DIR "${REACT_NATIVE_QUICKJS_DIR}" PARENT_SCOPE)
endif()
