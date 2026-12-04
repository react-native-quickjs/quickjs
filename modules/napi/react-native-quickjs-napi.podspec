require "json"

package = JSON.parse(File.read(File.join(__dir__, "package.json")))

# --- locating the engine package -------------------------------------------
#
# This module compiles against the engine's headers (common/ for the module ABI,
# vendor/quickjs-rel/ for quickjs itself), so it has to know where
# @react-native-quickjs/quickjs actually is.
#
# That path used to be hardcoded as
# "$(PODS_ROOT)/../../node_modules/react-native-quickjs", which was wrong three
# ways. The package is scoped, so that directory does not exist under the name
# it assumed. A monorepo, a yarn `nohoist`, or pnpm's layout puts node_modules
# somewhere else entirely. And because it was a build-setting string rather than
# something evaluated at install time, being wrong surfaced as a missing-header
# error in the middle of a compile instead of at `pod install`, where the cause
# is one line away.
#
# Resolved with node, the same way android/build.gradle already resolves
# react-native.
rnqjs_root = begin
  script = "require.resolve('@react-native-quickjs/quickjs/package.json', " \
           "{paths: [process.argv[1]]})"
  out = IO.popen(
    ["node", "--print", script, __dir__], :err => File::NULL, &:read
  ).to_s.strip

  if !out.empty?
    File.dirname(out)
  else
    # In THIS repository the engine is the workspace root, and yarn does not
    # link a workspace root into its own node_modules -- so require.resolve
    # genuinely cannot see it and this is the normal path for local development,
    # not an error case. Walk up looking for the right package.json.
    dir = __dir__
    found = nil
    while found.nil? && dir != "/"
      manifest = File.join(dir, "package.json")
      if File.exist?(manifest) &&
         JSON.parse(File.read(manifest))["name"] == "@react-native-quickjs/quickjs"
        found = dir
      end
      dir = File.dirname(dir)
    end
    found
  end
end

if rnqjs_root.nil?
  raise <<~MSG
    [#{File.basename(__FILE__, ".podspec")}] cannot find @react-native-quickjs/quickjs.

    This module compiles against the engine's headers and cannot build without
    it. Install it alongside this module:

      yarn add @react-native-quickjs/quickjs
  MSG
end

Pod::Spec.new do |s|
  s.name         = "react-native-quickjs-napi"
  s.version      = package["version"]
  s.summary      = package["description"]
  s.license      = package["license"]
  s.author       = package["author"] || "Ammar Ahmed"
  s.homepage     = package["homepage"] || "https://github.com/ammarahm-ed/react-native-quickjs"
  s.platforms    = { :ios => "15.1" }
  s.source       = { :git => ".", :tag => "#{s.version}" }

  # Compiled from source into the app alongside the engine. Node-API addons on
  # npm ship prebuilt .node binaries; those are NOT usable here -- see
  # README.md, "Static linking, not .node files".
  s.source_files = "cpp/**/*.{h,c}", "include/**/*.h", "ios/**/*.{h,m,mm}"

  # The dependency contract. An addon that depends on this pod gets Node's own
  # js_native_api.h / node_api.h on its include path and nothing else: the
  # implementation's internals under cpp/ are not public.
  s.public_header_files = "include/*.h"
  s.header_mappings_dir = "include"

  # cpp/rnqjs_napi_ext.inc is #included by quickjs-api.c, not compiled on its
  # own, and CocoaPods would otherwise try to compile it.
  s.preserve_paths = "cpp/rnqjs_napi_ext.inc"
  s.exclude_files  = "cpp/rnqjs_napi_ext.inc"

  s.pod_target_xcconfig = {
    "CLANG_CXX_LANGUAGE_STANDARD" => "c++20",
    "GCC_C_LANGUAGE_STANDARD" => "c11",
    # NAPI_EXPERIMENTAL: the implementation must define every symbol an addon at
    # any version level might reference. NODE_API_EXPERIMENTAL_NOGC_ENV_OPT_OUT
    # keeps node_api_basic_env identical to napi_env -- see CMakeLists.txt.
    "GCC_PREPROCESSOR_DEFINITIONS" =>
      "$(inherited) NAPI_EXPERIMENTAL=1 NODE_API_EXPERIMENTAL_NOGC_ENV_OPT_OUT=1",
    "HEADER_SEARCH_PATHS" =>
      '"$(PODS_TARGET_SRCROOT)/include" ' \
      '"$(PODS_TARGET_SRCROOT)/cpp/vendor" ' \
      '"$(PODS_TARGET_SRCROOT)/cpp" ' \
      "\"#{rnqjs_root}/vendor/quickjs-rel\"",
  }

  # Public consumers get the headers; the engine comes from the main pod.
  s.user_target_xcconfig = {
    "HEADER_SEARCH_PATHS" => '"$(PODS_ROOT)/Headers/Public/react-native-quickjs-napi"',
  }

  # NOT React-jsi: this module does not go through JSI. Node-API is itself a C
  # API over an engine, so a JSI intermediary would have nothing to translate.
  s.dependency "ReactNativeQuickJS"
end
