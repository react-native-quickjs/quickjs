require "json"

package = JSON.parse(File.read(File.join(__dir__, "package.json")))

# The consuming app's existing package.json is the cross-platform opt-in. The
# package's own manifest describes the library, so read from CocoaPods'
# installation root rather than __dir__ here.
consumer_roots = [Pathname.new(Pod::Config.instance.installation_root.to_s)]
# The app's options: the "react-native-quickjs" key of its package.json,
# resolved and checked by the script Android and desktop use as well.
app_config_json = `node "#{File.join(__dir__, "scripts", "app-config.js")}" "#{consumer_roots[0]}"`
raise "[ReactNativeQuickJS] invalid \"react-native-quickjs\" options in package.json" unless $?.success?
app_config = JSON.parse(app_config_json)
register_vm = app_config["vm"] == "register"
if register_vm && ENV["RNQJS_REGISTER_VM_MOBILE"] != "1"
  # The same refusal cmake/quickjs.cmake makes for Android: production mobile
  # builds are stack-VM only for now.
  raise "[ReactNativeQuickJS] \"vm\": \"register\" is not supported on iOS yet " \
        "(RNQJS_REGISTER_VM_MOBILE=1 tries it anyway)"
end

# Compiled code and WebAssembly. An iOS app cannot map executable memory, so the
# engine's compiler ("jit") is not for iOS, and WebAssembly modules are
# interpreted unless they were compiled with the app ("wasm.modules"). Ahead of
# time, the compiler runs in the simulator of an arm64 Mac ("aot.mode":
# "profile"), and the code it leaves behind is linked into the app ("compile",
# react_native_quickjs_add_aot_unit), in every configuration but Debug.
aot = app_config["aot"]
aot_jit = register_vm && aot["mode"] != "off"
aot_profile = aot_jit && aot["mode"] == "profile"
wasm = app_config["wasm"]["enabled"]
engine_options = app_config["engine"]
Pod::UI.puts "[ReactNativeQuickJS] \"jit\" has no effect on iOS" if app_config["jit"]["enabled"]
code_defines = []
if aot_jit || wasm
  engine_id = `node "#{File.join(__dir__, "scripts", "aot", "jit.js")}" engine-id --project "#{consumer_roots[0]}"`.strip
  raise "[ReactNativeQuickJS] this engine has no compiled code or WebAssembly" unless $?.success?
  code_defines = ["QJS_AOT=1", "QJS_JIT=1", "QJS_JIT_BUILD_ID=\\\"#{engine_id}\\\"", "QJS_WASM_BUILD_ID=\\\"#{engine_id}\\\""]
  if wasm
    simd = app_config["wasm"]["simd"] ? 1 : 0
    gc = app_config["wasm"]["gc"] ? 1 : 0
    code_defines += ["QJS_WASM=1", "QJS_WASM_SIMD=#{simd}", "QJS_WASM_GC=#{gc}", "QJS_WASM_GUARD=0"]
  end
end
release_defines = code_defines.dup
release_defines << "QJS_JIT_AHEAD=1" if (aot_jit || wasm) && !aot_profile
release_defines << (aot_profile ? "RNQJS_AOT_CODE=1" : "RNQJS_AOT_UNIT=1") if aot_jit
debug_defines = wasm ? code_defines + ["QJS_JIT_AHEAD=1"] : []
debugger_off = app_config["debugger"] == false
vm_defines = register_vm ? ["QJS_REGVM=1", "QJS_NAN_BOXING64=1"] : []

# The engine compiled here is engine/quickjs-ng: the submodule, our fork of quickjs-ng (branch develop, see engine/README.md). The npm
# package ships the files of it the build needs (package.json "files").
#
# One existence check remains, because a wrong `files` entry in package.json
# still produces a tarball without these sources, and a missing-source failure
# at `pod install` is far cheaper to read than the hundreds of compiler errors
# it becomes otherwise.
quickjs_dir = File.join(__dir__, "engine", "quickjs-ng")
unless File.exist?(File.join(quickjs_dir, "quickjs.c"))
  raise "[ReactNativeQuickJS] engine/quickjs-ng is missing. Run: git submodule update --init --recursive"
end

Pod::Spec.new do |s|
  s.name         = "ReactNativeQuickJS"
  s.version      = package["version"]
  s.summary      = package["description"]
  s.homepage     = package["homepage"]
  s.license      = package["license"]
  s.authors      = package["author"]

  s.platforms    = { :ios => min_ios_version_supported }
  s.source       = { :git => package["repository"]["url"], :tag => "v#{s.version}" }

  # Only the engine's library sources are named: the submodule also holds programs with a main() (qjs.c, qjsc.c, run-test262.c, the
  # tests), which must not be compiled into the pod. The header globs are harmless: a header is compiled only where it is included.
  sources = [
    "apple/*.{h,mm}",
    "src/**/*.{h,cpp}",
    # The Chrome DevTools Protocol backend. quickjs-cdp.c needs only
    # <quickjs.h>; react/ needs jsinspector-modern and folly, which the
    # React-jsinspector dependency below provides.
    "modules/cdp/*.{h,c}",
    "modules/cdp/react/*.{h,cpp}",
    "engine/quickjs-ng/*.h",
    # libregexp.c #includes libregexp-backtrack.c.inc twice, to build the 8-bit
    # and 16-bit matchers, so the .inc has to be copied too.
    "engine/quickjs-ng/*.inc",
    "engine/quickjs-ng/quickjs.c",
    "engine/quickjs-ng/libregexp.c",
    "engine/quickjs-ng/libunicode.c",
    "engine/quickjs-ng/dtoa.c",
  ]
  if aot_jit || wasm
    # What it takes to run compiled code; the rest is the compiler, which only
    # the build that trains has.
    sources += ["engine/quickjs-ng/jit/*.h"]
    sources += (aot_profile ? %w[*] : %w[mem ins regexp]).map { |part| "engine/quickjs-ng/quickjs-jit-#{part}.c" }
  end
  if wasm
    parts = %w[parse build code] + (aot_profile ? %w[opt] : [])
    sources += parts.map { |part| "engine/quickjs-ng/quickjs-wasm-#{part}.c" }
  end
  s.source_files = sources

  # Consumers only ever need the C factory entry point.
  s.public_header_files = "apple/RCTQuickJSInstanceFactory.h"

  # DEFINES_MODULE makes CocoaPods emit a module map even though this builds as
  # a static library, which is what lets an app's AppDelegate.swift write
  # `import ReactNativeQuickJS`.
  s.module_name = "ReactNativeQuickJS"

  # Expo's ExpoModulesJSI is a prebuilt dynamic framework that resolves JSI from
  # the flat namespace when it loads. Two of the symbols it needs come from
  # React-jsi and nothing linked statically into the app refers to them, so the
  # linker drops both and dyld kills the app before main() with
  # "symbol not found in flat namespace '__ZTIN8facebook3jsi13MutableBufferE'".
  #
  # Both are named, not just the destructor: ld64 dead-strips per atom rather
  # than per object file, so keeping the destructor does not keep the typeinfo
  # sitting beside it in the same object.
  #
  # Plain React Native never loads JSI dynamically and does not need this; there
  # it retains two symbols nothing asks for.
  linker_flags = "$(inherited) " \
    "-Wl,-u,__ZN8facebook3jsi13MutableBufferD2Ev " \
    "-Wl,-u,__ZTIN8facebook3jsi13MutableBufferE"
  if aot_jit || wasm
    # The engine refers weakly to what a compiled unit defines; the linker wants
    # to be told that a name may stay undefined.
    units = File.read(File.join(quickjs_dir, "quickjs.c"))
      .scan(/\b(qjs_aot_\w+)(?:\[\]|\([^;{]*\))?\s*__attribute__\(\(weak\)\)/).flatten.uniq
    linker_flags += (units + ["qjs_jit_unit", "qjs_wasm_unit"]).map { |name| " -Wl,-U,_#{name}" }.join
  end
  s.user_target_xcconfig = { "OTHER_LDFLAGS" => linker_flags }

  s.pod_target_xcconfig = {
    "DEFINES_MODULE" => "YES",
    # The interpreter recurses on the native stack: one JavaScript call is one
    # JS_CallInternal frame. Unoptimized that frame is around 10 KB, so on
    # React Native's JavaScript thread only about 80 JavaScript calls fit --
    # too few for React to render, and a Debug app comes up blank or reports
    # "Maximum call stack size exceeded" from whichever library recurses first.
    #
    # Debug only: Release already optimizes, and forcing a level there would
    # override the -Os the rest of the pods are built with. This covers the
    # whole pod rather than the engine alone, which CocoaPods gives no way to
    # single out, so the JSI layer is optimized in a Debug app too -- this
    # project's own debugging is done through the host CMake build, which is
    # left unoptimized.
    "GCC_OPTIMIZATION_LEVEL[config=Debug]" => "2",
    # The same directory the sources above come from: headers and translation units from one copy of the engine.
    "HEADER_SEARCH_PATHS" =>
      "\"$(PODS_TARGET_SRCROOT)/src/bytecode\" " \
      "\"$(PODS_TARGET_SRCROOT)/src/module\" " \
      "\"$(PODS_TARGET_SRCROOT)/src/runtime\" " \
      "\"$(PODS_TARGET_SRCROOT)/engine/quickjs-ng\" " \
      "\"$(PODS_TARGET_SRCROOT)/modules/cdp\" " \
      "\"$(PODS_TARGET_SRCROOT)/modules/cdp/react\"",
    "GCC_C_LANGUAGE_STANDARD" => "gnu11",
    "CLANG_CXX_LANGUAGE_STANDARD" => "c++20",
    # JS_ENABLE_DEBUGGER must agree with cmake/quickjs.cmake, which defaults it
    # on for the host and Android builds. quickjs.h declares the debugger entry
    # points either way, so a build that compiles them out fails at link rather
    # than at the call site.
    #
    # RNQJS_ENABLE_CDP is absent on purpose: undefined means no DevTools
    # backend, and react_native_quickjs_post_install defines it for debug only.
    #
    # An AOT build has no debugger interface: code compiled ahead of time
    # belongs to an engine built without it.
    "GCC_PREPROCESSOR_DEFINITIONS" =>
      (["$(inherited) _GNU_SOURCE=1 JS_ENABLE_DEBUGGER=#{aot_jit || debugger_off ? 0 : 1}"] +
        vm_defines + release_defines + engine_options["defines"] + app_config["defines"]).join(" "),
    "USE_HEADERMAP" => "YES",
  }.merge(
    aot_jit ? {
      "GCC_PREPROCESSOR_DEFINITIONS[config=Debug]" =>
        (["$(inherited) _GNU_SOURCE=1 JS_ENABLE_DEBUGGER=#{debugger_off ? 0 : 1}"] +
          vm_defines + debug_defines + engine_options["defines"] + app_config["defines"]).join(" "),
    } : {}
  )

  # quickjs builds warning-clean upstream, but not under React Native's flags.
  # "engine.cflags" reach the rest of the pod as well: CocoaPods has one set of flags.
  s.compiler_flags = (%w[-Wno-unused-parameter -Wno-unused-variable -Wno-sign-compare -Wno-implicit-fallthrough] +
    engine_options["cflags"]).join(" ")

  # The Hermes compatibility shim, opt-in.
  #
  # modules/hermes-compat publishes a source-compatible <hermes/hermes.h> whose
  # makeHermesRuntime() returns a QuickJS-backed runtime, so react-native-worklets
  # -- and so react-native-reanimated -- build and run unmodified.
  #
  # On by default: react-native-worklets does not build without it, and neither
  # does react-native-reanimated, which is most apps. RNQJS_HERMES_COMPAT=0 in
  # the Podfile, or "hermesCompat": false in package.json, turns it off.
  #
  # react_native_quickjs_post_install puts these headers on every pod's header
  # search path, so any library feature-detecting with
  # __has_include(<hermes/hermes.h>) believes this is a Hermes app -- which is
  # the point: what it then calls is this engine.
  hermes_compat =
    if ENV.key?("RNQJS_HERMES_COMPAT")
      ENV["RNQJS_HERMES_COMPAT"] != "0"
    else
      app_config["hermesCompat"] != false
    end

  # The shim is source-compatible with Hermes, not ABI-compatible. With the
  # hermes-engine pod also installed the target has two <hermes/hermes.h> on one
  # search path and two definitions of makeHermesRuntime on one link line, and
  # pod ordering decides which wins. use_hermes() is what decides whether that
  # pod is there, so ask it rather than reading ENV["USE_HERMES"]: React Native
  # sets that pod up from use_hermes(), which never consults that variable.
  #
  # Skipped rather than raised. Now that the shim is on by default this is
  # reached by installing the package and running pod install before
  # `npx react-native-quickjs install` has edited the Podfile -- a normal step
  # in setting the package up, and no place to abort.
  if hermes_compat && defined?(use_hermes) && use_hermes()
    Pod::UI.warn(
      "[ReactNativeQuickJS] the Hermes compatibility shim was skipped because " \
      "the hermes-engine pod is installed. Add use_quickjs! to the Podfile " \
      "(`npx react-native-quickjs install` does it) and run pod install again."
    )
    hermes_compat = false
  end

  if hermes_compat
    s.subspec "HermesCompat" do |ss|
      ss.source_files = [
        "modules/hermes-compat/src/*.cpp",
        "modules/hermes-compat/include/**/*.h",
      ]

      # Private on purpose. This pod sets DEFINES_MODULE, so a public header
      # joins ReactNativeQuickJS-umbrella.h, which Clang compiles as Objective-C
      # while building the module -- and <hermes/hermes.h> reaches <cstdint>,
      # which that compile cannot resolve. CocoaPods would also install them
      # under Headers/Public/ReactNativeQuickJS/hermes/, so <hermes/hermes.h>
      # would not resolve for a consumer either.
      #
      # react_native_quickjs_post_install puts the source directory itself on
      # every pod's header search path instead, which is what worklets needs.
      ss.private_header_files = "modules/hermes-compat/include/**/*.h"

      ss.pod_target_xcconfig = {
        # Our own sources include <hermes/hermes.h> and
        # <hermes-compat/Diagnostics.h> from the source tree.
        "HEADER_SEARCH_PATHS" =>
          "$(inherited) \"$(PODS_TARGET_SRCROOT)/modules/hermes-compat/include\"",
        # Unconditional, not tied to the configuration: RNWorklets.podspec sets
        # HERMES_ENABLE_DEBUGGER=1 for every Debug build regardless of
        # USE_HERMES, so a Debug worklets references enableDebugging and needs
        # it defined. Safe only because no member declaration in the shim's
        # headers is conditional on this macro.
        "GCC_PREPROCESSOR_DEFINITIONS" => "$(inherited) HERMES_ENABLE_DEBUGGER=1",
      }
    end
  end

  install_modules_dependencies(s)

  s.dependency "React-jsi"
  s.dependency "React-cxxreact"
  s.dependency "React-RuntimeCore"
  add_dependency(s, "React-jsitooling", :framework_name => "JSITooling")
  add_dependency(s, "React-jsinspector", :framework_name => "jsinspector_modern")
end
