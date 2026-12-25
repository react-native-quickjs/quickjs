# Compiled code in React Native apps

The engine has one compiler. It runs inside the app and learns from the live
program. What it makes is used in two ways, which work alone or together:

- `"aot"`: an app is trained once, its code is saved and linked into the release
  build. Nothing is compiled on the user's device, so this works on iOS too.
- `"jit"`: the release build has the compiler and compiles hot functions while
  the app runs (Android and desktop). With `"aot"` as well, the app starts with
  the saved code, and the compiler adds what that does not cover.

WebAssembly (`"wasm"`) uses the compiler's back end for modules, when they are
loaded or while the app is built.

## Ahead of time

```json
"react-native-quickjs": {
  "vm": "register",
  "aot": { "mode": "compile" }
}
```

| Option | Meaning | Default |
|---|---|---|
| `aot.mode` | `"off"`, `"profile"` (train), `"compile"` (link the saved code) | `"off"` |
| `aot.code` | Where the code is saved, relative to the app | `"aot/jit"` |
| `aot.abis` | The Android ABIs that get code. A build for one of them without code stops; other ABIs run in the interpreter | `["arm64-v8a", "x86_64"]` |

Apps that still set `profile`, `include`, `exclude`, `minCalls`,
`minLoopIterations` or `budget`, which steered the C generator of earlier
versions, keep building, and the build says that they can go.

The compiler learns from the live program: which functions a call reaches, what
shapes objects have, what a captured variable holds. So the code is made in the
app, on the kind of processor it is for, and the build machine only links it.

### Making the code

1. **Train.** Set `"aot.mode"` to `"profile"`, build and run a release build, use
   the app, and run `npx react-native-quickjs aot pull` while it runs. The app
   compiles what proved hot, which holds its JavaScript thread for up to a few
   seconds, and goes on. The code is in `aot/jit/<target>` and can be used.
2. **Try** (optional, better code). Close the app, start it, use it as before,
   and pull again. This start ran the way a shipped app does, with the code of
   step 1 and without the compiler. It wrote down which assumptions of the code
   failed and what ran often without code.
3. **Train again.** Close, start, use, pull. The compiler now knows what the
   trial found.
4. **Once more** 2 and 3. Code is left at the first assumption that fails, so what
   lies behind it shows in the second trial. A third finds next to nothing.

`aot pull` always does the next of these, and says what comes after it.
`--fresh` forgets what trials found. `aot status` lists the saved code and
whether this engine takes it. `--android` pulls from a device through adb,
`--ios` from the simulator.

Commit the directory. `app.code` is machine code: whoever can change the file can
put code into the app, so treat it like a source file, not like a cache.

A profile build must not ship. It holds the compiler, and a trial loads machine
code from a file.

### What a release build does with it

The native build turns the code into one assembler file (the engine's
`jit/unit.mjs`), assembles it and links it (`cmake/quickjs-jit.cmake`). Code is
in the text section, signed and loaded like all other code. The engine is built
with `QJS_JIT_AHEAD`, unless `"jit"` or compiled `"wasm"` ask for the compiler: it
uses the unit and never makes executable memory.

A build stops, and says what to do, when

- there is no code for the platform or ABI being built;
- the code was made with another version of the engine or other `"engine.defines"`,
  or with `"wasm"` switched the other way. The number compared is a hash of the
  engine's sources and definitions (`QJS_JIT_BUILD_ID`), so **every engine change
  needs a new training**;
- the files are for another processor, incomplete, or not from one training;
- none of the code belongs to the bundle;
- the C compiler has no `preserve_none` calls (clang before 19; on Android, NDK
  before r28).

The bundle step also compares the code with the bundle and reports it, in a line
like this:

```
AOT linux-x64: 181 compiled parts, 53 regular expressions, 848 KB; 170 of 180 functions (93% of the code) belong to this bundle, 4 to scripts outside of it
```

A function whose bytecode changed since the training loses its code and is
interpreted; the others keep theirs. That is what the engine checks at run time,
and `tools/aot/codefit` makes the same comparison with the engine's own
functions. It needs clang on the build machine and is left out without. What it
cannot tell is whether an assumption of the code still holds, for example that a
method is the one it was. The engine checks those when the app runs, and drops
code whose assumptions fail.

If the engine refuses the unit at run time, the app works in the interpreter and
a line on the error output (Android: logcat, tag `ReactNativeQuickJS`) says so.
`QJS_JIT_STATS=1` prints how many compiled parts were put in place.

### Android and iOS

The register VM is refused in Android and iOS builds by default, whatever
compiles for it. `RNQJS_REGISTER_VM_MOBILE=1` in the environment of the Gradle or
`pod install` run lifts that, and is needed for everything in this section.

**Android.** Each ABI needs its own training: `arm64-v8a` on a device, `x86_64`
in an emulator on an x86-64 machine. The app keeps its sessions in
`/sdcard/Android/data/<app>/files/react-native-quickjs/aot`, which adb can reach
although a release build is not debuggable. `armeabi-v7a` and `x86` have no
compiler and are interpreted.

**iOS.** An app on a device cannot make executable memory, so it cannot train
there. The simulator of a Mac with Apple silicon can: its processes run on the
Mac, on the same kind of processor, with the same data layout, and load the same
bundle as a device. So a profile build runs in the simulator, `aot pull --ios`
saves its code as `ios-arm64`, and the release build for the device links that. A
profile build for a device stops with a message. What the simulator does not
show is the app's use of hardware it lacks; flows that need it stay interpreted.
The engine compares its data layout with the code's at every start, so code that
does not fit a device after all is refused there, not run.

The unit is a source file of the app target, made by a script phase
(`react_native_quickjs_add_aot_unit`). With `use_frameworks!` in its dynamic form
the engine is a library of its own and does not see it; use static frameworks.

### Tests

- `node --test scripts/aot/__tests__/*.test.js`: options, refusals, `aot pull`.
- `node tests/aot-jit/run.mjs <work-dir>`: the whole way on this machine, with
  the engine: train, try, train again, link, run; also a changed bundle and a
  unit the engine refuses.
- `node tests/aot-jit/options.mjs <work-dir>`: builds the app with each kind of
  `"jit"`, `"wasm"` and `"engine"` options and checks results and what was compiled.

## WebAssembly

`"wasm": true` adds the `WebAssembly` object. How a module runs depends on the
build:

| Build | Modules |
|---|---|
| Release on Android and desktop | compiled when they are loaded |
| `"wasm": {"compile": false}`, debug builds, iOS | interpreted |
| any, for the files in `"wasm.modules"` | compiled while the app is built, with clang on the build machine |

The app loads its `.wasm` files as it always does; the engine finds the code of a
module by its contents. Accesses outside a memory are found by the processor
(`"guardPages"`), which takes a handler for SIGSEGV and SIGBUS. It passes on every
fault that is not its own; `docs/docs/developer-guide/wasm-signals.md` in the
engine says what an app with a crash reporter should know. With
`"guardPages": false` the code compares instead and installs no handler.

## Known limitations

- No compiler for 32-bit processors and Windows: those builds run in the
  interpreter and have no `WebAssembly`.
- **Bytecode for execution is a trusted artifact.** The loader validates the container (checksum, lengths, atoms, entry counts, the types and indices it stores: module body, closure constants, module indices) but not the semantics of the instruction stream (variable and argument indices, stack depth, jump targets), as in upstream QuickJS. Load only bytecode produced by your own build of `qjsc`/`JS_WriteObject`; a checksum-valid but hand-mutated container can still fault at run time. The register format validates operand ranges at load; the stack format does not.
