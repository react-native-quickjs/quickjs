# react-native-gpui desktop: the module's sources, and the system-ICU backend in
# this directory, are compiled into the QuickJS engine's JSI glue (see
# @react-native-quickjs/quickjs desktop/CMakeLists.txt, which includes this file
# for every QuickJS module the app depends on).
get_filename_component(_rnqjs_intl_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

# js/intl.js, embedded at configure time. Without a host qjsc of this exact
# engine build it is embedded as source and compiled on first use of Intl.
find_program(RNQJS_NODE node REQUIRED)
set(_rnqjs_intl_generated "${CMAKE_CURRENT_BINARY_DIR}/intl-generated")
execute_process(
  COMMAND "${RNQJS_NODE}" "${_rnqjs_intl_root}/scripts/embed-js.js"
          --out "${_rnqjs_intl_generated}"
  RESULT_VARIABLE _rnqjs_intl_rc
  OUTPUT_QUIET)
if(NOT _rnqjs_intl_rc EQUAL 0)
  message(FATAL_ERROR "intl: embedding js/intl.js failed")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${_rnqjs_intl_root}/js/intl.js"
  "${_rnqjs_intl_root}/scripts/embed-js.js")

file(GLOB _rnqjs_intl_desktop_sources CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_LIST_DIR}/*.cpp")
set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_SOURCES
  "${_rnqjs_intl_root}/cpp/IntlModule.cpp"
  "${_rnqjs_intl_root}/cpp/IntlPlatform.cpp"
  "${_rnqjs_intl_root}/cpp/IntlNumberParts.cpp"
  "${_rnqjs_intl_root}/cpp/IntlModuleJSI.cpp"
  ${_rnqjs_intl_desktop_sources})
set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_INCLUDE_DIRS
  "${_rnqjs_intl_root}/cpp"
  "${CMAKE_CURRENT_LIST_DIR}"
  "${_rnqjs_intl_generated}")
if(_rnqjs_intl_desktop_sources)
  set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_DEFINITIONS
    RNQJS_INTL_DESKTOP_PLATFORM=1)
endif()
