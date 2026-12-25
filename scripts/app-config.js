#!/usr/bin/env node
// Reads the app's QuickJS options, the "react-native-quickjs" key of its
// package.json, for the Android (Gradle), iOS (CocoaPods) and desktop (CMake)
// builds, so all three are configured from one place.
//
//   node app-config.js <start-dir> [--format json|lines|feature-flags-header|modules]
//
// The app's package.json is the nearest one at or above <start-dir>. Prints the
// resolved options, defaults filled in, as JSON (default) or as KEY=VALUE lines.
// Exits 1 with a message on an unknown key or a value of the wrong type, so a
// typo fails the build instead of being ignored.
//
//   "react-native-quickjs": {
//     "vm": "stack" | "register",       engine build; default "stack"
//     "debugger": "auto" | true | false, DevTools backend; "auto" = debug builds
//     "hermesCompat": true | false,      Hermes compatibility shim (mobile)
//     "featureFlags": { name: value },   React Native feature flags (desktop)
//     "jit": true | false | {            compile hot functions while the app runs
//       "baseline": true | false         (register VM, release builds, not iOS);
//     },                                 default false. "baseline": simple code
//                                        for functions that are not hot yet,
//                                        default true
//     "wasm": true | false | {           WebAssembly (register VM); default false
//       "compile": true | false,         compile modules when they are loaded, or
//                                        interpret them, as debug builds and iOS
//                                        do; default true
//       "simd": true | false,            128-bit vectors, default true
//       "gc": true | false,              structs, arrays and casts of the garbage-
//                                        collection proposal, default false
//       "guardPages": true | false,      let the processor find accesses outside
//                                        a memory; default true, not on iOS
//       "modules": [path...]             .wasm files of the app to compile while
//     },                                 building it, for every platform
//     "engine": {                        how the engine is compiled
//       "defines": { NAME: value },      any other switch of its sources, true,
//                                        false, a number or a word
//       "cflags": [flag...]              flags for its C files, after the build's
//     },
//     "aot": {                           ahead-of-time compilation (register VM,
//       "mode": "off" | "profile" | "compile",   release builds only)
//       "code": path,                    the saved code, default "aot/jit"
//       "abis": [abi...]                 the Android ABIs that get code; default
//     },                                 ["arm64-v8a", "x86_64"]
//     "bytecode": {                      release bytecode (register VM)
//       "packed": true | false           packed: smallest file; default true
//     },
//     "runtime": {                       QuickJSRuntimeConfig defaults
//       "memoryLimit": bytes, "stackSize": bytes,
//       "gc": { "defer": bool, "idleGapMs": n, "maxDeferralMs": n,
//               "pressureBytes": n }
//     }
//   }
//
// Absent keys keep each platform's existing default; an explicit Gradle
// property or environment variable still overrides the file. RNQJS_AOT
// overrides "aot.mode", RNQJS_JIT=0|1 "jit", RNQJS_WASM=0|1 whether there is
// WebAssembly, RNQJS_BYTECODE_PACKED=0|1 "bytecode.packed".
'use strict';

const fs = require('node:fs');
const path = require('node:path');

const KEY = 'react-native-quickjs';

function fail(message) {
  process.stderr.write(`[react-native-quickjs] ${message}\n`);
  process.exit(1);
}

function findManifest(start) {
  for (let dir = path.resolve(start); ; dir = path.dirname(dir)) {
    const candidate = path.join(dir, 'package.json');
    if (fs.existsSync(candidate)) return candidate;
    if (path.dirname(dir) === dir) return null;
  }
}

function checkKeys(object, allowed, where) {
  for (const key of Object.keys(object)) {
    if (!allowed.includes(key)) {
      fail(`${where}: unknown option "${key}" (known: ${allowed.join(', ')})`);
    }
  }
}

function count(value, where) {
  if (value === undefined) return undefined;
  if (!Number.isSafeInteger(value) || value < 0) {
    fail(`${where} must be a non-negative integer`);
  }
  return value;
}

function bool(value, where) {
  if (value === undefined) return undefined;
  if (typeof value !== 'boolean') fail(`${where} must be true or false`);
  return value;
}

function resolve(options, where) {
  if (typeof options !== 'object' || options === null || Array.isArray(options)) {
    fail(`${where} must be an object`);
  }
  // lazyJson is accepted and ignored: lazy JSON parsing was removed, and apps
  // that still set it keep building.
  checkKeys(
    options,
    ['vm', 'debugger', 'hermesCompat', 'runtime', 'featureFlags', 'lazyJson', 'jit', 'wasm', 'aot', 'bytecode', 'engine'],
    where,
  );

  const vm = options.vm ?? 'stack';
  if (vm !== 'stack' && vm !== 'register') {
    fail(`${where}.vm must be "stack" or "register"`);
  }
  const debuggerOption = options.debugger ?? 'auto';
  if (debuggerOption !== 'auto' && typeof debuggerOption !== 'boolean') {
    fail(`${where}.debugger must be "auto", true or false`);
  }

  const runtime = options.runtime ?? {};
  if (typeof runtime !== 'object' || runtime === null) {
    fail(`${where}.runtime must be an object`);
  }
  checkKeys(runtime, ['memoryLimit', 'stackSize', 'gc'], `${where}.runtime`);
  const gc = runtime.gc ?? {};
  checkKeys(
    gc,
    ['defer', 'idleGapMs', 'maxDeferralMs', 'pressureBytes'],
    `${where}.runtime.gc`,
  );

  const featureFlags = options.featureFlags ?? {};
  if (
    typeof featureFlags !== 'object' ||
    featureFlags === null ||
    Array.isArray(featureFlags)
  ) {
    fail(`${where}.featureFlags must be an object`);
  }
  for (const [name, value] of Object.entries(featureFlags)) {
    if (typeof value !== 'boolean' && typeof value !== 'number') {
      fail(`${where}.featureFlags.${name} must be a boolean or a number`);
    }
  }

  const jit = resolveJit(options.jit, vm, `${where}.jit`);
  const wasm = resolveWasm(options.wasm, vm, `${where}.wasm`);
  const aot = resolveAot(options.aot, vm, `${where}.aot`);
  // Compiled code belongs to an engine built without the debugger interface.
  const compiled = [
    [jit.enabled, '"jit"'],
    [aot.mode !== 'off', '"aot"'],
    [wasm.enabled && wasm.compile, '"wasm" (without "compile": false)'],
  ].find(([on]) => on);
  if (debuggerOption === true && compiled) {
    fail(
      `${where}.debugger: true cannot be combined with ${compiled[1]}: compiled code needs an engine ` +
        'without the debugger interface. "auto" has the debugger in debug builds, which compile nothing',
    );
  }

  return {
    vm,
    jit,
    wasm,
    aot,
    engine: resolveEngine(options.engine, `${where}.engine`),
    bytecode: resolveBytecode(options.bytecode, `${where}.bytecode`),
    featureFlags,
    debugger: debuggerOption,
    hermesCompat: bool(options.hermesCompat, `${where}.hermesCompat`),
    runtime: {
      memoryLimit: count(runtime.memoryLimit, `${where}.runtime.memoryLimit`),
      stackSize: count(runtime.stackSize, `${where}.runtime.stackSize`),
      gc: {
        defer: bool(gc.defer, `${where}.runtime.gc.defer`),
        idleGapMs: count(gc.idleGapMs, `${where}.runtime.gc.idleGapMs`),
        maxDeferralMs: count(gc.maxDeferralMs, `${where}.runtime.gc.maxDeferralMs`),
        pressureBytes: count(gc.pressureBytes, `${where}.runtime.gc.pressureBytes`),
      },
    },
  };
}

// The value of an environment variable that switches an option, if it is set.
function fromEnvironment(name) {
  const value = process.env[name];
  if (value === undefined || value === '') return undefined;
  if (value !== '0' && value !== '1') fail(`${name} must be 0 or 1 (got "${value}")`);
  return value === '1';
}

// An option that is a switch or, to say more, an object: [on, object].
function switchOrObject(value, keys, where) {
  if (value === undefined || typeof value === 'boolean') return [value === true, {}];
  if (typeof value !== 'object' || value === null || Array.isArray(value)) {
    fail(`${where} must be true, false or an object`);
  }
  checkKeys(value, keys, where);
  return [true, value];
}

function resolveJit(jit, vm, where) {
  const [on, given] = switchOrObject(jit, ['baseline'], where);
  const enabled = fromEnvironment('RNQJS_JIT') ?? on;
  if (enabled && vm !== 'register') {
    fail(`${where} needs "vm": "register" (it compiles the register VM's bytecode)`);
  }
  return { enabled, baseline: bool(given.baseline, `${where}.baseline`) ?? true };
}

function resolveWasm(wasm, vm, where) {
  const [on, given] = switchOrObject(wasm, ['compile', 'simd', 'gc', 'guardPages', 'modules'], where);
  const enabled = fromEnvironment('RNQJS_WASM') ?? on;
  if (enabled && vm !== 'register') fail(`${where} needs "vm": "register"`);
  const modules = given.modules ?? [];
  if (!Array.isArray(modules) || modules.some(m => typeof m !== 'string' || !m.endsWith('.wasm'))) {
    fail(`${where}.modules must be a list of paths of .wasm files`);
  }
  return {
    enabled,
    compile: bool(given.compile, `${where}.compile`) ?? true,
    modules,
    simd: bool(given.simd, `${where}.simd`) ?? true,
    gc: bool(given.gc, `${where}.gc`) ?? false,
    guardPages: bool(given.guardPages, `${where}.guardPages`) ?? true,
  };
}

// Switches of the engine that another option decides, or this package.
const DECIDED = new Map([
  ['QJS_REGVM', 'use "vm"'],
  ['QJS_NAN_BOXING64', '"vm": "register" has it on 64-bit processors'],
  ['JS_ENABLE_DEBUGGER', 'use "debugger"'],
  ['JS_DEFAULT_STACK_SIZE', 'use "runtime.stackSize"'],
  ['QJS_JIT', 'use "jit"'],
  ['QJS_JIT_AHEAD', 'use "aot"'],
  ['QJS_AOT', 'use "aot"'],
  ['QJS_WASM', 'use "wasm"'],
  ['QJS_WASM_SIMD', 'use "wasm.simd"'],
  ['QJS_WASM_GC', 'use "wasm.gc"'],
  ['QJS_WASM_GUARD', 'use "wasm.guardPages"'],
  ['QJS_JIT_BUILD_ID', 'the build sets it'],
  ['QJS_WASM_BUILD_ID', 'the build sets it'],
  ['QJS_JIT_TPL', 'the build sets it'],
  ['QJS_JIT_TARGET_X64', 'the build sets it'],
  ['QJS_JIT_TARGET_ARM64', 'the build sets it'],
  ['QJS_DISABLE_PARSER', "this package's runtime compiles small functions at every start"],
]);

// The switches the engine's sources ask about: name -> whether the value counts
// (true) or only that there is one (false).
function engineSwitches() {
  const dir = path.join(__dirname, '..', 'engine', 'quickjs-ng');
  const found = new Map();
  const sources = fs.existsSync(dir)
    ? fs.readdirSync(dir).filter(f => /^(quickjs|libregexp|libunicode|dtoa|cutils).*\.(c|h|inc)$/u.test(f) && !f.startsWith('quickjs-libc'))
    : [];
  const names = /\b((?:QJS|JS|JIT|JJ|JW|CONFIG|ENABLE|DUMP|FORCE|USE|LOWER)_[A-Z0-9_]+)\b/gu;
  for (const file of sources) {
    const text = fs.readFileSync(path.join(dir, file), 'utf8');
    for (const [line, kind] of text.matchAll(/^[ \t]*#[ \t]*(ifdef|ifndef|if|elif)\b.*$/gmu)) {
      for (const [, name] of line.matchAll(names)) {
        const asked = kind === 'ifdef' || kind === 'ifndef' || new RegExp(`defined\\s*\\(?\\s*${name}\\b`, 'u').test(line);
        found.set(name, (found.get(name) ?? false) || !asked);
      }
    }
    // A default the sources give only when nobody else did.
    for (const [, name] of text.matchAll(/^[ \t]*#[ \t]*ifndef[ \t]+(\w+)[ \t]*\n(?:[ \t]*#[ \t]*(?!define|endif).*\n)*[ \t]*#[ \t]*define[ \t]+\1[ \t]+\S/gmu)) {
      if (found.has(name)) found.set(name, true);
    }
  }
  return found;
}

function resolveEngine(engine = {}, where) {
  if (typeof engine !== 'object' || engine === null || Array.isArray(engine)) {
    fail(`${where} must be an object`);
  }
  checkKeys(engine, ['defines', 'cflags'], where);
  const { defines = {}, cflags = [] } = engine;
  if (typeof defines !== 'object' || defines === null || Array.isArray(defines)) {
    fail(`${where}.defines must be an object`);
  }
  const list = [];
  const known = Object.keys(defines).length ? engineSwitches() : new Map();
  for (const [name, value] of Object.entries(defines).sort(([a], [b]) => (a < b ? -1 : 1))) {
    const at = `${where}.defines.${name}`;
    if (DECIDED.has(name)) fail(`${at} cannot be set here: ${DECIDED.get(name)}`);
    if (!known.has(name)) {
      const all = [...known.keys()].filter(n => !DECIDED.has(n)).sort();
      fail(`${at}: the engine has no such switch. It has ${all.join(', ')}`);
    }
    if (typeof value === 'boolean') {
      if (value || known.get(name)) list.push(`${name}=${Number(value)}`);
    } else if (/^[\w.+-]+$/u.test(String(value)) && ['number', 'string'].includes(typeof value)) {
      list.push(`${name}=${value}`);
    } else {
      fail(`${at} must be true, false, a number or a word`);
    }
  }
  if (!Array.isArray(cflags) || cflags.some(f => typeof f !== 'string' || !/^-[^\s|;"'$`\\]+$/u.test(f))) {
    fail(`${where}.cflags must be a list of compiler flags, each without spaces or quotes`);
  }
  return { defines: list, cflags };
}

// The options the native build of the engine needs, on one line that a CMake
// argument can hold (rnqjs_engine_plan in cmake/quickjs-jit.cmake).
function nativeOptions({ aot, jit, wasm, engine, debugger: debug }) {
  return [
    `AOT=${aot.mode}`,
    `JIT=${jit.enabled}`,
    `JIT_BASELINE=${jit.baseline}`,
    `WASM=${wasm.enabled}`,
    `WASM_COMPILE=${wasm.compile}`,
    `WASM_SIMD=${wasm.simd}`,
    `WASM_GC=${wasm.gc}`,
    `WASM_GUARD=${wasm.guardPages}`,
    `WASM_MODULES=${wasm.enabled && wasm.modules.length > 0}`,
    `DEBUGGER=${debug}`,
    `DEFINES=${engine.defines.join(',')}`,
    `CFLAGS=${engine.cflags.join(' ')}`,
  ].join('|');
}

// How release bytecode is written. Packed is under half the size of its source;
// plain is about three times as large and starts the app slightly faster.
function resolveBytecode(bytecode, where) {
  bytecode = bytecode ?? {};
  if (typeof bytecode !== 'object' || bytecode === null || Array.isArray(bytecode)) {
    fail(`${where} must be an object`);
  }
  checkKeys(bytecode, ['packed'], where);
  const packed = bool(bytecode.packed, `${where}.packed`) ?? true;
  return { packed: fromEnvironment('RNQJS_BYTECODE_PACKED') ?? packed };
}

const AOT_MODES = ['off', 'profile', 'compile'];

// The Android ABIs the engine's compiler has code for. It needs a 64-bit
// processor; on the others the app runs in the interpreter.
const JIT_ABIS = ['arm64-v8a', 'x86_64'];

// Options of the C generator earlier versions had. The engine's compiler decides
// from what the app does; an app that still sets them keeps building and is told.
const RETIRED = ['profile', 'include', 'exclude', 'minCalls', 'minLoopIterations', 'budget'];

// The "aot" options. main() adds the absolute paths, which depend on where the
// app's package.json is.
function resolveAot(aot, vm, where) {
  aot = aot ?? {};
  if (typeof aot !== 'object' || aot === null || Array.isArray(aot)) {
    fail(`${where} must be an object`);
  }
  checkKeys(
    aot,
    ['mode', 'code', 'abis', 'compiler', ...RETIRED],
    where,
  );
  const fromEnv = process.env.RNQJS_AOT;
  const mode = fromEnv !== undefined && fromEnv !== '' ? fromEnv : aot.mode ?? 'off';
  if (!AOT_MODES.includes(mode)) {
    fail(
      fromEnv
        ? `RNQJS_AOT must be one of ${AOT_MODES.join(', ')} (got "${mode}")`
        : `${where}.mode must be one of ${AOT_MODES.map(m => `"${m}"`).join(', ')}`,
    );
  }
  if (mode !== 'off' && vm !== 'register') {
    fail(`${where}.mode "${mode}" needs "vm": "register" (AOT compiles the register VM's bytecode)`);
  }
  if (aot.compiler !== undefined && aot.compiler !== 'jit') {
    fail(
      `${where}.compiler: "${aot.compiler}" is gone. The engine's own compiler makes the code now, ` +
        'inside the app: remove the option, set "mode" to "profile" and see ' +
        '"Ahead-of-time compilation" in the README',
    );
  }
  const code = aot.code ?? 'aot/jit';
  if (typeof code !== 'string' || code === '') fail(`${where}.code must be a path`);
  const abis = aot.abis ?? JIT_ABIS;
  if (!Array.isArray(abis) || abis.length === 0 || abis.some(a => !JIT_ABIS.includes(a))) {
    fail(
      `${where}.abis must be a list of ${JIT_ABIS.map(a => `"${a}"`).join(' and ')} ` +
        '(the engine has no compiler for other ABIs; the app runs in the interpreter there)',
    );
  }
  return { mode, code, abis, ignored: RETIRED.filter(k => aot[k] !== undefined) };
}

// The banner a profile build prints wherever the build reports, so a
// "profile" mode left in package.json is seen before anything ships.
function aotProfileBanner() {
  const lines = [
    'react-native-quickjs: AOT PROFILE BUILD -- DO NOT SHIP',
    '',
    '"aot.mode" is "profile" (package.json, or RNQJS_AOT). This build trains the',
    "engine's compiler, runs slower than a normal release build and loads machine",
    'code from a file.',
    '',
    'Use the app, then pull the code:  npx react-native-quickjs aot pull',
    'Then set "aot.mode" to "compile" before you commit or release.',
  ];
  const width = Math.max(...lines.map(l => l.length)) + 4;
  const bar = '#'.repeat(width + 2);
  return [bar, ...lines.map(l => `#  ${l.padEnd(width - 2)}#`), bar].join('\n') + '\n';
}

// A release build in "profile" mode refuses to build where an artifact may be
// shipped from (CI, packaging) unless RNQJS_AOT_ALLOW_PROFILE=1.
function aotProfileRefusal(env = process.env) {
  if (env.RNQJS_AOT_ALLOW_PROFILE === '1') return null;
  if (env.CI === 'true' || env.CI === '1') return 'CI is set';
  if (env.RN_GPUI_PACKAGING === '1') return 'this is a packaging build';
  return null;
}

// Preprocessor definitions for the runtime defaults; QuickJSInstance applies
// whichever are present.
function runtimeDefines(config) {
  const { runtime } = config;
  const defines = {
    RNQJS_CFG_MEMORY_LIMIT: runtime.memoryLimit,
    RNQJS_CFG_STACK_SIZE: runtime.stackSize,
    RNQJS_CFG_GC_DEFER:
      runtime.gc.defer === undefined ? undefined : Number(runtime.gc.defer),
    RNQJS_CFG_GC_IDLE_GAP_MS: runtime.gc.idleGapMs,
    RNQJS_CFG_GC_MAX_DEFERRAL_MS: runtime.gc.maxDeferralMs,
    RNQJS_CFG_GC_PRESSURE_BYTES: runtime.gc.pressureBytes,
  };
  return Object.entries(defines)
    .filter(([, value]) => value !== undefined)
    .map(([name, value]) => `${name}=${value}`);
}

// The flags React Native declares, name -> C++ type, read from the provider
// interface of the React Native the app builds with.
function declaredFeatureFlags(appRoot) {
  let reactNative;
  try {
    reactNative = path.dirname(
      require.resolve('react-native/package.json', { paths: [appRoot] }),
    );
  } catch {
    fail(`react-native is not installed under ${appRoot}`);
  }
  const header = path.join(
    reactNative,
    'ReactCommon/react/featureflags/ReactNativeFeatureFlagsProvider.h',
  );
  const flags = new Map();
  const declaration = /virtual\s+(bool|double)\s+(\w+)\(\)\s*=\s*0;/gu;
  for (const [, type, name] of fs.readFileSync(header, 'utf8').matchAll(declaration)) {
    flags.set(name, type);
  }
  return flags;
}

// A C++ header defining the app's feature-flag overrides: a subclass of
// react-native-gpui's own overrides, so the flags core needs keep their values
// unless the app names them.
function featureFlagsHeader(config, appRoot, where) {
  const declared = declaredFeatureFlags(appRoot);
  const lines = [
    '// Generated from the app\'s "react-native-quickjs".featureFlags. Do not edit.',
    '#pragma once',
    '',
    '#include "GpuiJsEngine.h"',
    '',
    'namespace qjs::desktop {',
    '',
    'class AppFeatureFlagsOverrides : public rngpui::GpuiFeatureFlagsOverrides {',
    ' public:',
  ];
  for (const [name, value] of Object.entries(config.featureFlags)) {
    const type = declared.get(name);
    if (type === undefined) {
      fail(`${where}.featureFlags: React Native has no feature flag "${name}"`);
    }
    if ((type === 'bool') !== (typeof value === 'boolean')) {
      fail(`${where}.featureFlags.${name} must be a ${type === 'bool' ? 'boolean' : 'number'}`);
    }
    lines.push(`  ${type} ${name}() override {`, `    return ${value};`, '  }');
  }
  lines.push('};', '', '} // namespace qjs::desktop', '');
  return lines.join('\n');
}

// The QuickJS modules the app depends on (packages declaring
// reactNativeQuickJSModule), resolved from the app root the way Node resolves
// them, so hoisted and linked packages are found. One directory per line.
function quickjsModules(appRoot, manifestJson) {
  const names = Object.keys({
    ...(manifestJson.dependencies ?? {}),
    ...(manifestJson.optionalDependencies ?? {}),
  });
  const dirs = [];
  for (const name of names) {
    let packageJson;
    try {
      packageJson = require.resolve(`${name}/package.json`, { paths: [appRoot] });
    } catch {
      continue;
    }
    const json = JSON.parse(fs.readFileSync(packageJson, 'utf8'));
    if (json.reactNativeQuickJSModule?.install) {
      dirs.push(fs.realpathSync(path.dirname(packageJson)));
    }
  }
  return dirs.sort();
}

function main() {
  const args = process.argv.slice(2);
  const formatIndex = args.indexOf('--format');
  const format = formatIndex >= 0 ? args[formatIndex + 1] : 'json';
  const start = args.find((arg, i) => !arg.startsWith('--') && args[i - 1] !== '--format');
  if (!start) fail('usage: app-config.js <start-dir> [--format json|lines]');

  const manifest = findManifest(start);
  let options = {};
  let json = {};
  if (manifest) {
    try {
      json = JSON.parse(fs.readFileSync(manifest, 'utf8'));
    } catch (error) {
      fail(`${manifest}: ${error.message}`);
    }
    options = json[KEY] ?? {};
  }
  const where = `${manifest ?? 'package.json'} "${KEY}"`;
  const config = resolve(options, where);
  config.defines = runtimeDefines(config);
  const appRoot = manifest ? path.dirname(manifest) : path.resolve(start);
  config.appRoot = appRoot;
  config.native = nativeOptions(config);
  config.wasm.modulePaths = config.wasm.modules.map(m => path.resolve(appRoot, m));
  config.aot.codePath = path.resolve(appRoot, config.aot.code);
  // Tools built on first use: in the cache directory every app already ignores.
  config.aot.cacheDir = path.join(appRoot, 'node_modules', '.cache', 'react-native-quickjs', 'aot');

  if (format === 'json') {
    process.stdout.write(`${JSON.stringify(config)}\n`);
  } else if (format === 'lines') {
    const lines = [
      `VM=${config.vm}`,
      `DEBUGGER=${config.debugger}`,
      `HERMES_COMPAT=${config.hermesCompat ?? ''}`,
      `DEFINES=${config.defines.join(';')}`,
      `AOT=${config.aot.mode}`,
      `NATIVE=${config.native}`,
    ];
    process.stdout.write(`${lines.join('\n')}\n`);
  } else if (format === 'aot-profile-banner') {
    // Exit 1 when a profile build must not proceed (aotProfileRefusal).
    process.stderr.write(aotProfileBanner());
    const refusal = config.aot.mode === 'profile' ? aotProfileRefusal() : null;
    if (refusal) {
      fail(
        `refusing an AOT profile build: ${refusal}. A profile build is not for ` +
          'shipping; set "aot.mode" to "compile" or "off", or set ' +
          'RNQJS_AOT_ALLOW_PROFILE=1 if this build is meant to train.',
      );
    }
  } else if (format === 'modules') {
    const appRoot = manifest ? path.dirname(manifest) : path.resolve(start);
    const dirs = quickjsModules(appRoot, json);
    process.stdout.write(dirs.length ? `${dirs.join('\n')}\n` : '');
  } else if (format === 'feature-flags-header') {
    const appRoot = manifest ? path.dirname(manifest) : path.resolve(start);
    process.stdout.write(featureFlagsHeader(config, appRoot, where));
  } else {
    fail(`unknown --format ${format}`);
  }
}

if (require.main === module) main();

module.exports = {
  resolve,
  runtimeDefines,
  findManifest,
  aotProfileBanner,
  aotProfileRefusal,
};
