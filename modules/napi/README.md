# react-native-quickjs-napi

Node-API (node-api / N-API) implemented over QuickJS.

Unlike the other modules in this repository this one is **a base layer, not a
leaf**. It installs no JavaScript global and has no `reactNativeQuickJSModule`
key for `scripts/generate-module-registry.js` to autolink. What it exports is a
**C ABI plus headers**, consumed by other native modules and by third-party
node-api addons.

For the port history, the test results and the parity map see
[`docs/napi-port.md`](../../docs/napi-port.md) and
[`docs/napi-parity.md`](../../docs/napi-parity.md).

---

## Layout

```
include/                  THE CONTRACT. Public.
  js_native_api.h         \
  js_native_api_types.h    |  Node 27.0's own files, copied verbatim.
  node_api.h               |  Do not edit: the parity diff depends on them
  node_api_types.h        /   staying byte-comparable with Node.
  rnqjs_napi.h            Our embedder API (runtime/env lifecycle). Not Node's.
cpp/
  vendor/quickjs-api.c    The implementation. A FORK, not a vendored copy.
  rnqjs_napi_ext.inc      Everything this repo adds, in one file.
  compat/                 Engine-drift shims, force-included.
consumer-test/            A second consumer that proves the contract compiles.
android/                  CMake + Gradle + the (empty) Kotlin package.
```

`cpp/` is **private**. A consumer that includes anything from it has broken the
contract, not extended it.

---

## Consuming this from another module

### CMake (host, and Android)

```cmake
add_subdirectory("${REACT_NATIVE_QUICKJS_DIR}/modules/napi" rnqjs_napi_build)

add_library(my_addon STATIC my_addon.c)
target_link_libraries(my_addon PRIVATE rnqjs_napi)
```

That is the whole declaration. `rnqjs_napi` carries its public include
directory, so `my_addon.c` needs no `-I` of its own and never sees `quickjs.h`.

This is not a claim, it is a test: `consumer-test/` is built by default and run
by ctest as `napi_consumer_contract`. Its `CMakeLists.txt` deliberately contains
no `target_include_directories`. If someone makes this module depend on a header
it does not export, that target stops compiling.

```bash
cmake --build build --target rnqjs_napi_consumer && \
  ./build/modules/napi/rnqjs_napi_consumer_test/rnqjs_napi_consumer
# consumer-test OK
```

### CocoaPods

```ruby
s.dependency "react-native-quickjs-napi"
```

The podspec sets `public_header_files = "include/*.h"` and
`header_mappings_dir = "include"`, and exports a `user_target_xcconfig` adding
`$(PODS_ROOT)/Headers/Public/react-native-quickjs-napi` to the consumer's
header search path. `#include <node_api.h>` then resolves.

### The minimum dependency surface

An addon needs: `modules/napi/include` on its include path, and the
`rnqjs_napi` target on its link line. It does **not** need React Native, JSI,
libuv, or the engine headers.

`rnqjs_napi` itself links `quickjs`. So consuming node-api does drag in the
engine — which is unavoidable and correct: the addon's `napi_*` calls resolve to
code that manipulates `JSValue`s. What it does *not* drag in is
`QuickJSRuntime`, JSI, or anything React-Native-shaped. **This module compiles
and its tests run with no React Native in the build at all**, which is what
makes the host test harness possible.

---

## Static linking, not `.node` files

Node-API addons on npm ship prebuilt `.node` shared libraries. **Those are not
usable here**, and the tension is worth stating plainly rather than leaving to be
discovered:

- A `.node` binary is compiled against Node's V8-backed node-api and linked for
  a desktop platform. It is neither built for iOS/Android nor able to bind to
  this implementation.
- This project's rule is that everything is compiled from source into the app.
  The engine is built per app; a prebuilt module would be linked against a
  different engine than the one it runs in.
- iOS forbids loading executable code that did not ship in the app bundle, so
  dynamic addon loading is not an option there regardless.

**So an addon is compiled from source and linked statically into the app.** Its
`napi_register_module_v1` is called directly by name; nothing is `dlopen`ed.
`consumer-test/main.c` shows exactly this shape.

The one place dynamic loading is used is the test harness
(`tests/napi/host/napi_test_host.c`), which `dlopen`s each compiled test addon —
because that is what Node does, and the harness's job is to be faithful to Node.

### How `napi_register_module_v1` gets called

There is no autolinking for this. An addon has one entry point per module and
the host must name it:

```c
extern napi_value napi_register_module_v1(napi_env env, napi_value exports);

napi_value exports;
napi_create_object(env, &exports);
napi_value module = napi_register_module_v1(env, exports);
/* install `module` wherever the app's require() will find it */
```

With more than one addon in a binary the symbol collides, so each must be built
with a distinct `NAPI_MODULE_INITIALIZER_BASE` or wrapped. **This is a known
rough edge** and is not solved here.

---

## Versioning

- `napi_get_version` reports `RNQJS_NODE_API_SUPPORTED_VERSION_MAX` = **10**,
  matching Node 27.0's `NODE_API_SUPPORTED_VERSION_MAX`.
- An addon that sets nothing compiles at `NAPI_VERSION` **8**, Node's
  `NODE_API_DEFAULT_MODULE_API_VERSION`.
- The library is compiled with `NAPI_EXPERIMENTAL` so it defines every symbol an
  addon at any level might reference. An addon must **not** define it unless it
  wants the experimental surface.

**What that version number means here is narrower than it sounds.** As of
2026-07-26, 13 of 52 runnable drivers from Node's own `test/js-native-api` pass.
The version constant reports the surface the headers declare; it is not a
conformance claim. See [`docs/napi-parity.md`](../../docs/napi-parity.md) for the
function-by-function map, the deviation list, and the extension inventory.

- `node_api_get_module_file_name` is **not provided** — there is no `.node`
  file to name.
