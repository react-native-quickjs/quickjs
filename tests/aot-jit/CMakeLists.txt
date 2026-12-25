# The app of run.mjs: this package's runtime as an app has it, the engine in a
# static library, built once to train and once to ship.
#
#   cmake -DRNQJS_ENGINE_OPTIONS=AOT=profile
#   cmake -DRNQJS_ENGINE_OPTIONS=AOT=compile -DRNQJS_APP_ROOT=<app>
cmake_minimum_required(VERSION 3.20)
project(aot-jit-app C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)

set(QJS_REGVM ON)
include("${ROOT}/cmake/quickjs.cmake")
include("${ROOT}/cmake/jsi.cmake")

add_executable(aot-jit-app
  app.cpp
  "${ROOT}/src/bytecode/QuickJSBytecode.cpp"
  "${ROOT}/src/module/QuickJSCompat.cpp"
  "${ROOT}/src/module/QuickJSModule.cpp"
  "${ROOT}/src/runtime/QuickJSAotCode.cpp"
  "${ROOT}/src/runtime/QuickJSAotSession.cpp"
  "${ROOT}/src/runtime/QuickJSRuntime.cpp"
  "${ROOT}/src/runtime/QuickJSRuntimeFactory.cpp")
target_include_directories(aot-jit-app PRIVATE
  "${ROOT}/src/bytecode" "${ROOT}/src/module" "${ROOT}/src/runtime")
target_link_libraries(aot-jit-app PRIVATE jsi quickjs)
target_compile_definitions(aot-jit-app PRIVATE ${RNQJS_PLAN_HOST_DEFINES})

add_executable(qjsc "${ROOT}/tools/bytecode/qjsc.c")
target_link_libraries(qjsc PRIVATE quickjs)
