# react-native-gpui desktop: the module's sources are compiled into the QuickJS
# engine's JSI glue (see @react-native-quickjs/quickjs desktop/CMakeLists.txt,
# which includes this file for every QuickJS module the app depends on).
get_filename_component(_rnqjs_te_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_SOURCES
  "${_rnqjs_te_root}/cpp/TextEncodingModule.cpp"
  "${_rnqjs_te_root}/cpp/TextEncodingPlatform.cpp")
set_property(GLOBAL APPEND PROPERTY RN_GPUI_JS_ENGINE_INCLUDE_DIRS
  "${_rnqjs_te_root}/cpp")
