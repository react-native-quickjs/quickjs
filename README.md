<!-- GitHub strips <style> from SVG in Markdown, so the animated banner would
     render as a still here anyway — this points at the PNG. The SVG in
     docs/public/banner.svg is the source of truth and animates everywhere
     else. -->
<p align="center">
  <img src=".github/assets/banner.png"
       alt="react-native-quickjs"
       width="880">
</p>

<h1 align="center">react-native-quickjs</h1>

<p align="center">
  A <a href="https://github.com/quickjs-ng/quickjs">QuickJS</a> JSI runtime for
  React Native, compiled from source in every app.
</p>

<p align="center">
  <a href="https://www.npmjs.com/package/@react-native-quickjs/quickjs"><img
     alt="@react-native-quickjs/quickjs on npm"
     src="https://img.shields.io/npm/v/@react-native-quickjs/quickjs/alpha?color=cb3837"></a>
  <a href="LICENSE"><img alt="MIT licensed"
     src="https://img.shields.io/badge/license-MIT-blue"></a>
</p>

Provides a `jsi::Runtime` backed by quickjs-ng, and the `JSRuntimeFactory` glue
React Native uses to select it. The engine is compiled from source as part of
the app build. Neither Hermes nor JavaScriptCore is linked into the result.

> **Alpha.** See [Known limitations](#known-limitations). Breaking changes are
> expected.

## Requirements

- React Native **0.85 or newer**, New Architecture enabled
- iOS 15.1+ · Android 7.0+ (API 24)

## Install

```sh
npm install @react-native-quickjs/quickjs@alpha
npx react-native-quickjs install
cd ios && pod install
```

For Expo, add the config plugin instead and run `expo prebuild`:

```json
{ "expo": { "plugins": ["@react-native-quickjs/quickjs"] } }
```

`npx react-native-quickjs doctor` reports which parts are configured, and
`revert` puts the app back on Hermes.

The two sections below are the changes `install` makes. Follow them by hand if
you would rather, or if `install` reports a file it could not edit.

## iOS

**1. Podfile**

```ruby
require_relative '../node_modules/@react-native-quickjs/quickjs/scripts/react_native_quickjs_pods.rb'

target 'YourApp' do
  config = use_native_modules!

  use_quickjs!                       # must precede use_react_native!

  use_react_native!(:path => config[:reactNativePath])

  post_install do |installer|
    react_native_post_install(installer, config[:reactNativePath])
    react_native_quickjs_post_install(installer)   # must follow it
  end
end
```

`use_quickjs!` removes Hermes from the pod graph.
`react_native_quickjs_post_install` sets `USE_HERMES=false`, which stops release
builds compiling the bundle to Hermes bytecode.

**2. AppDelegate.swift**

```swift
import ReactNativeQuickJS

class ReactNativeDelegate: RCTDefaultReactNativeFactoryDelegate {
  override func createJSRuntimeFactory() -> JSRuntimeFactoryRef {
    jsrt_create_quickjs_factory()
  }
}
```

Then run `pod install`.

### Lazy JSON parsing (removed)

Lazy JSON parsing has been removed: `JSON.parse` is always eager, and the eager
parser is now faster than the lazy one was. A `react-native-quickjs.lazyJson`
key in `package.json` is ignored, and `JS_SetJSONLazyEnabled()` remains as a
no-op for API compatibility.

## Options

The app's `package.json` configures the engine on every platform, under the
`react-native-quickjs` key. Every key is optional; an unknown key or a value of
the wrong type fails the build. Options are read at build time, so rebuild
after changing them.

```json
"react-native-quickjs": {
  "vm": "stack",
  "debugger": "auto",
  "hermesCompat": true,
  "runtime": {
    "memoryLimit": 0,
    "stackSize": 0,
    "gc": { "defer": true, "idleGapMs": 120, "maxDeferralMs": 2000, "pressureBytes": 0 }
  }
}
```

| Key | Values | Default |
|---|---|---|
| `vm` | `"stack"` or `"register"`. `"register"` is desktop only for now, and needs clang. In an Android build it turns heap pointer tagging off in the app's manifest (`android:allowNativeHeapPointerTagging="false"`), which its values need. | `"stack"` |
| `debugger` | `"auto"` (debug builds only), `true`, `false`: the DevTools backend (Android, iOS) | `"auto"` |
| `featureFlags` | React Native feature flags by name (desktop), see below | `{}` |
| `hermesCompat` | The [Hermes compatibility](#hermes-compatibility) shim (Android, iOS) | `true` |
| `runtime.memoryLimit` | Heap limit in bytes, `0` for none | `0` |
| `runtime.stackSize` | JavaScript stack limit in bytes, `0` for the engine default | `0` |
| `runtime.gc.defer` | Defer collections to idle time | `true` |
| `runtime.gc.idleGapMs` | Idle gap before a deferred collection runs | `120` |
| `runtime.gc.maxDeferralMs` | Longest a collection is deferred | `2000` |
| `runtime.gc.pressureBytes` | Heap size past which a deferred collection stops waiting for idle, `0` to derive it | `0` |
| `bytecode.packed` | Write the register VM's release bytecode in its packed form, see [Bytecode bundles](#bytecode-bundles) (desktop) | `true` |
| `aot` | [Ahead-of-time compilation](#ahead-of-time-compilation) of the register VM | `{"mode": "off"}` |
| `jit` | [Compile hot functions while the app runs](#jit) (register VM; Android, desktop) | `false` |
| `wasm` | [WebAssembly](#webassembly) (register VM) | `false` |
| `engine` | [Switches of the engine's sources and compiler flags](#engine-switches) | `{}` |

`featureFlags` sets React Native feature flags on desktop (react-native-gpui),
by name, over the ones react-native-gpui sets itself:

```json
"react-native-quickjs": {
  "featureFlags": { "enableBridgelessArchitecture": true }
}
```

A name React Native does not declare, or a value of the wrong type, fails the
build. On Android and iOS the app sets feature flags in its own native code.

`RNQJS_HERMES_COMPAT=0|1` (iOS) and `-PrnqjsHermesCompat`, `-PrnqjsEnableCdp`
(Android) still override the file, for CI and local experiments.

## Android

**1. `android/gradle.properties`**

```properties
hermesEnabled=false
```

**2. `android/app/build.gradle`** — remove the engine selection block:

```diff
 dependencies {
     implementation("com.facebook.react:react-android")
-
-    if (hermesEnabled.toBoolean()) {
-        implementation("com.facebook.react:hermes-android")
-    } else {
-        implementation jscFlavor
-    }
 }
```

`libjsc.so` is about 10 MB per architecture. The build warns if either
dependency is still declared.

**3. `android/app/build.gradle`** — apply the Gradle script, as the last line:

```groovy
apply from: file("../../node_modules/@react-native-quickjs/quickjs/android/quickjs.gradle")
```

React Native strips the engine the app is not using, and with only two engines
to choose from it reads "not Hermes" as "delete `libhermesvm.so`" — the name the
Hermes compatibility shim has to carry for `react-native-worklets` to find it.
This script does the same removals, minus that one file, and fails the build if
a real Hermes ever reaches packaging.

**4. `MainApplication.kt`**

```kotlin
import com.reactnativequickjs.quickjs.QuickJSInstance

override val reactHost: ReactHost by lazy {
  getDefaultReactHost(
    context = applicationContext,
    packageList = PackageList(this).packages,
    jsRuntimeFactory = QuickJSInstance(),
  )
}
```

## Debugging

Chrome DevTools attaches over React Native's inspector: breakpoints, stepping,
call stacks, scope inspection and console. The backend is compiled into debug
builds and omitted from release builds.

## Bytecode bundles

Release builds compile the JavaScript bundle to QuickJS bytecode, which is what
the app then loads. Debug builds are untouched -- they load JavaScript from
Metro. There is nothing you need to configure.

The compiler is pinned to the engine by `BC_VERSION`, because bytecode is only
loadable by the engine build that produced it. If the two ever disagree the
build stops rather than shipping a bundle the app cannot read.

Set `RNQJS_BYTECODE=0` (iOS) or `-PrnqjsBytecode=false` (Android) to ship plain
JavaScript instead.

With `"vm": "register"`, release bytecode is written packed, which is under half
the size of the JavaScript it was compiled from. The plain form is about three
times as large, and an app starts about a millisecond sooner from it. To ship
the plain form:

```json
"react-native-quickjs": {
  "vm": "register",
  "bytecode": { "packed": false }
}
```

`RNQJS_BYTECODE_PACKED=0|1` overrides `bytecode.packed`. The engine loads both
forms, so nothing else changes.

### Babel preset

React Native's Babel preset rewrites syntax that QuickJS runs as written. The
package ships the same preset without those rewrites, which makes the bundle and
its bytecode smaller. It is optional: name it in `babel.config.js` in place of
`module:@react-native/babel-preset`, and start Metro once with `--reset-cache`.

```js
module.exports = {
  presets: ['module:@react-native-quickjs/quickjs/babel-preset'],
};
```

Private class members, `async` functions, destructuring, Unicode regular
expressions and named capture groups are left as written. The preset takes the
options of React Native's preset, and wraps the version the app has installed; a
rewrite that version cannot turn off stays on.

| Option | Default | |
| --- | --- | --- |
| `lowerBlockScoping` | `true` | Rewrite `let` and `const` to `var`. The bytecode is smaller that way. |

The bundle then needs an engine with this syntax. Keep React Native's preset for
an app that also ships with Hermes.

## Ahead-of-time compilation

With `"vm": "register"`, a release build can link machine code for the app's hot
functions. The engine's own compiler makes it, inside the app, from what the app
does while you use it. Nothing is compiled on the user's device. Everything
without code, and any function that has changed since, runs in the interpreter.

```json
"react-native-quickjs": {
  "vm": "register",
  "aot": { "mode": "compile" }
}
```

| Key | Values | Default |
|---|---|---|
| `aot.mode` | `"off"`, `"profile"` (train the compiler), `"compile"` (link the saved code). Release builds only. | `"off"` |
| `aot.code` | Where the code is saved, relative to the app | `"aot/jit"` |
| `aot.abis` | The Android ABIs that get code | `["arm64-v8a", "x86_64"]` |

`RNQJS_AOT=off|profile|compile` overrides `aot.mode`.

1. Set `"mode": "profile"` and build and run a release build as usual. The build
   prints a large **AOT PROFILE BUILD -- DO NOT SHIP** banner: this build runs
   slower. It refuses to build under CI or for packaging unless
   `RNQJS_AOT_ALLOW_PROFILE=1`.
2. Use the app: the flows you exercise are what gets compiled.
3. Run `npx react-native-quickjs aot pull` (`--android` for a device, `--ios` for
   the simulator) while the app runs. It saves the code in `aot/jit/<target>`.
   Commit that directory.
4. Set `"mode": "compile"` and build the release. The build says how much of the
   code belongs to the bundle, and stops when the code is of another engine
   version: update the package, then train again.

Start the app and pull four times more for the best code: `aot pull` says what comes
next.
[tools/aot/rn-integration.md](tools/aot/rn-integration.md) has the details, also
for Android and iOS.

## JIT

```json
"react-native-quickjs": { "vm": "register", "jit": true }
```

A release build then has the engine's compiler, and compiles hot functions while
the app runs, on a thread of its own. It needs no training. It can be combined
with `"aot"`: the app starts with the saved code. iOS does not let apps make
machine code, so the option has no effect there; debug builds run in the
interpreter. The compiler adds about 1.5 MB to the engine for each processor.
Without the option nothing of it is compiled into the app.

`"jit": {"baseline": false}` leaves out the simple code that functions get before
they are hot. `RNQJS_JIT=0|1` overrides the option.

## WebAssembly

```json
"react-native-quickjs": { "vm": "register", "wasm": true }
```

| Key | Values | Default |
|---|---|---|
| `wasm.compile` | Compile modules when they are loaded. `false`, debug builds and iOS interpret them. | `true` |
| `wasm.modules` | `.wasm` files of the app to compile while it is built, for every platform including iOS | `[]` |
| `wasm.simd` | 128-bit vectors | `true` |
| `wasm.gc` | Structs, arrays and casts of the garbage-collection proposal: 21 KB more code | `false` |
| `wasm.guardPages` | Let the processor find accesses outside a memory: faster, takes a signal handler (not on iOS) | `true` |

`"wasm": {"modules": [...]}` switches WebAssembly on as well. `RNQJS_WASM=0|1`
overrides whether there is any.

## Engine switches

The engine is compiled from source with every app, so everything its sources let
a build decide can be set:

```json
"react-native-quickjs": {
  "engine": {
    "defines": { "JS_IC_ENTRIES": 2, "QJS_PACKED_ARRAYS": true },
    "cflags": ["-O3"]
  }
}
```

A name the engine's sources do not ask about stops the build, which lists the ones
there are; what each does is said where the sources test it
(`engine/quickjs-ng/quickjs.c`). Switches with an option of their own, such as
`QJS_JIT`, are set with that option. `"debugger": false` also leaves out the
debugger interface. Saved AOT code belongs to the switches it was made with.

## Hermes compatibility

Many React Native libraries create their own JavaScript runtime by calling into
Hermes directly -- `react-native-worklets` does, and so `react-native-reanimated`
does through it. They include `<hermes/hermes.h>` and link the Hermes library by
name, neither of which exists in a QuickJS app.

A compatibility shim ships that header and library, backed by this engine, so
those libraries build and run unmodified. `makeHermesRuntime()` returns a QuickJS
runtime; on Android the library is named `libhermesvm.so`, which is the name they
look for. It is about 100 KB and contains no second engine.

This is on by default. `"hermesCompat": false` in the app's [options](#options),
`RNQJS_HERMES_COMPAT=0` (iOS) or `-PrnqjsHermesCompat=false` (Android) turns it off, which is worth doing only if nothing in the app wants
Hermes: with it on, any library that feature-detects `__has_include(<hermes/hermes.h>)`
takes its Hermes path, and gets this engine.

The shim covers the whole public Hermes API. Calls that have no QuickJS meaning
return sensible values rather than failing, and report themselves once through
`hermes-compat/Diagnostics.h`.

## Known limitations

| | |
|---|---|
| **iOS compiles React Native core from source** | `use_quickjs!` sets `RCT_USE_PREBUILT_RNCORE=0`. On the prebuilt path `hermesvm.framework` also carries the JSI implementation, so removing Hermes removes JSI with it. First builds and cold CI are slower. |
| **Conditional breakpoints always stop** | A breakpoint `condition` is stored and reported back, never evaluated. |
| **React Native is patched at `pod install`** | `scripts/react_native_quickjs_pods.rb` applies five workarounds to React Native 0.85's non-Hermes path. Each fails with a named error if React Native changes. |

## Building this repository

```sh
git clone --recurse-submodules https://github.com/react-native-quickjs/quickjs
cd quickjs && npm install
npm test          # configures, builds, and runs the suites
```

| Path | What it is |
| --- | --- |
| `src/` | The `jsi::Runtime` implementation, shared by both platforms. |
| `android/` | Gradle module, CMake build, fbjni hybrid, and `QuickJSInstance.kt`. |
| `apple/` | `jsrt_create_quickjs_factory()`, the iOS entry point. |
| `engine/quickjs-ng/` | The engine: our fork of quickjs-ng (branch `develop`), as a git submodule. This is what ships. See [engine/README.md](engine/README.md). |
| `modules/cdp/` | The Chrome DevTools Protocol backend, in C. See [its README](modules/cdp/README.md). |
| `cmake/quickjs.cmake` | The quickjs target, shared by the Android and host builds. |
| `tools/bytecode/` | `qjsc`, the ahead-of-time bytecode compiler. |
| `tests/` | Host suites, Hermes' JSI conformance suite, and the differential corpus. |
| `example/` | An app that runs on QuickJS, used as the end-to-end check. |
| `docs/` | The landing page. |

## License

MIT. QuickJS-ng is MIT, © Fabrice Bellard, Charlie Gordon and the quickjs-ng
contributors.
