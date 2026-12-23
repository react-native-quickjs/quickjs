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
//     "aot": {                           ahead-of-time compilation (register VM,
//       "mode": "off" | "profile" | "compile",   release builds only)
//       "profile": path,                 default "aot/app.qjsprof"
//       "include": [module...], "exclude": [module...],
//       "minCalls": n, "minLoopIterations": n, "budget": bytes
//     },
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
// overrides "aot.mode", RNQJS_BYTECODE_PACKED=0|1 "bytecode.packed".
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
    ['vm', 'debugger', 'hermesCompat', 'runtime', 'featureFlags', 'lazyJson', 'aot', 'bytecode'],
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

  return {
    vm,
    aot: resolveAot(options.aot, vm, `${where}.aot`),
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

// How release bytecode is written. Packed is under half the size of its source;
// plain is about three times as large and starts the app slightly faster.
function resolveBytecode(bytecode, where) {
  bytecode = bytecode ?? {};
  if (typeof bytecode !== 'object' || bytecode === null || Array.isArray(bytecode)) {
    fail(`${where} must be an object`);
  }
  checkKeys(bytecode, ['packed'], where);
  const packed = bool(bytecode.packed, `${where}.packed`) ?? true;
  const fromEnv = process.env.RNQJS_BYTECODE_PACKED;
  if (fromEnv === undefined || fromEnv === '') return { packed };
  if (fromEnv !== '0' && fromEnv !== '1') {
    fail(`RNQJS_BYTECODE_PACKED must be 0 or 1 (got "${fromEnv}")`);
  }
  return { packed: fromEnv === '1' };
}

const AOT_MODES = ['off', 'profile', 'compile'];

function moduleList(value, where) {
  if (value === undefined) return undefined;
  if (!Array.isArray(value) || value.some(v => typeof v !== 'string' || v === '')) {
    fail(`${where} must be an array of module names or path globs`);
  }
  return value;
}

// The "aot" options. main() adds the absolute profile path and unit directory,
// which depend on where the app's package.json is.
function resolveAot(aot, vm, where) {
  aot = aot ?? {};
  if (typeof aot !== 'object' || aot === null || Array.isArray(aot)) {
    fail(`${where} must be an object`);
  }
  checkKeys(
    aot,
    ['mode', 'profile', 'include', 'exclude', 'minCalls', 'minLoopIterations', 'budget'],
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
  const profile = aot.profile ?? 'aot/app.qjsprof';
  if (typeof profile !== 'string' || profile === '') fail(`${where}.profile must be a path`);
  // A function is hot, and compiled, when the profile saw it called at least
  // minCalls times or saw one of its loops run minLoopIterations iterations.
  const minCalls = count(aot.minCalls, `${where}.minCalls`) ?? 1000;
  const minLoopIterations = count(aot.minLoopIterations, `${where}.minLoopIterations`) ?? 1000;
  if (minCalls === 0 && minLoopIterations === 0) {
    fail(`${where}: minCalls and minLoopIterations cannot both be 0`);
  }
  return {
    mode,
    profile,
    include: moduleList(aot.include, `${where}.include`),
    exclude: moduleList(aot.exclude, `${where}.exclude`),
    minCalls,
    minLoopIterations,
    budget: count(aot.budget, `${where}.budget`),
  };
}

// The banner a profile build prints wherever the build reports, so a
// "profile" mode left in package.json is seen before anything ships.
function aotProfileBanner() {
  const lines = [
    'react-native-quickjs: AOT PROFILE BUILD -- DO NOT SHIP',
    '',
    '"aot.mode" is "profile" (package.json, or RNQJS_AOT). This build records',
    'an AOT profile and runs slower than a normal release build.',
    '',
    'Use the app, then pull the profile:  npx react-native-quickjs aot pull',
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
  config.aot.profilePath = path.resolve(appRoot, config.aot.profile);
  // The generated AOT unit: build output, in the cache directory every app
  // already ignores.
  config.aot.unitDir = path.join(appRoot, 'node_modules', '.cache', 'react-native-quickjs', 'aot');

  if (format === 'json') {
    process.stdout.write(`${JSON.stringify(config)}\n`);
  } else if (format === 'lines') {
    const lines = [
      `VM=${config.vm}`,
      `DEBUGGER=${config.debugger}`,
      `HERMES_COMPAT=${config.hermesCompat ?? ''}`,
      `DEFINES=${config.defines.join(';')}`,
      `AOT=${config.aot.mode}`,
      `AOT_PROFILE=${config.aot.profilePath}`,
      `AOT_UNIT_DIR=${config.aot.unitDir}`,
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
          'RNQJS_AOT_ALLOW_PROFILE=1 if this build is meant to record a profile.',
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
